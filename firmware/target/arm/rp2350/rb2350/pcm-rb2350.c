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
#include "thread.h"
#include "pcm.h"
#include "pcm_sampr.h"
#include "pcm-internal.h"
#include "pcm-target.h"
#include "audiohw.h"
#include "nvic-arm.h"
#include "dma-rp2350.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include <stdatomic.h>
#include <string.h>

/*
 * Audio output to the DAC over I2S.
 *
 * The path of the samples:
 * 1. The Rockbox mixer provides buffers with samples.
 * 2. ring_refill() copies the samples into a ring buffer. The ring has two
 *    halves.
 * 3. Two DMA channels send the ring to PIO1, one channel for each half. When
 *    one channel is complete, it starts the other channel. So the output never
 *    stops by itself.
 * 4. A PIO program sends the samples to the DAC.
 *
 * When a DMA channel is complete, its interrupt handler refills that half. The
 * other half plays during this time, 256 frames / 48 kHz = 5.3 ms. If the
 * handler is late, the old samples play again.
 *
 * The ring also runs without music. It then contains silence. The DAC uses the
 * I2S clock, and it makes a click if that clock stops. After IDLE_TIMEOUT
 * without music, a thread puts the DAC into sleep mode and stops the ring.
 */
#define RING_BITS       12
#define RING_HALF_SIZE  (1 << (RING_BITS - 1))  /* 256 stereo samples */

/*
 * At the end of its half, each DMA channel returns to the start of the half.
 * The DMA does this by wrapping the low bits of the address, so the ring must
 * be aligned to its size.
 */
static uint32_t ring[2][RING_HALF_SIZE / sizeof(uint32_t)]
    __attribute__((aligned(1 << RING_BITS))) IBSS_ATTR;

/*
 * The PIO program. It sends the samples to the DAC in I2S format.
 *
 * I2S has three lines:
 * - BCLK: the bit clock. The data changes when BCLK goes low. The DAC reads
 *   the data when BCLK goes high.
 * - LRCLK: selects the channel. Low is left, high is right. LRCLK changes one
 *   bit before the first bit of a sample.
 * - DATA: the samples, highest bit first.
 *
 * The DAC works without its PLL only if BCLK is 256 times the sample rate.
 * 256 / 2 channels = 128 bits per channel. The program sends the 32 bits of
 * the sample and then 96 zeros.
 *
 * X counts the bits, first the bits of the sample and then the zeros. Y always
 * contains I2S_PROGRAM_Y, the start value for the zeros.
 *
 * How to read the listing:
 * - Each line is one instruction. An instruction takes 1 PIO cycle. One bit
 *   takes 2 instructions.
 * - "side 0bLB" sets LRCLK to L and BCLK to B. This happens at the same time
 *   as the instruction itself. The RP2350 data sheet calls it "side-set"
 *   (section 11.5.1).
 */
static const uint16_t i2s_program[] =
{
            /* left channel */
    0x6001, /* 0:  out  pins, 1         side 0b00      */
    0x0840, /* 1:  jmp  x--, 0          side 0b01      */
    0xa003, /* 2:  mov  pins, null      side 0b00      */
    0xa822, /* 3:  mov  x, y            side 0b01      */
    0xa042, /* 4:  nop                  side 0b00      */
    0x0844, /* 5:  jmp  x--, 4          side 0b01      */
    0xb042, /* 6:  nop                  side 0b10      */
    0xf83f, /* 7:  set  x, 31           side 0b11      */
            /* right channel */
    0x7001, /* 8:  out  pins, 1         side 0b10      */
    0x1848, /* 9:  jmp  x--, 8          side 0b11      */
    0xb003, /* 10: mov  pins, null      side 0b10      */
    0xb822, /* 11: mov  x, y            side 0b11      */
    0xb042, /* 12: nop                  side 0b10      */
    0x184c, /* 13: jmp  x--, 12         side 0b11      */
    0xa042, /* 14: nop                  side 0b00      */
    0xe83f, /* 15: set  x, 31           side 0b01      */
};
#define I2S_PROGRAM_ENTRY   15
#define I2S_PROGRAM_Y       (128 - 32 - 1 - 1 - 1)

