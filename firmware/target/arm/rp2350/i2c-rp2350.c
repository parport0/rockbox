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
#include "kernel.h"
#include "i2c.h"
#include "i2c-rp2350.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"

#define I2C_FREQ        100000
#define I2C_TIMEOUT_US  2000        /* one byte takes 90 us */
#define I2C             I2C0_BASE

static struct mutex i2c_mutex;

/* Resets the I2C controller and sets its timing to 100 kHz */
static void i2c_reset(void)
{
    rp2350_reset_block(RESET_I2C0);

    const uint32_t period = CPU_FREQ / I2C_FREQ;
    const uint32_t low = period * 3 / 5;

    /* The controller calls this setting "fast mode". It works for all speeds
     * up to 400 kHz. */
    I2C_ENABLE(I2C) = 0;
    I2C_CON(I2C) = I2C_CON_MASTER | I2C_CON_SPEED_FAST | I2C_CON_RESTART_EN |
                   I2C_CON_SLAVE_DIS | I2C_CON_TX_EMPTY;
    I2C_FS_SCL_HCNT(I2C) = period - low;
    I2C_FS_SCL_LCNT(I2C) = low;
    I2C_FS_SPKLEN(I2C) = low / 16;
    I2C_SDA_HOLD(I2C) = CPU_FREQ / 1000000 * 3 / 10 + 1;    /* 300 ns */
    I2C_TX_TL(I2C) = 0;
}

void i2c_init(void)
{
    mutex_init(&i2c_mutex);

    const uint32_t pad = PAD_IE | PAD_SCHMITT | PAD_PUE | PAD_DRIVE_12MA;
    gpio_set_function(GPIO_I2C_SDA, GPIO_FUNC_I2C, pad);
    gpio_set_function(GPIO_I2C_SCL, GPIO_FUNC_I2C, pad);
    i2c_reset();
}

/*
 * Waits until a register has at least one of the bits in mask.
 *
 * reg:  the register
 * mask: the bits
 * Returns false if the device does not answer, or after I2C_TIMEOUT_US.
 */
static bool i2c_wait(volatile uint32_t *reg, uint32_t mask)
{
    uint32_t start = usec_timer();
    while (!(*reg & mask))
    {
        if (I2C_RAW_INTR(I2C) & I2C_INTR_TX_ABRT)
            return false;
        if (usec_timer() - start > I2C_TIMEOUT_US)
            return false;
    }
    return true;
}

int rp2350_i2c_write(uint8_t device, uint8_t reg, const uint8_t *data, size_t count)
{
    bool ok;

    mutex_lock(&i2c_mutex);

    I2C_ENABLE(I2C) = 0;
    I2C_TAR(I2C) = device;
    I2C_ENABLE(I2C) = 1;

    ok = i2c_wait(&I2C_STATUS(I2C), I2C_STATUS_TFNF);
    I2C_DATA_CMD(I2C) = reg | (count == 0 ? I2C_CMD_STOP : 0);

    for (size_t i = 0; i < count && ok; ++i)
    {
        uint32_t cmd = (i == count - 1) ? I2C_CMD_STOP : 0;

        ok = i2c_wait(&I2C_STATUS(I2C), I2C_STATUS_TFNF);
        if (ok)
            I2C_DATA_CMD(I2C) = cmd | data[i];
    }

    if (ok)
        ok = i2c_wait(&I2C_RAW_INTR(I2C), I2C_INTR_STOP_DET) &&
             !(I2C_RAW_INTR(I2C) & I2C_INTR_TX_ABRT);

    if (ok)
        (void)I2C_CLR_STOP_DET(I2C);
    else
        i2c_reset();    /* recovers from every state it can be stuck in */

    mutex_unlock(&i2c_mutex);
    return ok ? 0 : -1;
}
