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
#include "timer.h"
#include "nvic-arm.h"

/*
 * The timer for plugins, see firmware/timer.c.
 *
 * It uses TIMER1, which counts microseconds. An alarm raises an interrupt when
 * the counter is equal to the alarm time. The interrupt handler then sets the
 * next alarm.
 */

static uint32_t timer_period;       /* in microseconds */

/* Sets the alarm to a time. If this time is in the past, sets the alarm to the
 * next possible time. */
static void timer_arm_next(uint32_t time)
{
    TIMER_ALARM0(TIMER1_BASE) = time;

    /* The alarm needs an exact match. A time in the past would only match
     * after the counter wraps, up to 71 minutes later. */
    uint32_t now = TIMER_RAWL(TIMER1_BASE);
    if ((int32_t)(time - now) <= 0)
        TIMER_ALARM0(TIMER1_BASE) = now + 2;
}

/*
 * Sets the period of the timer. A running timer continues with the new period.
 *
 * cycles: period in microseconds (TIMER_FREQ is 1 MHz)
 * start:  true if a new user takes the timer. The function informs the
 *         previous user and starts the timer.
 * Returns false if the period is not possible.
 */
bool timer_set(long cycles, bool start)
{
    if (cycles <= 0)
        return false;

    if (start && pfn_unregister)
    {
        pfn_unregister();
        pfn_unregister = NULL;
    }

    int irq = disable_irq_save();
    timer_period = cycles;
    if (TIMER_ARMED(TIMER1_BASE) & 1)
        timer_arm_next(TIMER_RAWL(TIMER1_BASE) + timer_period);
    restore_irq(irq);

    return start ? timer_start() : true;
}

bool timer_start(void)
{
    int irq = disable_irq_save();
    TIMER_INTR(TIMER1_BASE) = 1;
    TIMER_INTE(TIMER1_BASE) = 1;
    timer_arm_next(TIMER_RAWL(TIMER1_BASE) + timer_period);
    nvic_enable_irq(NVIC_IRQN_TIMER1_0);
    restore_irq(irq);
    return true;
}

void timer_stop(void)
{
    nvic_disable_irq_sync(NVIC_IRQN_TIMER1_0);
    TIMER_INTE(TIMER1_BASE) = 0;
    TIMER_ARMED(TIMER1_BASE) = 1;   /* a write disarms the alarm */
    TIMER_INTR(TIMER1_BASE) = 1;
    nvic_clear_pending_irq(NVIC_IRQN_TIMER1_0);
}

void timer1_0_irq_handler(void)
{
    TIMER_INTR(TIMER1_BASE) = 1;

    /* Add the period to the last alarm time, not to the current time. So a
     * late interrupt does not delay the alarms after it. */
    timer_arm_next(TIMER_ALARM0(TIMER1_BASE) + timer_period);

    if (pfn_timer)
        pfn_timer();
}
