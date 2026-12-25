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
#include "adc.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"

/*
 * Pause between two measurements. Each measurement takes some charge from the
 * battery divider. The divider has a resistance of 500 kOhm, so its voltage
 * recovers slowly.
 */
#define SETTLE_US   200

void adc_init(void)
{
    rp2350_reset_block(RESET_ADC);
    ADC_CS = ADC_CS_EN;
    while (!(ADC_CS & ADC_CS_READY));
}

static unsigned short adc_sample(int channel)
{
    int irq = disable_irq_save();
    ADC_CS = ADC_CS_EN | ADC_CS_AINSEL(channel) | ADC_CS_START_ONCE;
    while (!(ADC_CS & ADC_CS_READY));
    unsigned short result = ADC_RESULT;
    restore_irq(irq);
    return result;
}

/*
 * Measures the voltage at an ADC input.
 *
 * Returns the average of 4 measurements, 0 to 4095. 4095 is 3.3 V.
 */
unsigned short adc_read(int channel)
{
    uint32_t sum = 0;

    for (int i = 0; i < 4; ++i)
    {
        udelay(SETTLE_US);
        sum += adc_sample(channel);
    }

    return sum / 4;
}
