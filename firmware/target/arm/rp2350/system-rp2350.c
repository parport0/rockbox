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
#include "panic.h"
#include "nvic-arm.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "dma-rp2350.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"
#include "regs/cortex-m/cm_scb.h"
#include "regs/cortex-m/cm_systick.h"

#define REF_CLOCK_MHZ       12

/* System clock = 12 MHz * FBDIV / 5 / 2 */
#define PLL_SYS_FBDIV_48K   128
#define PLL_SYS_FBDIV_44K1  127

/*
 * Timing for the PSRAM chip, an APS6404L. The values work for both system
 * clocks.
 * - Clock: system clock / 2. The QMI samples the data 2 cycles late.
 * - PSRAM_MAX_SELECT: the longest access, in units of 64 cycles. The chip must
 *   be deselected at least every 8 us, because it cannot refresh its memory
 *   while it is selected.
 * - MIN_DESELECT: the pause between two accesses, at least 18 ns.
 */
#define PSRAM_MAX_SELECT    19
#define PSRAM_TIMING(max_select) \
    (QMI_TIMING_COOLDOWN(1u) | QMI_TIMING_PAGEBREAK_1024 | \
     QMI_TIMING_MAX_SELECT(max_select) | QMI_TIMING_MIN_DESELECT(2) | \
     QMI_TIMING_RXDELAY(2) | QMI_TIMING_CLKDIV(2))

#define PSRAM_CMD_READ_QUAD     0xeb
#define PSRAM_CMD_WRITE_QUAD    0x38
#define PSRAM_CMD_ENTER_QUAD    0x35
#define PSRAM_CMD_EXIT_QUAD     0xf5
#define PSRAM_CMD_RESET_ENABLE  0x66
#define PSRAM_CMD_RESET         0x99
#define QMI_TX_NOPUSH_QUAD      ((1u << 20) | (1u << 19) | (2u << 16))
#define QMI_TX_NOPUSH           (1u << 20)

static enum rp2350_sys_clock sys_clock;

/* The firmware never uses these clocks */
#define UNUSED_CLOCKS_0     (CLK_EN0_SHA256 | CLK_EN0_PIO2 | CLK_EN0_I2C1 | \
                             CLK_EN0_HSTX | CLK_EN0_GLITCH | CLK_EN0_PWM)
#define UNUSED_CLOCKS_1     (CLK_EN1_UART | CLK_EN1_TRNG | CLK_EN1_TBMAN)

/*
 * Clocks that rp2350_sleep() can stop. Only the processor needs them, or the
 * DMA channels that rp2350_sleep() checks.
 *
 * Without these clocks, the pins keep their function and their level. Pin
 * interrupts do not work, but the firmware does not use them.
 */
#define SLEEP_CLOCKS_0      (CLK_EN0_IO | CLK_EN0_PADS | CLK_EN0_I2C0 | \
                             CLK_EN0_ADC | CLK_EN0_PIO0)
#define SLEEP_CLOCKS_1      (CLK_EN1_XIP | CLK_EN1_SPI)

/* Chip select pins of the flash and the PSRAM, as bits of SIO_GPIO_IN(1) */
#define XIP_SELECTS         ((1u << 27) | (1u << (GPIO_PSRAM_CS - 32)))

uint32_t rp2350_sleep_time;

void rp2350_reset_block(uint32_t mask)
{
    RP_SET(RESETS_RESET) = mask;
    RP_CLR(RESETS_RESET) = mask;
    while (~RESETS_DONE & mask);
}

/*
 * Starts a PLL. The PLL must not be in use as a clock source.
 *
 * Frequency = 12 MHz * fbdiv / div1 / div2
 *
 * pll:        PLL_SYS_BASE or PLL_USB_BASE
 * reset:      its bit in the reset register
 * fbdiv:      multiplier
 * div1, div2: dividers
 */
static void SRAM_CODE_ATTR pll_start(uintptr_t pll, uint32_t reset,
                                     int fbdiv, int div1, int div2)
{
    RP_SET(RESETS_RESET) = reset;
    RP_CLR(RESETS_RESET) = reset;
    while (~RESETS_DONE & reset);

    PLL_CS(pll) = 1;
    PLL_FBDIV(pll) = fbdiv;
    RP_CLR(PLL_PWR(pll)) = PLL_PWR_PD | PLL_PWR_VCOPD;
    while (!(PLL_CS(pll) & PLL_CS_LOCK));

    PLL_PRIM(pll) = PLL_PRIM_DIV(div1, div2);
    RP_CLR(PLL_PWR(pll)) = PLL_PWR_POSTDIVPD;
}

