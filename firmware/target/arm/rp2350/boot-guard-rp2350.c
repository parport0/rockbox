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
#include "kernel/thread-internal.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"

#define GUARD_TIMEOUT_US    12000000    /* watchdog timeout */
#define GUARD_PROGRESS_US   30000000    /* without progress at the start */
#define GUARD_HOLD_US       3000000     /* to hold the escape buttons */
#define GUARD_MAX_FAILED    3           /* consecutive failed starts */
#define SNAPSHOT_TICKS      (HZ / 4)    /* time between two snapshots */
#define SNAPSHOT_WORDS      512         /* number of stack words to search */

/*
 * State of the boot guard, in a scratch register of the watchdog (RP2350 data
 * sheet, section 12.9.5). The register keeps its value during a watchdog
 * reset, but not without power.
 *
 * STATE_TAG shows that the value is valid. The bootrom uses scratch registers
 * 4 to 7, so the guard must not use them.
 */
#define GUARD_STATE         WATCHDOG_SCRATCH(2)
#define STATE_TAG           (0xb7u << 24)
#define STATE_TAG_MASK      (0xffu << 24)
#define STATE_GIVE_UP       (1u << 16)  /* enter the bootloader */
#define STATE_WRITING       (1u << 17)  /* the flash write has started */
#define STATE_CLEAN         (1u << 18)  /* the reset is intended */
#define STATE_COUNT         0xffu       /* consecutive failed starts */

/* Address of the record in flash: the last sector. The installation of a
 * firmware does not change this sector. */
#define RECORD_OFFSET       0xfff000
#define RECORD_MAGIC        0xb0074ec1
#define FLASH_SECTOR        4096
#define FLASH_PAGE          256
#define FLASH_BLOCK         65536
#define FLASH_CMD_ERASE_BLOCK 0xd8

/*
 * The bootrom contains functions that the firmware can call (RP2350 data
 * sheet, section 5.4). Each function has a code of two letters. A lookup
 * function converts the code to an address. The address of the lookup function
 * is stored at ROM_TABLE_LOOKUP.
 */
#define ROM_TABLE_LOOKUP    0x16
#define ROM_CODE(a, b)      ((a) | ((b) << 8))
#define ROM_FUNC_ARM_SEC    4
#define ROM_REBOOT_BOOTSEL  0x002
#define ROM_REBOOT_NO_RETURN 0x100

struct rom_functions
{
    int (*reboot)(uint32_t flags, uint32_t delay_ms, uint32_t p0, uint32_t p1);
    void (*connect_internal_flash)(void);
    void (*flash_exit_xip)(void);
    void (*flash_range_erase)(uint32_t offset, size_t count,
                              uint32_t block_size, uint8_t block_cmd);
    void (*flash_range_program)(uint32_t offset, const uint8_t *data,
                                size_t count);
    void (*flash_flush_cache)(void);
};

/*
 * Records in SRAM. crt0 does not clear them, so they survive a reset. After
 * power-up the SRAM contains random data. The checksum shows if a record is
 * valid.
 *
 * current:  this start. The guard updates it all the time, so it is up to date
 *           if the player hangs.
 * previous: the start before this one, if that start failed
 */
static struct stored_record
{
    struct boot_guard_record record;
    uint32_t sum;
} current  __attribute__((section(".noinit"))),
  previous __attribute__((section(".noinit")));

/*
 * started:   the main thread has reached the menu, at the time started_tick
 * confirmed: this start is good
 */
static bool started, confirmed;
static long started_tick;
static uint32_t progress_time;  /* time of the last boot_guard_progress() */
static bool panicked;           /* "current" describes a panic */
static bool holding;            /* escape buttons, since hold_start */
static uint32_t hold_start;
static uint32_t fault_pc, fault_lr;

extern uint32_t _itextbegin[], _itextend[], _itextcopy[];
extern char _textbegin[], _textend[];

/* Calculates the checksum of a record */
static uint32_t record_sum(const struct boot_guard_record *record)
{
    const uint32_t *p = (const uint32_t *)record;
    uint32_t sum = RECORD_MAGIC;
    for (size_t i = 0; i < sizeof(*record) / sizeof(*p); ++i)
        sum = (sum << 1 | sum >> 31) ^ p[i];
    return sum;
}

/* Copies a string to a buffer of a fixed size. Cuts a long string. Fills the
 * rest of the buffer with zeros. */
