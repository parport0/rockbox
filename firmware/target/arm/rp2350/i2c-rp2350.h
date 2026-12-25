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
#ifndef __I2C_RP2350_H__
#define __I2C_RP2350_H__

#include <stddef.h>
#include <stdint.h>

/*
 * Writes to consecutive registers of an I2C device. Returns when the transfer
 * is complete. Other threads do not run during the transfer.
 *
 * device: 7 bit address of the device
 * reg:    first register
 * data:   the values
 * count:  number of registers
 * Returns 0, or -1 if the device does not answer.
 */
int rp2350_i2c_write(uint8_t device, uint8_t reg, const uint8_t *data, size_t count);

#endif /* __I2C_RP2350_H__ */
