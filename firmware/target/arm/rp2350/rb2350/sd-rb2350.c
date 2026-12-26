/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "sd.h"
#include "sdmmc.h"
#include "storage.h"
#include "led.h"
#include "nvic-arm.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"
#include "sd-bus-rb2350.h"
#include <string.h>

/*
 * Storage driver for the SD card, the part that is the same for both bus
 * modes:
 * - detect if a card is inserted or removed
 * - start the card before the first transfer
 * - repeat failed transfers
 * - the functions that Rockbox calls (sd_*)
 *
 * The transfers are in sd-4bit-rb2350.c or sd-spi-rb2350.c, see
 * sd-bus-rb2350.h.
 */

/* After an unexpected loss of power, a card can need several seconds before it
 * answers again */
#define POWER_UP_TIMEOUT (10 * HZ)

#define MAX_RETRIES     3

/* Protects the card and the variable "card". Each transfer holds this lock. */
static struct mutex sd_mutex;

/*
 * card.initialized has three states:
 * - 1: the card is ready
 * - 0: the card must be initialized before the next transfer
 * - negative: the initialization failed, this is the error code
 */
static tCardInfo card;

/* The card possibly lost its power since the last initialization. card_init()
 * then retries for POWER_UP_TIMEOUT. */
static bool just_powered = true;

static long last_activity = -1;

/* Debounced state of the card detect switch, see sd_detect_tick() */
static bool present;

/* Reads the card detect switch directly, without debouncing */
static bool card_detect(void)
{
    return gpio_get(GPIO_SD_DETECT);
}

/*
 * Initializes the card if it is not ready. If just_powered is set, retries for
 * up to POWER_UP_TIMEOUT.
 *
 * The caller must hold sd_mutex.
 * Returns 0, -1 (no card) or the error code of sd_bus_card_init().
 */
static int card_init(void)
{
    if (card.initialized == 1)
        return 0;
    if (!card_detect())
        return -1;

    const long start = current_tick;
    int rc;
    while (1)
    {
        memset(&card, 0, sizeof(card));
        rc = sd_bus_card_init(&card);
        if (rc == 0 || !just_powered || !card_detect() ||
            !TIME_BEFORE(current_tick, start + POWER_UP_TIMEOUT))
            break;
        boot_guard_progress();
        sleep(HZ / 10);
    }
    just_powered = false;

    card.initialized = rc == 0 ? 1 : rc;
    usb_console_printf("SD card: %s (%d), after %ld ms",
                       rc == 0 ? "ready" : "failed", rc,
                       (current_tick - start) * (1000 / HZ));
    return rc;
}

/*
 * Checks after an error if the card was removed.
 *
 * The card detect switch can open for a moment when the player gets a shock.
 * If the switch is open, this function waits for one of two events:
 * - The switch closes again: the card is still there.
 * - sd_detect_tick() clears "present": the card was removed.
 *
 * Returns true if the card was removed.
 */
static bool card_gone(void)
{
    if (card_detect())
        return !present;

    while (present && !card_detect())
        sleep(1);

    just_powered = true;
    return !present;
}

/*
 * Reads or writes sectors. After an error, initializes the card and repeats
 * the whole transfer, up to MAX_RETRIES times.
 *
 * start, count: the sectors
 * rbuf:         destination for a read, NULL for a write
 * wbuf:         source for a write, NULL for a read
 * Returns 0, -1 (no card), -2 (sectors after the end of the card) or the error
 * code of the last try.
 */
static int transfer(sector_t start, int count, void *rbuf, const void *wbuf)
{
    int rc = -1;

    if (count <= 0)
        return count == 0 ? 0 : -1;

    mutex_lock(&sd_mutex);
    led(true);

    for (int try = 0; try < MAX_RETRIES; ++try)
    {
        rc = card_init();
        if (rc < 0)
        {
            card.initialized = 0;
            if (card_gone())
                break;
            continue;
        }

        if (start + count > card.numblocks)
        {
            rc = -2;
            break;
        }

        uint32_t addr = card.ocr & OCR_CCS ? start : start * SD_BLOCK_SIZE;
        rc = rbuf ? sd_bus_read(addr, count, rbuf)
                  : sd_bus_write(addr, count, wbuf);
        last_activity = current_tick;
        if (rc == 0)
        {
            boot_guard_progress();
            break;
        }

        card.initialized = 0;
        if (card_gone())
            break;
    }

    led(false);
    mutex_unlock(&sd_mutex);
    return rc;
}

int sd_read_sectors(IF_MD(int drive,) sector_t start, int count, void *buf)
{
    IF_MD((void)drive;)
    return transfer(start, count, buf, NULL);
}

int sd_write_sectors(IF_MD(int drive,) sector_t start, int count, const void *buf)
{
    IF_MD((void)drive;)
    return transfer(start, count, NULL, buf);
}

/* Tick task: debounces the card detect switch. When the switch has had a new
 * state for 250 ms, tells Rockbox that a card was inserted or removed. */
static void sd_detect_tick(void)
{
    static int count;

    if (card_detect() == present)
    {
        count = 0;
    }
    else if (++count >= HZ / 4)
    {
        count = 0;
        present = !present;
        queue_broadcast(present ? SYS_HOTSWAP_INSERTED : SYS_HOTSWAP_EXTRACTED, 0);
    }
}

/* Sets up the pins and the card detection. The first transfer initializes the
 * card. */
int sd_init(void)
{
    static bool initialized = false;

    if (initialized)
        return 0;

    mutex_init(&sd_mutex);

    gpio_init_input(GPIO_SD_DETECT, PAD_PUE);
    sd_bus_init();
    nvic_enable_irq(NVIC_IRQN_DMA_2);

    /* Wait until the pull-up resistor has charged the card detect line */
    sleep(MS_TO_TICKS(20));
    present = card_detect();
    tick_add_task(sd_detect_tick);
    initialized = true;
    return 0;
}

/* Receives messages from the storage thread */
int sd_event(long id, intptr_t data)
{
    if (id == SYS_HOTSWAP_INSERTED || id == SYS_HOTSWAP_EXTRACTED)
    {
        mutex_lock(&sd_mutex);
        card.initialized = 0;
        just_powered = true;
        mutex_unlock(&sd_mutex);
        return 0;
    }

    /* Rockbox saves changed settings when the storage thread sees that the
     * storage is idle. Without this code, the storage thread checks for this
     * only once after each transfer. A setting that changes later would not be
     * saved. So report the card as active only in the first second after a
     * transfer. After that the storage thread checks all the time. */

    if (id == Q_STORAGE_TICK &&
        TIME_BEFORE(current_tick, last_activity + HZ))
    {
        STG_EVENT_ASSERT_ACTIVE(STORAGE_SD_BIT);
    }
    return 0;
}

bool sd_present(IF_MD_NONVOID(int drive))
{
    IF_MD((void)drive;)
    return present;
}

bool sd_removable(IF_MD_NONVOID(int drive))
{
    IF_MD((void)drive;)
    return true;
}

long sd_last_disk_activity(void)
{
    return last_activity;
}

void sd_enable(bool on)
{
    (void)on;
}

tCardInfo *card_get_info_target(int card_no)
{
    (void)card_no;

    mutex_lock(&sd_mutex);
    card_init();
    mutex_unlock(&sd_mutex);
    return &card;
}