static void set_string(char *dst, const char *src, size_t size)
{
    size_t i = 0;
    for (; i < size - 1 && src[i]; ++i)
        dst[i] = src[i];
    for (; i < size; ++i)
        dst[i] = '\0';
}

/*
 * Replacements for memcpy() and memset().
 *
 * memcpy() and memset() run from SRAM. boot_guard_early() runs before crt0 has
 * copied them there. "volatile" is necessary: without it, the compiler
 * replaces these loops with calls to memcpy() and memset().
 *
 * size: in bytes, a multiple of 4
 */
static void copy_words(volatile uint32_t *dst, const volatile uint32_t *src,
                       size_t size)
{
    for (size_t i = 0; i < size / 4; ++i)
        dst[i] = src[i];
}

static void fill_words(volatile uint32_t *dst, uint32_t value, size_t size)
{
    for (size_t i = 0; i < size / 4; ++i)
        dst[i] = value;
}

/* Checks if a word from the stack can be a return address */
static bool is_code(uint32_t addr)
{
    return (addr & 1) &&
        ((addr >= (uintptr_t)_textbegin && addr < (uintptr_t)_textend) ||
         (addr >= (uintptr_t)_itextbegin && addr < (uintptr_t)_itextend));
}

/*
 * Stores in "current" what the processor does: the thread, the program counter
 * and the return addresses on the stack. In an interrupt handler, this
 * describes the interrupted thread. Otherwise it describes the caller.
 *
 * The return addresses are only a guess. The function takes all words on the
 * stack that point into the code.
 *
 * Call it with interrupts masked or in an interrupt handler.
 *
 * reason: text for the record, in case this is the last snapshot before a
 *         reset
 */
static void take_snapshot(const char *reason)
{
    struct boot_guard_record *r = &current.record;
    const struct thread_entry *thread = __running_self_entry();
    const uint32_t *sp;

    asm volatile ("mrs %0, psp" : "=r"(sp));

    r->magic = RECORD_MAGIC;
    r->failed_starts = GUARD_STATE & STATE_COUNT;
    set_string(r->reason, reason, sizeof(r->reason));

    r->snap.uptime_ms = usec_timer() / 1000;
    r->snap.pc = r->snap.lr = 0;
    set_string(r->snap.thread, thread && thread->name ? thread->name : "?",
               sizeof(r->snap.thread));

    int n = 0;
    if (thread)
    {
        const uint32_t *base = (const uint32_t *)thread->stack;
        const uint32_t *end = base + thread->stack_size / sizeof(*base);
        const uint32_t *limit = MIN(sp + SNAPSHOT_WORDS, end);

        /* After a stack overflow the stack pointer can be invalid. A read from
         * an invalid address would cause another fault. */
        if (sp >= base && sp + 8 <= end)
        {
            /* In an interrupt handler, the stack of the thread starts with 8
             * stored registers. Skip them. */
            if (get_interrupt_number())
            {
                r->snap.lr = sp[5];
                r->snap.pc = sp[6];
                sp += 8;
            }
            for (; sp < limit && n < BOOT_GUARD_RETURNS; ++sp)
                if (is_code(*sp))
                    r->snap.returns[n++] = *sp;
        }
    }
    while (n < BOOT_GUARD_RETURNS)
        r->snap.returns[n++] = 0;

    if (fault_pc)
    {
        r->snap.pc = fault_pc;
        r->snap.lr = fault_lr;
    }

    current.sum = record_sum(r);
}

/* Finds the bootrom functions for flash writes and for the restart */
static void get_rom_functions(struct rom_functions *rom)
{
    /* Load the address with assembly code. The compiler treats such a low
     * address as a NULL pointer and prints a warning. */
    uintptr_t addr = ROM_TABLE_LOOKUP;
    asm volatile ("ldrh %0, [%0]" : "+r"(addr));

    void *(*lookup)(uint32_t code, uint32_t mask) =
        (void *(*)(uint32_t, uint32_t))addr;
#define LOOKUP(a, b) lookup(ROM_CODE(a, b), ROM_FUNC_ARM_SEC)
    rom->reboot                 = LOOKUP('R', 'B');
    rom->connect_internal_flash = LOOKUP('I', 'F');
    rom->flash_exit_xip         = LOOKUP('E', 'X');
    rom->flash_range_erase      = LOOKUP('R', 'E');
    rom->flash_range_program    = LOOKUP('R', 'P');
    rom->flash_flush_cache      = LOOKUP('F', 'C');
#undef LOOKUP
}