/*
 * Switches the system clock to the reference clock. The system PLL can then be
 * changed. Flash and PSRAM still work, but they are slower.
 *
 * The reference clock is the 12 MHz crystal. Before clocks_init(), it is the
 * ring oscillator inside the chip.
 */
static void SRAM_CODE_ATTR sys_clock_to_ref(void)
{
    RP_CLR(CLK_SYS_CTRL) = CLK_SYS_SRC_AUX;
    while (!(CLK_SYS_SELECTED & (1u << CLK_SYS_SRC_REF)));
}

/* Switches the system clock back to the system PLL */
static void SRAM_CODE_ATTR sys_clock_to_pll(void)
{
    CLK_SYS_CTRL = CLK_CTRL_AUXSRC(0) | CLK_SYS_SRC_REF;
    RP_SET(CLK_SYS_CTRL) = CLK_SYS_SRC_AUX;
    while (!(CLK_SYS_SELECTED & (1u << CLK_SYS_SRC_AUX)));
}

void SRAM_CODE_ATTR rp2350_set_sys_clock(enum rp2350_sys_clock clock)
{
    if (clock == sys_clock)
        return;

    int irq = disable_irq_save();

    /* The limit for a PSRAM access counts system clock cycles. The system
     * clock is now 12 MHz, so each cycle is about 12 times longer. Use a lower
     * limit until the PLL runs again. */
    QMI_M1_TIMING = PSRAM_TIMING(1);

    sys_clock_to_ref();
    pll_start(PLL_SYS_BASE, RESET_PLL_SYS,
              clock == SYS_CLOCK_44K1 ? PLL_SYS_FBDIV_44K1 : PLL_SYS_FBDIV_48K,
              5, 2);
    sys_clock_to_pll();

    QMI_M1_TIMING = PSRAM_TIMING(PSRAM_MAX_SELECT);
    sys_clock = clock;

    restore_irq(irq);
}

static inline bool dma_active(int ch)
{
    return DMA_CTRL_TRIG(ch) & DMA_CTRL_BUSY;
}

/*
 * Waits for an interrupt. The kernel calls this function when no thread has
 * work to do. During playback this happens many times per second.
 *
 * During the wait, stops the clocks in SLEEP_CLOCKS_0 and SLEEP_CLOCKS_1. If a
 * DMA channel still needs one of these clocks, all clocks continue to run.
 *
 * Rejected alternative: the SLEEP state of the chip (RP2350 data sheet,
 * section 6.5.2). It stops clocks by itself, but only when no DMA transfer is
 * active. During playback through the DAC, the I2S output always has an active
 * transfer. The chip would then never enter the SLEEP state.
 */
void SRAM_CODE_ATTR rp2350_sleep(void)
{
    uint32_t start = usec_timer();

    if (dma_active(DMA_CH_LCD) || dma_active(DMA_CH_SD_TX) ||
        dma_active(DMA_CH_SD_RX) || dma_active(DMA_CH_RADIO_TX) ||
        dma_active(DMA_CH_RADIO_RX))
    {
        asm volatile ("wfi");
    }
    else
    {
        /* Wait until the flash and the PSRAM are deselected. The QMI deselects
         * a chip some time after the last access. Without a clock, the PSRAM
         * would stay selected, and it would lose its contents. */
        while (~SIO_GPIO_IN(1) & XIP_SELECTS);

        RP_CLR(CLK_WAKE_EN0) = SLEEP_CLOCKS_0;
        RP_CLR(CLK_WAKE_EN1) = SLEEP_CLOCKS_1;
        arm_dsb();
        asm volatile ("wfi");
        RP_SET(CLK_WAKE_EN1) = SLEEP_CLOCKS_1;
        RP_SET(CLK_WAKE_EN0) = SLEEP_CLOCKS_0;
        /* The read makes sure that the write is complete */
        (void)CLK_WAKE_EN0;
        arm_dsb();
    }

    rp2350_sleep_time += usec_timer() - start;
}

/*
 * Starts all clocks:
 *
 * 1. The crystal oscillator, 12 MHz.
 * 2. The PLL for the system clock, and the PLL for USB and the ADC (48 MHz).
 * 3. The clocks for the system, the peripherals and the ADC.
 * 4. The 1 us ticks for the timers, the kernel tick and the watchdog.
 */
