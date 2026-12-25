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

    .syntax unified
    .text

    .section .vectors.platform,"ax",%progbits

/* The interrupt handlers of the chip, in the order of the interrupt
 * numbers. Unused interrupts have the handler UIE, which shows a panic with
 * the number. */
    .global __vectors_platform
__vectors_platform:
    .word   UIE                         /* [ 0] TIMER0_0 */
    .word   UIE                         /* [ 1] TIMER0_1 */
    .word   UIE                         /* [ 2] TIMER0_2 */
    .word   UIE                         /* [ 3] TIMER0_3 */
    .word   timer1_0_irq_handler        /* [ 4] TIMER1_0 */
    .word   UIE                         /* [ 5] TIMER1_1 */
    .word   UIE                         /* [ 6] TIMER1_2 */
    .word   UIE                         /* [ 7] TIMER1_3 */
    .word   UIE                         /* [ 8] PWM_WRAP_0 */
    .word   UIE                         /* [ 9] PWM_WRAP_1 */
    .word   dma0_irq_handler            /* [10] DMA_0 */
    .word   dma1_irq_handler            /* [11] DMA_1 */
    .word   dma2_irq_handler            /* [12] DMA_2 */
    .word   UIE                         /* [13] DMA_3 */
#ifdef HAVE_USB_CONSOLE
    .word   usbctrl_irq_handler         /* [14] USBCTRL */
#else
    .word   UIE                         /* [14] USBCTRL */
#endif
    .rept   37
    .word   UIE                         /* [15] to [51] */
    .endr