/*
 * Writes one page to the record sector in flash. Then restarts into the
 * bootloader. Does not return.
 *
 * The flash cannot be read during the write, so this function runs from SRAM.
 * It does not switch the flash back to normal reads, because no code in flash
 * runs after it.
 */
static void SRAM_CODE_ATTR NORETURN_ATTR
write_record_and_reboot(const struct rom_functions *rom, const uint8_t *page)
{
    rom->connect_internal_flash();
    rom->flash_exit_xip();
    rom->flash_range_erase(RECORD_OFFSET, FLASH_SECTOR, FLASH_BLOCK,
                           FLASH_CMD_ERASE_BLOCK);
    rom->flash_range_program(RECORD_OFFSET, page, FLASH_PAGE);
    rom->flash_flush_cache();
    rom->reboot(ROM_REBOOT_BOOTSEL | ROM_REBOOT_NO_RETURN, 10, 0, 0);
    while (1);
}

/*
 * Starts the watchdog. The watchdog resets the chip if boot_guard_poll() does
 * not reload it within GUARD_TIMEOUT_US. Only the oscillators continue to run.
 * The watchdog stops while a debugger halts the processor.
 */
static void watchdog_start(void)
{
    RP_CLR(WATCHDOG_CTRL) = WATCHDOG_CTRL_ENABLE;
    PSM_WDSEL = PSM_WDSEL_ALL & ~(PSM_WDSEL_ROSC | PSM_WDSEL_XOSC);
    RP_SET(WATCHDOG_CTRL) = WATCHDOG_CTRL_PAUSE;
    TICKS_CYCLES(TICK_WATCHDOG) = 12;
    TICKS_CTRL(TICK_WATCHDOG) = TICKS_CTRL_ENABLE;
    WATCHDOG_LOAD = GUARD_TIMEOUT_US;
    RP_SET(WATCHDOG_CTRL) = WATCHDOG_CTRL_ENABLE;
}

/*
 * Enters the bootloader.
 *
 * Only boot_guard_early() can call this. At that time, nothing else uses the
 * flash or the PSRAM, which is necessary for the write.
 *
 * write_record: true to write the record of the last failure to flash first
 */
static void NORETURN_ATTR give_up(bool write_record)
{
    struct rom_functions rom;
    get_rom_functions(&rom);

    if (write_record)
    {
        union
        {
            struct boot_guard_record record;
            uint8_t bytes[FLASH_PAGE];
            uint32_t words[FLASH_PAGE / 4];
        } page;

        fill_words(page.words, 0xffffffff, FLASH_PAGE);
        copy_words(page.words, (uint32_t *)&previous.record,
                   sizeof(page.record));

        /* If the write hangs or crashes, the watchdog resets the chip.
         * STATE_WRITING then tells the next start to skip the write. */
        GUARD_STATE = STATE_TAG | STATE_GIVE_UP | STATE_WRITING;
        watchdog_start();

        /* write_record_and_reboot() runs from SRAM, and crt0 has not copied
         * the SRAM code yet. Copy it here. */
        copy_words(_itextbegin, _itextcopy,
                   (uintptr_t)_itextend - (uintptr_t)_itextbegin);
        arm_dsb();
        arm_isb();

        write_record_and_reboot(&rom, page.bytes);
    }

    GUARD_STATE = STATE_TAG;
    rom.reboot(ROM_REBOOT_BOOTSEL | ROM_REBOOT_NO_RETURN, 10, 0, 0);
    while (1);
}

static bool escape_buttons_down(void)
{
    return !gpio_get(GPIO_ESCAPE_1) && !gpio_get(GPIO_ESCAPE_2);
}

/* Short delay without a timer. The timers do not run yet. */
static void spin(int n)
{
    while (n-- > 0)
        asm volatile ("nop");
}

