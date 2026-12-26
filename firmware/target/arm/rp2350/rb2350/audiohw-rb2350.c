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
#include "audiohw.h"
#include "panic.h"
#include "pcm_sw_volume.h"
#include "i2c-rp2350.h"
#ifdef HAVE_BLUETOOTH
#include "bluetooth/bluetooth-rp2350.h"
#endif

/*
 * Driver for the DAC, a Texas Instruments TAD5212 with a headphone output.
 * "Data sheet" in this file means the TAD5212 data sheet.
 *
 * The player writes the registers over I2C. The audio data comes over I2S, see
 * pcm-rb2350.c. The DAC uses the I2S bit clock as its only clock. So I2S
 * must run from the moment when the DAC becomes active until it sleeps.
 *
 * The states of the DAC:
 * - asleep: the lowest current. The DAC keeps its settings.
 * - active: the outputs are on.
 * - falling: the outputs are off, and their voltage falls. Sleep mode follows.
 */
#define TAD5212_ADDR        0x50

/* Register addresses */
#define TAD_PAGE            0x00
#define TAD_SW_RESET        0x01
#define TAD_DEV_MISC_CFG    0x02
#define TAD_DAC_CFG_A0      0x06
#define TAD_PASI_CFG0       0x1a
#define TAD_CLK_CFG2        0x34
#define TAD_PWR_TUNE_1      0x4f
#define TAD_OUT1_CFG0       0x64
#define TAD_OUT1_CFG1       0x65
#define TAD_OUT1_CFG2       0x66
#define TAD_CH1A_VOLUME     0x67
#define TAD_CH1B_VOLUME     0x69
#define TAD_CH_ENABLE       0x76
#define TAD_PWR_CFG         0x78

#define MISC_SLEEP          0x00
#define MISC_ACTIVE         0x09    /* awake, voltage reference on */
#define PWR_OFF             0x00
#define PWR_DAC             0x40

/* Delays from the data sheet (section 6.4.1), with a margin */
#define WAKE_US             5000    /* 2 ms, also for the voltage reference */
#define SLEEP_US            12000   /* data sheet: 10 ms without I2C access */

/*
 * Time to wait between "outputs off" and sleep mode.
 *
 * After "outputs off", the output voltage falls from 1.65 V to 0.4 V in
 * 330 ms. This makes a faint pop in the headphones. In sleep mode the voltage
 * would stay, and the output capacitors would stay charged. The next power-up
 * would then make a loud pop.
 */
#define FALL_TICKS          (HZ/2)

#define VOLUME_MUTE         0x00
#define VOLUME_0DB          0xc9

/*
 * How the outputs start: through a resistor of 1 kOhm, for 250 ms.
 *
 * Each output has a rest voltage of 1.65 V. A capacitor of 47 uF is between
 * each output and the headphones. When the outputs start, the charge current
 * of the capacitors flows through the headphones. This makes a pop.
 *
 * No setting of the DAC prevents this pop. The resistor limits the current.
 * 1 kOhm is the largest value that the DAC has, so it gives the softest pop.
 * After 250 ms the capacitors are charged.
 *
 * Each start of the outputs makes a pop, also with charged capacitors. The
 * reason: the DAC first pulls the outputs down for some milliseconds. So the
 * DAC stays active during short pauses, see IDLE_TIMEOUT in pcm-rb2350.c.
 */
#define DEPOP_1K_250MS      0x06

/*
 * Time that the DAC needs to mute its outputs.
 *
 * The I2S clock stops for a moment when the sample rate changes. If the DAC is
 * not muted, it then restarts its outputs, which makes a pop.
 */
#define MUTE_US             20000

static enum
{
    DAC_NONE,
    DAC_ASLEEP,     /* only DEV_MISC_CFG accepts writes */
    DAC_FALLING,    /* outputs off, voltage falls, see FALL_TICKS */
    DAC_ACTIVE,
} state;

static uint32_t asleep_since;

/*
 * Writes one register.
 *
 * reg:   address of the register
 * value: new value
 * Returns false if the DAC does not answer.
 */
static bool tad_write(uint8_t reg, uint8_t value)
{
    return rp2350_i2c_write(TAD5212_ADDR, reg, &value, 1) == 0;
}

