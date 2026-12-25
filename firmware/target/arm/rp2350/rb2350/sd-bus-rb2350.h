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
#ifndef __SD_BUS_RB2350_H__
#define __SD_BUS_RB2350_H__

#include "sdmmc.h"

/*
 * Interface between sd-rb2350.c and the code that talks to the SD card,
 * sd-spi-rb2350.c.
 *
 * The error codes are negative. Each step that can fail has its own code.
 *
 * These functions have no lock. The caller must make sure that only one thread
 * uses them.
 */

/*
 * CCS (card capacity status), a bit in tCardInfo.ocr. It selects the unit of
 * addresses:
 * - 1: the address is a block number (SDHC and SDXC cards)
 * - 0: the address is a byte offset (SDSC cards)
 */
#define OCR_CCS     (1u << 30)

/* Sets up the pins and the peripherals. Call it once, before the other
 * functions. */
void sd_bus_init(void);

/*
 * Resets and initializes the card. Also call it after a failed transfer.
 *
 * card: must be filled with zeros. Gets the registers and the size of the
 *       card. The driver keeps this pointer, so it must stay valid.
 * Returns 0 or a negative error code.
 */
int sd_bus_card_init(tCardInfo *card);

/*
 * Read or write blocks of 512 bytes. The functions return when the transfer is
 * complete. Other threads can run during the transfer.
 *
 * addr:  first block. For the unit see OCR_CCS.
 * count: number of blocks, at least 1
 * buf:   data, no alignment is necessary
 * Return 0 or a negative error code. After an error, call sd_bus_card_init().
 */
int sd_bus_read(uint32_t addr, int count, uint8_t *buf);
int sd_bus_write(uint32_t addr, int count, const uint8_t *buf);

#endif /* __SD_BUS_RB2350_H__ */
