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
#ifndef __GPIO_RP2350_H__
#define __GPIO_RP2350_H__

#include <stdbool.h>
#include "cpu.h"

/* Functions of a pin, for IO_BANK0_CTRL */
#define GPIO_FUNC_SPI   1
#define GPIO_FUNC_I2C   3
#define GPIO_FUNC_SIO   5
#define GPIO_FUNC_PIO0  6
#define GPIO_FUNC_PIO1  7
#define GPIO_FUNC_PIO2  8
#define GPIO_FUNC_XIP   9
#define GPIO_FUNC_NULL  0x1f

/* The first three functions are always inlined. Some callers run from SRAM
 * while the flash cannot be read, so they must not call code in flash. */

/*
 * Connects a pin to a peripheral.
 *
 * pin:  GPIO number
 * func: GPIO_FUNC_*
 * pad:  PAD_* bits: pull-up or pull-down, drive strength, input enable
 */
static inline __attribute__((always_inline))
void gpio_set_function(int pin, int func, uint32_t pad)
{
    /* Set the function first and the pad second. After a reset the pin is
     * isolated (RP2350 data sheet, section 9.7). The write to the pad
     * register ends the isolation, and the pin must have its function at
     * that moment. */
    IO_BANK0_CTRL(pin) = func;
    PADS_BANK0(pin) = pad;
}

static inline __attribute__((always_inline))
bool gpio_get(int pin)
{
    return (SIO_GPIO_IN(pin / 32) >> (pin % 32)) & 1;
}

static inline __attribute__((always_inline))
void gpio_put(int pin, bool level)
{
    if (level)
        SIO_GPIO_OUT_SET(pin / 32) = 1u << (pin % 32);
    else
        SIO_GPIO_OUT_CLR(pin / 32) = 1u << (pin % 32);
}

/*
 * Makes a pin a digital input.
 *
 * pull: PAD_PUE (pull-up), PAD_PDE (pull-down) or 0
 */
static inline void gpio_init_input(int pin, uint32_t pull)
{
    SIO_GPIO_OE_CLR(pin / 32) = 1u << (pin % 32);
    gpio_set_function(pin, GPIO_FUNC_SIO, PAD_IE | PAD_SCHMITT | pull);
}

/*
 * Makes a pin an output. Sets the level first, so the pin never has the wrong
 * level.
 *
 * level: first level of the output
 * drive: PAD_DRIVE_*
 */
static inline void gpio_init_output(int pin, bool level, uint32_t drive)
{
    gpio_put(pin, level);
    SIO_GPIO_OE_SET(pin / 32) = 1u << (pin % 32);
    gpio_set_function(pin, GPIO_FUNC_SIO, PAD_IE | drive);
}

#endif /* __GPIO_RP2350_H__ */