/* Encoded PIO instructions, for the setup in sink_init() */
#define PIO_OP_JMP(addr)        (addr)
#define PIO_OP_SET_PINS(x)      (0xe000 | (x))
#define PIO_OP_SET_PINDIRS(x)   (0xe080 | (x))
#define PIO_OP_PULL             0x80a0
#define PIO_OP_MOV_Y_OSR        0xa047

static atomic_int play_lock;        /* nested sink_lock() calls */
static bool ring_running;
static bool refilling;              /* true while ring_refill() runs */
static volatile bool play_active;   /* true while there is music to play */
static const void *src_addr;        /* the rest of the current mixer buffer */
static size_t src_size;
static int current_freq = -1;       /* index of the sample rate, HW_FREQ_* */

/*
 * Time without music until the DAC goes to sleep. The value is a compromise:
 * - A short time gives more pops. Each wake-up of the DAC makes a soft pop.
 * - A long time gives a higher risk of a loud pop. That pop comes if the user
 *   switches the player off while the DAC is active.
 */
#define IDLE_TIMEOUT    (10*HZ)
static long idle_since;
static long idle_stack[0x400 / sizeof(long)];

/* Number of ring halves to fill with silence before the music starts. The
 * outputs of the DAC rise during this time. */
static int lead_in;

volatile int pcm_underrun_count;

/*
 * Start and stop the ring. This also starts and stops the I2S clock.
 *
 * The caller must hold sink_lock(), or the interrupt must be disabled.
 */
static void ring_stop(void)
{
    dma_abort((1u << DMA_CH_AUDIO_A) | (1u << DMA_CH_AUDIO_B));
    PIO_CTRL(PIO1_BASE) = 0;
    ring_running = false;
}

static void ring_start(void)
{
    static const uint8_t channels[2] = { DMA_CH_AUDIO_A, DMA_CH_AUDIO_B };

    /* Each change of a FJOIN bit clears both FIFOs. (FJOIN joins the two FIFOs
     * to one long FIFO.) */
    PIO_SM_SHIFTCTRL(PIO1_BASE) = PIO_SHIFTCTRL_FJOIN_RX;
    PIO_SM_SHIFTCTRL(PIO1_BASE) = PIO_SHIFTCTRL_FJOIN_TX | PIO_SHIFTCTRL_AUTOPULL;
    PIO_CTRL(PIO1_BASE) = PIO_CTRL_SM0_RESTART | PIO_CTRL_SM0_CLKDIV_RST;
    PIO_SM_INSTR(PIO1_BASE) = PIO_OP_JMP(I2S_PROGRAM_ENTRY);

    for (int i = 0; i < 2; ++i)
    {
        int ch = channels[i];
        DMA_READ_ADDR(ch) = (uintptr_t)ring[i];
        DMA_WRITE_ADDR(ch) = (uintptr_t)&PIO_TXF(PIO1_BASE, 0);
        DMA_TRANS_COUNT(ch) = RING_HALF_SIZE / sizeof(uint32_t);
        DMA_AL1_CTRL(ch) = DMA_CTRL_TREQ(DREQ_PIO1_TX0) |
                           DMA_CTRL_CHAIN(channels[!i]) |
                           DMA_CTRL_RING(RING_BITS - 1) |
                           DMA_CTRL_INCR_READ | DMA_CTRL_SIZE_32 |
                           DMA_CTRL_HIGH_PRIO | DMA_CTRL_EN;
    }

    /* Start the DMA before the PIO program, so the TX FIFO is full when the
     * program starts. The FIFO needs less than 2 us to fill. Then clear the
     * TXSTALL flag, because pcm_underrun_count uses it to count underruns. */
    DMA_MULTI_TRIGGER = 1u << DMA_CH_AUDIO_A;
    udelay(2);
    PIO_FDEBUG(PIO1_BASE) = PIO_FDEBUG_TXSTALL0;
    PIO_CTRL(PIO1_BASE) = PIO_CTRL_SM0_EN;
    ring_running = true;
}

/*
 * Fills one half of the ring. The interrupt handler calls this.
 *
 * 1. While the outputs of the DAC rise, fill the half with silence.
 * 2. Copy samples from the current mixer buffer. At its end, get the next
 *    buffer from Rockbox.
 * 3. If there is no next buffer, fill the rest with silence.
 *
 * half: start of the half
 */
