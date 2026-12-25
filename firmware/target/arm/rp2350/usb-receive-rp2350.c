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

#ifdef HAVE_USB_CONSOLE

#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "file.h"
#include "dir.h"
#include "crc32.h"
#include "powermgmt.h"
#include "usb-console-rp2350.h"
#include "usb-receive-rp2350.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Stores files from the "put" command on the SD card.
 *
 * The work is divided between two parts, because an interrupt handler cannot
 * wait for the card:
 * - The interrupt handler of the console copies the data from USB to a ring
 *   buffer.
 * - A thread writes the data from the ring buffer to the card.
 */

#define PACKET_SIZE     64
#define BUFFER_SIZE     0x8000      /* must be a power of two */
#define WRITE_SIZE      0x2000      /* divides BUFFER_SIZE */
#define DATA_TIMEOUT    (5*HZ)
#define TEMP_SUFFIX     ".part"

enum receive_state
{
    RECEIVE_IDLE,
    RECEIVE_REQUESTED,      /* the thread must create the file */
    RECEIVE_DATA,           /* the received data belongs to the file */
    RECEIVE_ABORTED,        /* the thread must delete the file */
    /* The transfer has failed, but the computer can still send data. Ignore
     * the data until the computer closes the port. Otherwise the console would
     * run the contents of the file as commands. */
    RECEIVE_DISCARD,
};

static volatile enum receive_state state;
static uint32_t file_size, file_crc;
static char file_path[128];

/*
 * Ring buffer. head is the number of bytes received, tail is the number of
 * bytes written to the card. The position in the buffer is the number modulo
 * BUFFER_SIZE.
 */
static uint8_t buffer[BUFFER_SIZE] __attribute__((section(".psrambss")));
static volatile uint32_t head, tail;
static volatile uint32_t left_to_receive;

static struct semaphore wakeup;     /* wakes the thread */
static bool initialized;
static long thread_stack[0xc00 / sizeof(long)]
    __attribute__((section(".psrambss")));

void usb_receive_command(const char *args)
{
    char *end;

    if (state != RECEIVE_IDLE || !initialized)
    {
        usb_console_printf("put: failed, busy");
        return;
    }

    file_size = strtoul(args, &end, 10);
    file_crc = strtoul(end, &end, 16);
    while (*end == ' ')
        ++end;

    if (*end != '/' ||
        strlen(end) + sizeof(TEMP_SUFFIX) > sizeof(file_path))
    {
        usb_console_printf("put: failed, usage: put <size> <crc32> </path>");
        return;
    }
    strcpy(file_path, end);

    head = tail = 0;
    state = RECEIVE_REQUESTED;
    semaphore_release(&wakeup);
}

int usb_receive_data(const uint8_t *data, int count)
{
    if (state == RECEIVE_DISCARD)
        return count;
    if (state != RECEIVE_DATA)
        return 0;

    count = MIN((uint32_t)count, left_to_receive);
    for (int i = 0; i < count; ++i)
        buffer[(head + i) % BUFFER_SIZE] = data[i];
    head += count;
    left_to_receive -= count;

    if (head - tail >= WRITE_SIZE || left_to_receive == 0)
        semaphore_release(&wakeup);
    return count;
}

bool usb_receive_ready(void)
{
    return state != RECEIVE_DATA || BUFFER_SIZE - (head - tail) >= PACKET_SIZE;
}

void usb_receive_abort(void)
{
    if (state == RECEIVE_DISCARD)
        state = RECEIVE_IDLE;
    else if (state == RECEIVE_REQUESTED ||
             (state == RECEIVE_DATA && left_to_receive > 0))
    {
        state = RECEIVE_ABORTED;
        semaphore_release(&wakeup);
    }
}

/* Creates the missing directories of a path */
static void make_directories(const char *path)
{
    char dir[sizeof(file_path)];

    for (int i = 1; path[i]; ++i)
    {
        if (path[i] == '/')
        {
            memcpy(dir, path, i);
            dir[i] = '\0';
            if (!dir_exists(dir))
                mkdir(dir);
        }
    }
}

/*
 * Writes the data of a file to the card in blocks of WRITE_SIZE. Compares the
 * checksum at the end.
 *
 * fd: the open file
 * Returns NULL, or a text that describes the error.
 */
static const char *receive_contents(int fd)
{
    uint32_t left = file_size;
    uint32_t crc = 0xffffffff;

    while (left > 0)
    {
        uint32_t count = MIN(left, WRITE_SIZE);

        while (head - tail < count)
        {
            if (state != RECEIVE_DATA)
                return "aborted";
            uint32_t before = head;
            if (semaphore_wait(&wakeup, DATA_TIMEOUT) != OBJ_WAIT_SUCCEEDED &&
                head == before)
                return "no data";
        }

        const uint8_t *data = &buffer[tail % BUFFER_SIZE];
        crc = crc_32r(data, count, crc);
        if (write(fd, data, count) != (ssize_t)count)
            return "write error, is the card full?";

        left -= count;
        tail += count;
        usb_console_resume();
        reset_poweroff_timer();
    }

    return ~crc == file_crc ? NULL : "wrong checksum";
}

/*
 * Receives one file:
 *
 * 1. Check that the file does not exist. Create its directories.
 * 2. Create a temporary file. Tell the computer to send the data.
 * 3. Write the data.
 * 4. If there was no error, rename the temporary file. Otherwise delete it.
 *
 * Returns NULL, or a text that describes the error.
 */
static const char *receive_file(void)
{
    char temp[sizeof(file_path)];
    snprintf(temp, sizeof(temp), "%s" TEMP_SUFFIX, file_path);

    if (file_exists(file_path) || dir_exists(file_path))
        return "the file exists";

    make_directories(file_path);
    int fd = open(temp, O_CREAT|O_TRUNC|O_WRONLY, 0666);
    if (fd < 0)
        return "cannot create the file";

    left_to_receive = file_size;
    /* The computer can close the port at any time. The state is then
     * RECEIVE_ABORTED, and it must not be overwritten. */
    int irq = disable_irq_save();
    if (state == RECEIVE_REQUESTED)
        state = RECEIVE_DATA;
    restore_irq(irq);
    usb_console_printf("put: ready");

    const char *error = receive_contents(fd);
    if (close(fd) < 0 && !error)
        error = "write error";
    if (!error && rename(temp, file_path) < 0)
        error = "cannot rename the file";
    if (error)
        remove(temp);
    return error;
}

/* Thread: waits for a "put" command, receives the file and prints the
 * result */
static void receive_thread(void)
{
    while (1)
    {
        semaphore_wait(&wakeup, TIMEOUT_BLOCK);
        if (state != RECEIVE_REQUESTED && state != RECEIVE_ABORTED)
            continue;

        const char *error = receive_file();

        int irq = disable_irq_save();
        state = state == RECEIVE_DATA && left_to_receive > 0 ? RECEIVE_DISCARD
                                                             : RECEIVE_IDLE;
        restore_irq(irq);
        usb_console_resume();

        if (error)
            usb_console_printf("put: failed, %s", error);
        else
            usb_console_printf("put: done, %s", file_path);
    }
}

void usb_receive_init(void)
{
    semaphore_init(&wakeup, 1, 0);
    create_thread(receive_thread, thread_stack, sizeof(thread_stack), 0,
                  "usb receive" IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU));
    initialized = true;
}

#endif /* HAVE_USB_CONSOLE */