static void clocks_init(void)
{
    CLK_SYS_RESUS_CTRL = 0;

    XOSC_CTRL = XOSC_CTRL_1_15MHZ;
    XOSC_STARTUP = 47;                  /* 47 * 256 cycles / 12 MHz = 1 ms */
    RP_SET(XOSC_CTRL) = XOSC_CTRL_ENABLE;
    while (!(XOSC_STATUS & XOSC_STATUS_STABLE));

    sys_clock_to_ref();
    CLK_REF_CTRL = CLK_REF_SRC_XOSC;
    while (!(CLK_REF_SELECTED & (1u << CLK_REF_SRC_XOSC)));
    CLK_REF_DIV = CLK_DIV_INT(1u);

    pll_start(PLL_SYS_BASE, RESET_PLL_SYS, PLL_SYS_FBDIV_48K, 5, 2);
    pll_start(PLL_USB_BASE, RESET_PLL_USB, 100, 5, 5);  /* 48 MHz */
    CLK_SYS_DIV = CLK_DIV_INT(1u);
    sys_clock_to_pll();

    CLK_PERI_CTRL = CLK_CTRL_AUXSRC(CLK_PERI_AUX_SYS);
    CLK_PERI_DIV = CLK_DIV_INT(1u);
    RP_SET(CLK_PERI_CTRL) = CLK_CTRL_ENABLE;

    CLK_ADC_CTRL = CLK_CTRL_AUXSRC(CLK_ADC_AUX_PLL_USB);
    CLK_ADC_DIV = CLK_DIV_INT(1u);
    RP_SET(CLK_ADC_CTRL) = CLK_CTRL_ENABLE;

    /* 1 us ticks (RP2350 data sheet, section 8.5) */
    static const uint8_t ticks[] =
        { TICK_PROC0, TICK_TIMER0, TICK_TIMER1, TICK_WATCHDOG };
    for (unsigned int i = 0; i < ARRAYLEN(ticks); ++i)
    {
        TICKS_CTRL(ticks[i]) = 0;
        TICKS_CYCLES(ticks[i]) = REF_CLOCK_MHZ;
        TICKS_CTRL(ticks[i]) = TICKS_CTRL_ENABLE;
    }
}

/*
 * Sends a command of one byte to the PSRAM chip. The QMI must be in direct
 * mode.
 *
 * tx: the command and the QMI_TX_* flags. The flags select one or four data
 *     lines.
 */
static __attribute__((always_inline)) inline
void psram_command(uint32_t tx)
{
    QMI_DIRECT_TX = tx;
    while (QMI_DIRECT_CSR & QMI_CSR_BUSY);

    /* The chip needs a pause after each command, and 50 us after a reset */
    udelay(tx == (QMI_TX_NOPUSH | PSRAM_CMD_RESET) ? 100 : 1);
}

/*
 * Starts the PSRAM chip and maps it into memory:
 *
 * 1. Switch the QMI to direct mode. In this mode, software can send single
 *    commands (RP2350 data sheet, section 12.14.5).
 * 2. Reset the PSRAM chip. Then switch it to quad mode, which uses four data
 *    lines.
 * 3. Leave direct mode. Set the timing, and the commands for reads and writes.
 *
 * This function runs from SRAM. The flash uses the same QMI, and it cannot be
 * read in direct mode.
 */
static void SRAM_CODE_ATTR psram_init(void)
{
    /* Direct mode, clock about 5 MHz */
    QMI_DIRECT_CSR = QMI_CSR_CLKDIV(30u) | QMI_CSR_EN | QMI_CSR_AUTO_CS1N;
    while (QMI_DIRECT_CSR & QMI_CSR_BUSY);

    /* After a reset of only the RP2350, the PSRAM chip is still in quad mode.
     * This command ends quad mode. If the chip is not in quad mode, it
     * receives only 2 clocks and ignores them. */
    psram_command(QMI_TX_NOPUSH_QUAD | PSRAM_CMD_EXIT_QUAD);
    psram_command(QMI_TX_NOPUSH | PSRAM_CMD_RESET_ENABLE);
    psram_command(QMI_TX_NOPUSH | PSRAM_CMD_RESET);
    psram_command(QMI_TX_NOPUSH | PSRAM_CMD_ENTER_QUAD);

    QMI_DIRECT_CSR = 0;

    QMI_M1_TIMING = PSRAM_TIMING(PSRAM_MAX_SELECT);
    QMI_M1_RFMT = QMI_FMT_ALL_QUAD | QMI_FMT_DUMMY_24;
    QMI_M1_RCMD = PSRAM_CMD_READ_QUAD;
    QMI_M1_WFMT = QMI_FMT_ALL_QUAD;
    QMI_M1_WCMD = PSRAM_CMD_WRITE_QUAD;
    RP_SET(XIP_CTRL) = XIP_CTRL_WRITABLE_M1;
    arm_dsb();
}

