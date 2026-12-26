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
#ifndef __BLUETOOTH_RP2350_H__
#define __BLUETOOTH_RP2350_H__

#include "bt-port.h"

/* Bluetooth headphones, the interface for the menu and the USB console */

#define BLUETOOTH_MAX_PAIRED    4
#define BLUETOOTH_MAX_FOUND     8

struct bluetooth_device
{
    uint8_t address[BT_ADDRESS_LEN];
    char name[BT_NAME_LEN];             /* empty if unknown */
};

struct bluetooth_info
{
    enum { BLUETOOTH_OFF, BLUETOOTH_STARTING, BLUETOOTH_ON,
           BLUETOOTH_STOPPING } radio;
    enum { BLUETOOTH_DISCONNECTED, BLUETOOTH_CONNECTING,
           BLUETOOTH_CONNECTED } link;
    struct bluetooth_device device;     /* the headphones of the connection */
    bool searching;
    int paired_count, found_count;
    struct bluetooth_device paired[BLUETOOTH_MAX_PAIRED];
    struct bluetooth_device found[BLUETOOTH_MAX_FOUND];     /* not paired
                                                             * yet */
};

/* Gets the current state for the menu */
void bluetooth_get_info(struct bluetooth_info *info);

/*
 * Runs a command. Returns at once, and bluetooth_get_info() shows the result
 * later. If the thread has not started the previous command yet, the new
 * command is ignored. An interrupt handler can call this function.
 *
 *   on, off             switch the radio
 *   scan                search for headphones for about 10 seconds
 *   connect [<address>] connect to these headphones, and pair with them if
 *                       necessary. Without address: the last headphones.
 *   disconnect
 *   forget [<address>]  delete this pairing. Without address: all pairings.
 *   status              print the state on the USB console
 *
 * An address is 6 bytes in hex, with or without colons.
 */
void bluetooth_command(const char *cmd);

/* Call this after each change of global_status.volume. Returns true if the
 * headphones set the volume, or false if the player must scale the audio. */
bool bluetooth_sets_volume(void);

/* Cuts the power of the radio at once. Call this when the player goes to
 * standby. */
void bluetooth_power_off(void);

#endif
