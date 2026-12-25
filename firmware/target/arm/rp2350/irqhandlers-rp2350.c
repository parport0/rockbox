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

/* system-arm-micro.c includes this file. Do not compile it alone. */

/* The bootrom starts the firmware at crt0_start and does not use the reset
 * vector. So a jump through the reset vector is an error, and UIE reports
 * it. */
void reset_handler(void) __attribute__((alias("UIE")));

void timer1_0_irq_handler(void) ATTR_IRQ_HANDLER;
void dma0_irq_handler(void) ATTR_IRQ_HANDLER;
void dma1_irq_handler(void) ATTR_IRQ_HANDLER;
void dma2_irq_handler(void) ATTR_IRQ_HANDLER;
void usbctrl_irq_handler(void) ATTR_IRQ_HANDLER;
