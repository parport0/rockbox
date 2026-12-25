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
#ifndef __USB_CONSOLE_RP2350_H__
#define __USB_CONSOLE_RP2350_H__

#include <stdbool.h>
#include "config.h"
#include "gcc_extensions.h"

/*
 * Debug console on a USB serial port. It shows messages of the firmware and
 * accepts commands. The command "help" lists all commands.
 *
 * Only builds with the configure option --usb-console contain the console. Any
 * computer that the player is connected to can use it to press buttons, read
 * the screen and store files.
 *
 * The console does not use the USB stack of Rockbox or the kernel. So it works
 * during the start, on the panic screen, and when threads hang.
 *
 * The console keeps the last USB_CONSOLE_LOG_SIZE bytes of its output. A
 * program that opens the port receives them first.
 */
#ifdef HAVE_USB_CONSOLE

#define USB_CONSOLE_LOG_SIZE 8192   /* must be a power of two */

/* Starts the USB controller. Prints the last failure that the boot guard has
 * recorded. */
void usb_console_init(void);

/* Prints a line with the time in front. Does not wait. Any code can call this,
 * also interrupt handlers. */
void usb_console_printf(const char *fmt, ...) ATTRIBUTE_PRINTF(1, 2);

/* Does the work of the USB interrupt handler. Call it in loops that run with
 * interrupts masked. */
void usb_console_poll(void);

/* Returns true if a computer is connected and active (not suspended) */
bool usb_console_connected(void);

/* Allows the computer to continue the transfer of a file. Call it when
 * usb_receive_ready() is true again. */
void usb_console_resume(void);

/* Returns the buttons that the "key" command holds down, as BUTTON_* bits */
int usb_console_buttons(void);

#else

#define usb_console_init()          do { } while (0)
#define usb_console_printf(...)     do { } while (0)
#define usb_console_poll()          do { } while (0)
#define usb_console_connected()     false
#define usb_console_buttons()       0

#endif /* HAVE_USB_CONSOLE */

#endif /* __USB_CONSOLE_RP2350_H__ */