/* The settings that audiohw_postinit() writes */
static const struct
{
    uint8_t reg;
    uint8_t value;
} init_seq[] = {
    { 0x19,             0x40 },     /* two data channels */
    { TAD_PASI_CFG0,    0x70 },     /* I2S format, 32 bits per channel */
    { TAD_CLK_CFG2,     0xc0 },     /* PLL off, saves 1/3 of the current */
    { TAD_PWR_TUNE_1,   0x04 },     /* digital filter without PLL */
    { TAD_OUT1_CFG0,    0x24 },     /* two single-ended outputs */
    { TAD_OUT1_CFG1,    0x60 },     /* headphone drivers */
    { TAD_OUT1_CFG2,    0x60 },
    { TAD_CH1A_VOLUME,  VOLUME_0DB },
    { TAD_CH1B_VOLUME,  VOLUME_0DB },
    { 0x29,             0x30 },     /* right channel in the second slot */
    { TAD_DAC_CFG_A0,   DEPOP_1K_250MS },
    { TAD_CH_ENABLE,    0x0c },     /* output channels 1 and 2 */
};

static void enter_sleep(void)
{
    tad_write(TAD_DEV_MISC_CFG, MISC_SLEEP);
    asleep_since = usec_timer();
    state = DAC_ASLEEP;
}

void audiohw_init(void)
{
}

/*
 * Sets the DAC up:
 *
 * 1. Reset it.
 * 2. Wake it.
 * 3. Write the settings.
 * 4. Put it into sleep mode. It keeps the settings.
 */
void audiohw_postinit(void)
{
    bool ok = tad_write(TAD_PAGE, 0) && tad_write(TAD_SW_RESET, 1);
    sleep(MS_TO_TICKS(10) + 1);
    ok = ok && tad_write(TAD_PAGE, 0) &&
         tad_write(TAD_DEV_MISC_CFG, MISC_ACTIVE);
    sleep(MS_TO_TICKS(10) + 1);

    for (unsigned int i = 0; i < ARRAYLEN(init_seq) && ok; ++i)
        ok = tad_write(init_seq[i].reg, init_seq[i].value);

    if (!ok)
        panicf("DAC does not answer");

    enter_sleep();
}

/* This function must not let other threads run. output_start() in
 * pcm-rb2350.c calls it in the middle of a playback start. */
bool tad5212_wake(void)
{
    if (state == DAC_NONE || state == DAC_ACTIVE)
        return false;

    if (state == DAC_ASLEEP)
    {
        while (usec_timer() - asleep_since < SLEEP_US);
        tad_write(TAD_DEV_MISC_CFG, MISC_ACTIVE);
        udelay(WAKE_US);
    }

    tad_write(TAD_PWR_CFG, PWR_DAC);
    state = DAC_ACTIVE;
    return true;
}

bool tad5212_sleep(void)
{
    if (state == DAC_ACTIVE)
    {
        state = DAC_FALLING;
        tad_write(TAD_PWR_CFG, PWR_OFF);
        sleep(FALL_TICKS);

        /* Another thread can call tad5212_wake() during the sleep() above. The
         * state is then DAC_ACTIVE. */
        if (state == DAC_FALLING)
            enter_sleep();
    }

    return state == DAC_ASLEEP;
}

void audiohw_close(void)
{
    tad5212_sleep();
    state = DAC_NONE;
}

void audiohw_mute(bool mute)
{
    if (state != DAC_ACTIVE)
        return;

    uint8_t volume = mute ? VOLUME_MUTE : VOLUME_0DB;
    tad_write(TAD_CH1A_VOLUME, volume);
    tad_write(TAD_CH1B_VOLUME, volume);
    if (mute)
        udelay(MUTE_US);
}

/* Rockbox calculates the volume in software. The DAC always plays at 0 dB. */
void audiohw_set_volume(int vol_l, int vol_r)
{
#ifdef HAVE_BLUETOOTH
    if (bluetooth_sets_volume())
    {
        /* Keep only the balance between left and right */
        int highest = MAX(vol_l, vol_r);
        vol_l -= highest;
        vol_r -= highest;
    }
#endif
    pcm_set_master_volume(vol_l, vol_r);
}
