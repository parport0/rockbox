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
#include "dma-rp2350.h"

void dma_abort(uint32_t channel_mask)
{
    /* Disable the channels before the abort. Otherwise the abort can start a
     * channel again, or start the channel that is chained to it. This is
     * erratum RP2350-E5 in the RP2350 data sheet. */
    for (int ch = 0; ch < 16; ++ch)
    {
        if (channel_mask & (1u << ch))
            RP_CLR(DMA_AL1_CTRL(ch)) = DMA_CTRL_EN;
    }

    DMA_CHAN_ABORT = channel_mask;
    while (DMA_CHAN_ABORT & channel_mask);

    /* An aborted channel can still raise its interrupt. Clear it. */
    DMA_INTR = channel_mask;
}