static void ring_refill(uint32_t *half)
{
    char *dst = (char *)half;
    size_t space = RING_HALF_SIZE;

    if (lead_in > 0)
    {
        --lead_in;
        memset(half, 0, RING_HALF_SIZE);
        return;
    }

    refilling = true;
    while (space > 0)
    {
        if (src_size == 0)
        {
            if (!play_active ||
                !pcm_play_dma_complete_callback(PCM_DMAST_OK, &src_addr, &src_size))
            {
                src_size = 0;
                memset(dst, 0, space);
                break;
            }

            /* Tell Rockbox that this buffer has started. Rockbox then prepares
             * the next buffer. */
            pcm_play_dma_status_callback(PCM_DMAST_STARTED);
        }

        size_t chunk = MIN(space, src_size);
        memcpy(dst, src_addr, chunk);
        dst += chunk;
        space -= chunk;
        src_addr += chunk;
        src_size -= chunk;
    }
    refilling = false;
}

/* Interrupt handler: one half of the ring is complete */
void dma0_irq_handler(void)
{
    uint32_t done = DMA_INTS(DMA_IRQ_AUDIO);
    DMA_INTS(DMA_IRQ_AUDIO) = done;

    if (PIO_FDEBUG(PIO1_BASE) & PIO_FDEBUG_TXSTALL0)
    {
        PIO_FDEBUG(PIO1_BASE) = PIO_FDEBUG_TXSTALL0;
        pcm_underrun_count++;
    }

    if (done & (1u << DMA_CH_AUDIO_A))
        ring_refill(ring[0]);
    if (done & (1u << DMA_CH_AUDIO_B))
        ring_refill(ring[1]);
}

/*
 * Lock and unlock the output. While it is locked, the interrupt handler cannot
 * run.
 *
 * The calls can be nested. Each sink_lock() needs one sink_unlock().
 */
static void sink_lock(void)
{
    if (atomic_fetch_add_explicit(&play_lock, 1, memory_order_relaxed) == 0)
        nvic_disable_irq_sync(NVIC_IRQN_DMA_0);
}

static void sink_unlock(void)
{
    if (atomic_fetch_sub_explicit(&play_lock, 1, memory_order_relaxed) == 1)
        nvic_enable_irq(NVIC_IRQN_DMA_0);
}

/* Loads the PIO program. Sets up the pins, the DMA and the interrupt. Does not
 * start the output. */
static void sink_init(void)
{
    rp2350_reset_block(RESET_PIO1);

    for (unsigned int i = 0; i < ARRAYLEN(i2s_program); ++i)
        PIO_INSTR_MEM(PIO1_BASE, i) = i2s_program[i];

    PIO_SM_EXECCTRL(PIO1_BASE) =
        PIO_EXECCTRL_WRAP(0, ARRAYLEN(i2s_program) - 1);

    /* First make all three pins outputs with a low level. Then give them to
     * the program: BCLK and LRCLK for side-set, DATA for the data. */
    PIO_SM_PINCTRL(PIO1_BASE) = PIO_PINCTRL_SET(GPIO_I2S_BCLK, 3u);
    PIO_SM_INSTR(PIO1_BASE) = PIO_OP_SET_PINS(0);
    PIO_SM_INSTR(PIO1_BASE) = PIO_OP_SET_PINDIRS(7);
    /* Load Y through the TX FIFO, because the value is too large for a SET
     * instruction */
    PIO_TXF(PIO1_BASE, 0) = I2S_PROGRAM_Y;
    PIO_SM_INSTR(PIO1_BASE) = PIO_OP_PULL;
    PIO_SM_INSTR(PIO1_BASE) = PIO_OP_MOV_Y_OSR;
    PIO_SM_PINCTRL(PIO1_BASE) = PIO_PINCTRL_SIDESET(GPIO_I2S_BCLK, 2u) |
                                PIO_PINCTRL_OUT(GPIO_I2S_DATA, 1u);

    gpio_set_function(GPIO_I2S_BCLK, GPIO_FUNC_PIO1, PAD_IE | PAD_DRIVE_4MA);
    gpio_set_function(GPIO_I2S_LRCLK, GPIO_FUNC_PIO1, PAD_IE | PAD_DRIVE_4MA);
    gpio_set_function(GPIO_I2S_DATA, GPIO_FUNC_PIO1, PAD_IE | PAD_DRIVE_4MA);

    DMA_INTE(DMA_IRQ_AUDIO) = (1u << DMA_CH_AUDIO_A) | (1u << DMA_CH_AUDIO_B);
    nvic_enable_irq(NVIC_IRQN_DMA_0);

    audiohw_init();
}

