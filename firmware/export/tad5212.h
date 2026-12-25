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
#ifndef __TAD5212_H__
#define __TAD5212_H__

#include <stdbool.h>
#include <stdint.h>

/* -79 dB to 0 dB, in steps of 0.5 dB */
AUDIOHW_SETTING(VOLUME, "dB", 1, 5, -790, 0, -250);

void audiohw_mute(bool mute);

/* Time from tad5212_wake() until the outputs have their final voltage. Play
 * silence during this time. */
#define TAD5212_RISE_MS     300

/*
 * Makes the DAC ready to play. The I2S clock must be running.
 *
 * Returns true if the outputs were off. They then need TAD5212_RISE_MS to
 * rise.
 */
bool tad5212_wake(void);

/*
 * Switches the outputs off and puts the DAC into sleep mode. If the DAC was
 * active, this takes 0.5 s. Other threads can run during this time.
 *
 * Returns true if the DAC sleeps. The I2S clock can then stop. Returns false
 * if another thread called tad5212_wake() during the 0.5 s.
 */
bool tad5212_sleep(void);

#endif /* __TAD5212_H__ */