/*
 * Tests the PSRAM. Overwrites parts of its contents.
 *
 * 1. Write one word for each address line. If an address line is broken, two
 *    of these words overwrite each other.
 * 2. Write 32 KiB. The cache has only 16 KiB, so the first words are no longer
 *    in the cache. The next step then reads them from the chip.
 * 3. Read and compare all words.
 *
 * Returns true if all words are correct.
 */
static bool psram_test(void)
{
    volatile uint32_t *const base = (uint32_t *)RP2350_PSRAM_BASE;
    const uint32_t words = MEMORYSIZE * 0x100000 / 4;

    base[0] = 0x5a5aa5a5;
    for (uint32_t i = 1; i < words; i <<= 1)
        base[i] = ~i;
    for (uint32_t i = 0; i < 8192; ++i)
        base[words / 2 + 64 + i] = i * 0x01010101u;

    if (base[0] != 0x5a5aa5a5)
        return false;
    for (uint32_t i = 1; i < words; i <<= 1)
        if (base[i] != ~i)
            return false;
    for (uint32_t i = 0; i < 8192; ++i)
        if (base[words / 2 + 64 + i] != i * 0x01010101u)
            return false;

    return true;
}

/*
 * Prepares the chip for the rest of the firmware. crt0 calls this with
 * interrupts masked.
 *
 * 1. Reset the peripherals.
 * 2. Set up the pins of the escape buttons and the battery.
 * 3. Start the clocks.
 * 4. Start and test the PSRAM. After three failed tests, enter the bootloader.
 *
 * This function must not use variables in .psrambss, because the PSRAM does
 * not work yet.
 */
void system_early_init(void)
{
    /* Reset the peripherals, because the bootrom used some of them. Do not
     * reset the flash interface and the parts that the current clocks need. */
    const uint32_t keep = RESET_IO_QSPI | RESET_PADS_QSPI | RESET_PLL_SYS |
                          RESET_PLL_USB | RESET_USBCTRL | RESET_SYSCFG;
    RP_SET(RESETS_RESET) = RESET_ALL & ~keep;

    const uint32_t bus_clocked = RESET_IO_BANK0 | RESET_PADS_BANK0 | RESET_DMA |
                                 RESET_TIMER0 | RESET_TIMER1;
    RP_CLR(RESETS_RESET) = bus_clocked;
    while (~RESETS_DONE & bus_clocked);

    gpio_init_input(GPIO_ESCAPE_1, PAD_PUE);
    gpio_init_input(GPIO_ESCAPE_2, PAD_PUE);

    /* Set up the battery pin early. After a reset the pin has a pull-down
     * resistor, which lowers the voltage of the battery divider. The divider
     * has a resistance of 500 kOhm, so the voltage recovers slowly.
     *
     * The digital input of the pin stays off. The battery voltage is between
     * "low" and "high", and a digital input uses more current at such a
     * voltage. */
    gpio_set_function(GPIO_BATTERY, GPIO_FUNC_NULL, PAD_OD);

    clocks_init();

    gpio_set_function(GPIO_PSRAM_CS, GPIO_FUNC_XIP,
                      PAD_IE | PAD_SCHMITT | PAD_DRIVE_4MA);

    for (int i = 0; i < 3; ++i)
    {
        psram_init();
        if (psram_test())
            return;
    }

    /* Rockbox needs the PSRAM. Without it, even the panic screen does not
     * work. */
    boot_guard_enter_bootloader("PSRAM test failed");
}

void system_init(void)
{
    /* Enable a separate handler for each type of fault. Otherwise all faults
     * are reported as HardFault. */
    reg_writef(CM_SCB_SHCSR, USGFAULTENA(1), BUSFAULTENA(1), MEMFAULTENA(1));

    RP_CLR(CLK_WAKE_EN0) = UNUSED_CLOCKS_0;
    RP_CLR(CLK_WAKE_EN1) = UNUSED_CLOCKS_1;

    /* The radio stays off until the user switches Bluetooth on */
    gpio_init_output(GPIO_RADIO_ON, 0, PAD_DRIVE_4MA);

    usb_console_init();
}

void tick_start(unsigned int interval_in_ms)
{
    /* SysTick counts the 1 us tick from clocks_init(). So a change of the
     * system clock does not change the kernel tick. */
    reg_writef(CM_SYSTICK_RVR, VALUE(interval_in_ms * 1000 - 1));
    reg_writef(CM_SYSTICK_CVR, VALUE(0));
    reg_writef(CM_SYSTICK_CSR, CLKSOURCE_V(EXT), ENABLE(1), TICKINT(1));
}