/* Thread: puts the DAC to sleep and stops the ring after IDLE_TIMEOUT without
 * music */
static void idle_thread(void)
{
    while (1)
    {
        sleep(HZ);

        if (!ring_running || play_active ||
            TIME_BEFORE(current_tick, idle_since + IDLE_TIMEOUT))
            continue;

        if (tad5212_sleep())
        {
            sink_lock();
            ring_stop();
            sink_unlock();
        }
    }
}

/*
 * Changes the sample rate.
 *
 * 1. Mute the DAC, see MUTE_US in audiohw-rb2350.c.
 * 2. Stop the ring. The samples in the ring are lost.
 * 3. Change the system clock, because the I2S clock is derived from it.
 * 4. Start the ring and unmute the DAC.
 *
 * freq: index of the sample rate, HW_FREQ_*
 */
static void sink_set_freq(uint16_t freq)
{
    static const struct
    {
        enum rp2350_sys_clock clock;
        uint8_t divider;
    } settings[HW_NUM_FREQ] = {
        [HW_FREQ_48] = { SYS_CLOCK_48K,  6 },
        [HW_FREQ_44] = { SYS_CLOCK_44K1, 6 },
    };

    if (freq == current_freq)
        return;

    const bool running = ring_running;
    audiohw_mute(true);

    sink_lock();
    if (running)
        ring_stop();
    memset(ring, 0, sizeof(ring));
    rp2350_set_sys_clock(settings[freq].clock);
    PIO_SM_CLKDIV(PIO1_BASE) = settings[freq].divider << 16;
    current_freq = freq;
    if (running)
        ring_start();
    sink_unlock();

    audiohw_mute(false);
}

/* Starts the ring if it is stopped, and wakes the DAC if it sleeps. After a
 * wake-up, silence plays for TAD5212_RISE_MS. */
static void output_start(void)
{
    if (!ring_running)
    {
        memset(ring, 0, sizeof(ring));
        ring_start();
    }
    if (tad5212_wake())
        lead_in = TAD5212_RISE_MS * hw_freq_sampr[current_freq] /
                  (1000 * RING_HALF_SIZE / 8);
}

static void sink_postinit(void)
{
    audiohw_postinit();

    /* Start the output now, not at the first playback. So the soft pop comes
     * during the start of the player, and the first song starts without a
     * delay. */
    sink_set_freq(HW_FREQ_DEFAULT);
    output_start();
    idle_since = current_tick;

    create_thread(idle_thread, idle_stack, sizeof(idle_stack), 0,
                  "dac idle" IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU));
}

static void sink_play(const void *addr, size_t size)
{
    output_start();

    src_addr = addr;
    src_size = size;
    play_active = true;
    pcm_play_dma_status_callback(PCM_DMAST_STARTED);
}

static void sink_stop(void)
{
    play_active = false;
    src_size = 0;
    idle_since = current_tick;

    /* There are two reasons for this call:
     * - ring_refill() calls it at the end of the music. The last samples in
     *   the ring must still play.
     * - The user stops the music. The output must be silent at once. */
    if (!refilling)
        memset(ring, 0, sizeof(ring));
}

struct pcm_sink builtin_pcm_sink = {
    .caps = {
        .samprs       = hw_freq_sampr,
        .num_samprs   = HW_NUM_FREQ,
        .default_freq = HW_FREQ_DEFAULT,
        .volume_type  = PCM_NATIVE_VOLUME_TYPE,
    },
    .ops = {
        .init     = sink_init,
        .postinit = sink_postinit,
        .set_freq = sink_set_freq,
        .lock     = sink_lock,
        .unlock   = sink_unlock,
        .play     = sink_play,
        .stop     = sink_stop,
    },
};
