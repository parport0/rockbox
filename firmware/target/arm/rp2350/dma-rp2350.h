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
#ifndef __DMA_RP2350_H__
#define __DMA_RP2350_H__

#include "cpu.h"

/* DMA channels and DMA interrupt lines, and what uses them */
#define DMA_CH_AUDIO_A  0   /* channels A and B are chained to each other */
#define DMA_CH_AUDIO_B  1
#define DMA_CH_LCD      2
#define DMA_CH_SD_TX    3
#define DMA_CH_SD_RX    4
#define DMA_CH_RADIO_TX 5
#define DMA_CH_RADIO_RX 6

#define DMA_IRQ_AUDIO   0
#define DMA_IRQ_LCD     1
#define DMA_IRQ_SD      2

/*
 * Stops DMA channels. Returns when their last memory access is complete.
 *
 * channel_mask: bit n is for channel n
 */
void dma_abort(uint32_t channel_mask);

#endif /* __DMA_RP2350_H__ */