void systick_handler(void)
{
    boot_guard_tick();
    call_tick_tasks();
}

void rp2350_chip_reset(void)
{
    disable_irq();
    PSM_WDSEL = PSM_WDSEL_ALL & ~(PSM_WDSEL_ROSC | PSM_WDSEL_XOSC);
    RP_SET(WATCHDOG_CTRL) = WATCHDOG_CTRL_TRIGGER;
    while (1);
}

void system_reboot(void)
{
    /* Interrupts are enabled here if the reset is intended. panicf() calls
     * this function with interrupts masked. A reset after a panic must count
     * as a failed start. */
    if (irq_enabled())
        boot_guard_clean_reset();

    rp2350_chip_reset();
}

/*
 * Waits after a panic. Then the player restarts.
 *
 * The wait ends when the power button is pressed, or after 60 s. The limit is
 * 20 s if the start was not complete. Without a limit, the panic screen could
 * empty the battery.
 */
void system_exception_wait(void)
{
    const uint32_t timeout_us =
        boot_guard_confirmed() ? 60000000 : 20000000;
    uint32_t start = usec_timer();
    bool released = false;

    while (usec_timer() - start < timeout_us)
    {
        boot_guard_poll();
        usb_console_poll();

        /* Ignore the power button if it was already pressed at the time of the
         * panic. If both escape buttons are pressed, the user wants the
         * bootloader. */
        bool pressed = !gpio_get(GPIO_BUTTON_POWER);
        if (!pressed)
            released = true;
        else if (released && gpio_get(GPIO_ESCAPE_1))
            break;

        udelay(1000);
    }
}

/* The registers that the processor stores on the stack at the start of an
 * exception */
struct exception_frame
{
    uint32_t r0, r1, r2, r3, r12, lr, pc, xpsr;
};

/*
 * Shows a panic with the type of the fault and the place in the code.
 *
 * frame: the stored registers
 * cfsr:  CFSR (configurable fault status register), the cause of the fault
 * addr:  the address of the failed access, for a BusFault
 */
static void USED_ATTR fault_report(const struct exception_frame *frame)
{
    static const char *const names[] =
        { "HardFault", "MemManage", "BusFault", "UsageFault", "SecureFault" };
    unsigned int n = get_interrupt_number() - 3;

    boot_guard_fault(frame->pc, frame->lr);
    panicf("%s pc:%08lx lr:%08lx cfsr:%08lx addr:%08lx",
           n < ARRAYLEN(names) ? names[n] : "Fault",
           (unsigned long)frame->pc, (unsigned long)frame->lr,
           (unsigned long)reg_var(CM_SCB_CFSR),
           (unsigned long)reg_var(CM_SCB_BFAR));
}

/*
 * Handler for all faults:
 *
 * 1. Find the stored registers. They are on the stack that was in use.
 * 2. Reset the stack pointer, because a stack overflow can be the cause of the
 *    fault.
 * 3. Call fault_report().
 */
void __attribute__((naked)) hardfault_handler(void)
{
    asm volatile (
        "tst    lr, #4          \n" /* EQ: MSP was in use, NE: PSP */
        "ite    eq              \n"
        "mrseq  r0, msp         \n"
        "mrsne  r0, psp         \n"
        "ldr    r1, =irqstackend\n" /* use the full stack again */
        "msr    msp, r1         \n"
        "b      %c0             \n"
        ".ltorg                 \n"
        : : "i"(fault_report));
}

void memmanage_handler(void) __attribute__((alias("hardfault_handler")));
void busfault_handler(void) __attribute__((alias("hardfault_handler")));
void usagefault_handler(void) __attribute__((alias("hardfault_handler")));
void securefault_handler(void) __attribute__((alias("hardfault_handler")));

/*
 * Rockbox expects these cache functions. The chip has only one cache, for
 * flash and PSRAM. The CPU and the DMA both use it, so they always see the
 * same data.
 *
 * Only new code needs an action: its writes must be complete before it runs.
 */
void commit_dcache(void)
{
    arm_dsb();
}

void commit_discard_dcache(void)
{
    arm_dsb();
}

void commit_discard_dcache_range(const void *base, unsigned int size)
{
    (void)base;
    (void)size;
    arm_dsb();
}

void commit_dcache_range(const void *base, unsigned int size)
{
    (void)base;
    (void)size;
    arm_dsb();
}

void discard_dcache_range(const void *base, unsigned int size)
{
    (void)base;
    (void)size;
    arm_dsb();
}

void commit_discard_idcache(void)
{
    arm_dsb();
    arm_isb();
}
