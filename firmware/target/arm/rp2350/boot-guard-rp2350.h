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
#ifndef __BOOT_GUARD_RP2350_H__
#define __BOOT_GUARD_RP2350_H__

#include <stdbool.h>
#include <stdint.h>
#include "gcc_extensions.h"

/*
 * The boot guard makes sure that a new firmware can always be installed. The
 * BOOT button of the board is inside the case, so the guard has three other
 * ways to enter the USB bootloader:
 *
 * 1. Hold both escape buttons (GPIO_ESCAPE_1 and GPIO_ESCAPE_2) and switch the
 *    player on. The guard checks them before any driver runs.
 * 2. Hold both escape buttons for 3 seconds at any time, also on the panic
 *    screen. The tick interrupt checks them, so this works if threads hang.
 * 3. After three consecutive failed starts, the guard enters the bootloader by
 *    itself.
 *
 * A start is good if the player runs for BOOT_GUARD_CONFIRM_TICKS after it has
 * reached the menu. A start has failed if a panic or a hang comes before that.
 *
 * The guard finds two types of hang:
 * - Interrupts stay masked. The tick interrupt reloads the watchdog. Without
 *   the tick, the watchdog resets the chip after 12 s.
 * - Only the threads hang. During the start, the tick interrupt checks for
 *   progress. Progress is a display update or an SD card transfer. After 30 s
 *   without progress, the guard resets the chip. The total time of a start has
 *   no limit, because a database update can take minutes.
 *
 * The guard also records what the player did at the time of the failure. The
 * record is in SRAM and survives a reset. When the guard enters the
 * bootloader, it writes the record to flash. The debug menu shows the record.
 */
#define BOOT_GUARD_CONFIRM_TICKS (10 * HZ)

#define BOOT_GUARD_RETURNS  12

/* Record of a failure */
struct boot_guard_record
{
    uint32_t magic;
    uint32_t failed_starts;     /* consecutive, with this one */
    char     reason[32];
    struct
    {
        uint32_t uptime_ms;
        uint32_t pc;
        uint32_t lr;
        char     thread[12];
        /* Possible return addresses from the stack. The most recent call is
         * first. */
        uint32_t returns[BOOT_GUARD_RETURNS];
    } snap;
};

/*
 * First check of a start. crt0 calls this before everything else.
 *
 * 1. If the last start failed, keep its record.
 * 2. If the escape buttons are pressed, or after too many failed starts, enter
 *    the bootloader. The function then does not return.
 * 3. Count this start as failed until it is confirmed.
 * 4. Start the watchdog.
 *
 * .data and .bss are not ready yet, so this function must not use them.
 */
void boot_guard_early(void);

/*
 * Regular work of the guard. The kernel tick interrupt calls this.
 *
 * 1. Reload the watchdog and check the escape buttons.
 * 2. Take a snapshot for the record.
 * 3. During the start, check if the start hangs or if it is good.
 */
void boot_guard_tick(void);

/* Reloads the watchdog and checks the escape buttons. Call this in loops that
 * run with interrupts masked, because the tick does not run there. */
void boot_guard_poll(void);

/* Reports progress during the start. Drivers call this after a successful
 * operation. Without progress, the guard assumes that the start hangs. */
void boot_guard_progress(void);

/* Reports that the main thread is ready to enter the menu */
void boot_guard_started(void);

/* Call this before an intended reset. The reset then does not count as a
 * failure. */
void boot_guard_clean_reset(void);

/* Returns true if this start is already confirmed as good */
bool boot_guard_confirmed(void);

/* Records a panic. After a processor fault, call boot_guard_fault() first. It
 * stores the place of the fault. */
void boot_guard_panic(const char *message);
void boot_guard_fault(uint32_t pc, uint32_t lr);

/*
 * Returns the record of the last failure, or NULL if there is none.
 *
 * If the start before this one failed, this is its record. Otherwise it is the
 * record in flash.
 */
const struct boot_guard_record *boot_guard_last_failure(void);

/*
 * Restarts into the bootloader. Does not return.
 *
 * reason: text for a record in flash. NULL writes no record, but a panic is
 *         always recorded.
 */
void boot_guard_enter_bootloader(const char *reason) NORETURN_ATTR;

#endif /* __BOOT_GUARD_RP2350_H__ */