void boot_guard_early(void)
{
    uint32_t state = GUARD_STATE;

    /* All intended resets and all resets after a failure use the watchdog.
     * After any other reset, for example power-up, start to count from 0. */
    if (!(WATCHDOG_REASON & WATCHDOG_REASON_MASK) ||
        (state & STATE_TAG_MASK) != STATE_TAG)
        state = 0;

    /* The last start failed, and "current" still contains its record. Keep the
     * record. */
    if (state && !(state & STATE_CLEAN) &&
        current.sum == record_sum(&current.record))
        copy_words((uint32_t *)&previous, (uint32_t *)&current,
                   sizeof(current));
    else
        previous.sum = ~record_sum(&previous.record);

    /* Prepare a record, in case this start fails before the first snapshot */
    fill_words((uint32_t *)&current, 0, sizeof(current));
    current.record.magic = RECORD_MAGIC;
    current.record.failed_starts = (state & STATE_COUNT) + 1;
    set_string(current.record.reason, "Stopped before the first tick",
               sizeof(current.record.reason));
    current.sum = record_sum(&current.record);

    RP_CLR(RESETS_RESET) = RESET_IO_BANK0 | RESET_PADS_BANK0;
    while (~RESETS_DONE & (RESET_IO_BANK0 | RESET_PADS_BANK0));

    gpio_init_input(GPIO_ESCAPE_1, PAD_PUE);
    gpio_init_input(GPIO_ESCAPE_2, PAD_PUE);

    /* Read the escape buttons twice, with a delay before each read. The
     * pull-up resistors need time to charge the lines, and a short disturbance
     * must not enter the bootloader. */
    bool escape = true;
    for (int i = 0; i < 2 && escape; ++i)
    {
        spin(200000);
        escape = escape_buttons_down();
    }

    if (escape || (state & STATE_GIVE_UP) ||
        (state & STATE_COUNT) >= GUARD_MAX_FAILED)
        give_up(!(state & STATE_WRITING) &&
                previous.sum == record_sum(&previous.record));

    GUARD_STATE = STATE_TAG | ((state & STATE_COUNT) + 1);
    watchdog_start();
}

void boot_guard_enter_bootloader(const char *reason)
{
    disable_irq();

    /* give_up() writes this record to flash after the reset */
    if (!panicked && reason)
        take_snapshot(reason);
    GUARD_STATE = STATE_TAG | STATE_GIVE_UP |
                  (panicked || reason ? 0 : STATE_WRITING);
    rp2350_chip_reset();
}

void boot_guard_poll(void)
{
    WATCHDOG_LOAD = GUARD_TIMEOUT_US;

    if (!escape_buttons_down())
    {
        holding = false;
    }
    else if (!holding)
    {
        holding = true;
        hold_start = usec_timer();
    }
    else if (usec_timer() - hold_start >= GUARD_HOLD_US)
    {
        boot_guard_enter_bootloader("Escape buttons");
    }
}

/* Confirms that this start is good. Resets the count of failed starts. */
static void confirm(void)
{
    confirmed = true;
    GUARD_STATE = STATE_TAG;
}

void boot_guard_tick(void)
{
    static int count;

    boot_guard_poll();

    /* Take regular snapshots. If interrupts stay masked, this handler does not
     * run again, and the watchdog resets the chip. The last snapshot then
     * shows the place in the code. */
    if (++count >= SNAPSHOT_TICKS)
    {
        count = 0;
        take_snapshot("Hang, interrupts masked");
    }

    if (confirmed)
        return;

    if (started)
    {
        if (TIME_AFTER(current_tick, started_tick + BOOT_GUARD_CONFIRM_TICKS))
            confirm();
    }
    else if (usec_timer() - progress_time >= GUARD_PROGRESS_US)
    {
        take_snapshot("Hang during the start");
        rp2350_chip_reset();
    }
}

void boot_guard_progress(void)
{
    progress_time = usec_timer();
}

void boot_guard_started(void)
{
    started_tick = current_tick;
    started = true;
}

void boot_guard_clean_reset(void)
{
    confirmed = true;
    GUARD_STATE = STATE_TAG | STATE_CLEAN;
}

bool boot_guard_confirmed(void)
{
    return confirmed;
}

void boot_guard_fault(uint32_t pc, uint32_t lr)
{
    fault_pc = pc;
    fault_lr = lr;
}

void boot_guard_panic(const char *message)
{
    take_snapshot(message);
    panicked = true;
    usb_console_printf("PANIC: %s", message);
}

const struct boot_guard_record *boot_guard_last_failure(void)
{
    static const struct boot_guard_record *const flash =
        (const void *)(RP2350_FLASH_BASE + RECORD_OFFSET);

    if (previous.sum == record_sum(&previous.record))
        return &previous.record;

    return flash->magic == RECORD_MAGIC ? flash : NULL;
}
