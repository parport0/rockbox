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
#ifndef __RP2350_SYSTEM_TARGET_H__
#define __RP2350_SYSTEM_TARGET_H__

#define HAVE_TARGET_CORE_SLEEP
#include "system-arm.h"
#include "cpucache-arm.h"
#include "cpu.h"

/* DSB waits until all memory accesses are complete. ISB discards the
 * instructions that the processor has already fetched. */
#define arm_dsb()   asm volatile("dsb" ::: "memory")
#define arm_isb()   asm volatile("isb" ::: "memory")

/*
 * Places a function in SRAM. Use it for code that runs while the flash cannot
 * be read. Also use it for interrupt handlers that must not wait for the
 * flash.
 */
#define SRAM_CODE_ATTR __attribute__((noinline, section(".icode")))

/* Time since the start in microseconds. Wraps to 0 after 71 minutes
 * (2^32 us). */
static inline uint32_t usec_timer(void)
{
    return TIMER_RAWL(TIMER0_BASE);
}

/* Waits for at least us microseconds. Other threads do not run during the
 * wait. */
static inline void udelay(uint32_t us)
{
    uint32_t start = usec_timer();
    while (usec_timer() - start <= us);
}

/*
 * The system clock for each group of sample rates.
 *
 * The I2S clock is the system clock divided by an integer. A divider with a
 * fraction would give clock periods of different lengths. So the system clock
 * changes with the sample rate.
 *
 * "ppm" is the remaining error of the sample rate.
 */
enum rp2350_sys_clock
{
    SYS_CLOCK_48K,      /* 147.4 MHz = 6 * 512 * 48 kHz - 186 ppm */
    SYS_CLOCK_44K1,     /* 135.4 MHz = 6 * 512 * 44.1 kHz - 344 ppm */
};

/* Changes the system clock. Interrupts are masked during the change. The speed
 * of all peripherals that use the system clock changes too. */
void rp2350_set_sys_clock(enum rp2350_sys_clock clock);

/*
 * Waits for an interrupt and stops unused clocks during the wait.
 *
 * Call it with interrupts masked. The interrupt handler runs when the caller
 * enables interrupts again.
 */
void rp2350_sleep(void);

static inline void core_sleep(void)
{
    rp2350_sleep();
    enable_irq();
}

/* Time in rp2350_sleep() since the start, in microseconds. Wraps to 0 after
 * 2^32 us. */
extern uint32_t rp2350_sleep_time;

/*
 * Resets peripherals. Returns when they are ready.
 *
 * mask: RESET_* bits
 */
void rp2350_reset_block(uint32_t mask);

/* Resets the chip with the watchdog. Only the oscillators continue to run. The
 * records of the boot guard stay valid. */
void rp2350_chip_reset(void) NORETURN_ATTR;

#endif /* __RP2350_SYSTEM_TARGET_H__ */
