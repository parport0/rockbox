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
#ifndef __USB_RECEIVE_RP2350_H__
#define __USB_RECEIVE_RP2350_H__

#include <stdbool.h>
#include <stdint.h>

/*
 * The command "put" of the USB console. It stores a file on the SD card. The
 * program for the computer is utils/rb2350/put.py.
 *
 * 1. Computer: "put <size> <CRC-32 in hex> <absolute path>"
 * 2. Player: "put: ready"
 * 3. Computer: the contents of the file, as raw bytes
 * 4. Player: "put: done"
 *
 * If there is an error, the player sends "put: failed" and a reason in step 2
 * or 4.
 *
 * The command creates missing directories. It never overwrites an existing
 * file. The file has a temporary name until the checksum was compared.
 */

/* Creates the thread that writes to the SD card */
void usb_receive_init(void);

/* The interrupt handler of the console calls the functions below */

/*
 * Starts a transfer.
 *
 * args: the text after "put "
 */
void usb_receive_command(const char *args);

/*
 * Accepts data from the computer, if it belongs to a file.
 *
 * Returns the number of bytes that were accepted. The other bytes are
 * commands.
 */
int usb_receive_data(const uint8_t *data, int count);

/* Returns true if the buffer has space for another packet */
bool usb_receive_ready(void);

/* Stops an incomplete transfer. Call it when the port was closed or the
 * computer was disconnected. */
void usb_receive_abort(void);

#endif /* __USB_RECEIVE_RP2350_H__ */
