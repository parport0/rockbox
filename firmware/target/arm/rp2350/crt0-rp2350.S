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
#include "cpu.h"

    .syntax unified
    .text

#define SCB_VTOR    0xe000ed08

/*
 * Vector table for the bootrom, at the start of the flash. It contains the
 * initial stack pointer and the start address. The block below contains the
 * address of this table.
 *
 * crt0 later selects the real vector table, __vectors_arm.
 */
    .section .boot.vectors,"a",%progbits
    .global __boot_vectors
__boot_vectors:
    .word   irqstackend
    .word   crt0_start
    .rept   14
    .word   early_fault
    .endr
    .equ    boot_vectors_size, . - __boot_vectors

/*
 * The block that describes the firmware to the bootrom (RP2350 data sheet,
 * section 5.9).
 *
 * The block contains the SHA-256 hash of the firmware. If the hash is wrong,
 * the bootrom does not start the firmware and stays in the bootloader. This is
 * important after an incomplete installation, because the boot guard in such a
 * firmware may not work.
 *
 * The size and the hash are 0 here. tools/mkuf2.c writes the real values after
 * linking.
 */
    .section .boot.block,"a",%progbits
    .global __boot_block
__boot_block:
    .word   0xffffded3                  @ start marker
    .word   0x10210142                  @ IMAGE_DEF: executable, secure ARM, RP2350
    .word   0x00000203                  @ VECTOR_TABLE, 2 words
    .word   __boot_vectors
.Lload_map:
    .word   0x02000706                  @ LOAD_MAP, 7 words, 2 entries
    .word   __boot_vectors - .Lload_map @ what precedes this block
    .word   __boot_vectors
    .word   boot_vectors_size
    .word   __boot_block_end - .Lload_map   @ what follows it
    .word   __boot_block_end
    .word   0                           @ its size
    .word   0x01000247                  @ HASH_DEF, 2 words, SHA-256
    .word   (.Lhash_value - __boot_block) / 4   @ words of this block to include
.Lhash_value:
    .word   0x0000094b                  @ HASH_VALUE, 9 words
    .fill   8, 4, 0
    .word   0x000015ff                  @ LAST, 21 words of items
    .word   0x00000000                  @ no other block: loops to itself
    .word   0xab123579                  @ end marker
__boot_block_end:

    .section .init.text,"ax",%progbits

    .global crt0_start
    .type crt0_start, %function
/*
 * Start of the firmware:
 *
 * 1. Set the stack for interrupts. This code uses it too.
 * 2. Call the boot guard. It can enter the bootloader.
 * 3. Copy code and data from flash to SRAM. Clear .bss.
 * 4. Select the real vector table.
 * 5. Start the clocks and the PSRAM. Clear .psrambss.
 * 6. Fill the stacks with a pattern. The debug menu uses it to show the stack
 *    usage.
 * 7. Switch to the stack of the main thread. Call main().
 */
crt0_start:
    cpsid   i

    /* The bootrom sets the stack limit registers for its own stack. Clear
     * them. */
    movs    r0, #0
    msr     msplim, r0
    msr     psplim, r0
    msr     control, r0
    isb

    /* MSP is the stack pointer for interrupt handlers */
    ldr     r0, =irqstackend
    msr     msp, r0

    /* The boot guard must run before any code that can fail */
    bl      boot_guard_early

    ldr     r0, =_itextbegin
    ldr     r1, =_itextend
    ldr     r2, =_itextcopy
    bl      crt0_area_copy
    ldr     r0, =_databegin
    ldr     r1, =_dataend
    ldr     r2, =_datacopy
    bl      crt0_area_copy

    ldr     r0, =_bssbegin
    ldr     r1, =_bssend
    movs    r2, #0
    bl      crt0_area_clear

    ldr     r0, =SCB_VTOR
    ldr     r1, =__vectors_arm
    str     r1, [r0]
    dsb
    isb

    bl      system_early_init

    ldr     r0, =_psrambssbegin
    ldr     r1, =_psrambssend
    movs    r2, #0
    bl      crt0_area_clear

    ldr     r0, =stackbegin
    ldr     r1, =stackend
    ldr     r2, =0xdeadbeef
    bl      crt0_area_clear
    ldr     r0, =irqstackbegin
    ldr     r1, =irqstackend
    bl      crt0_area_clear

    /* PSP is the stack pointer for threads */
    ldr     r0, =stackend
    msr     psp, r0
    movs    r0, #2
    msr     control, r0
    isb

    bl      main
    b       .

    .ltorg

    .type early_fault, %function
early_fault:
    /* It is too early to show a message, so wait for the watchdog. It resets
     * the chip. After three failed starts, boot_guard_early() enters the
     * bootloader. */
    b       early_fault

/* crt0_area_copy(uint32_t *dst, uint32_t *dst_end, const uint32_t *src) */
    .type crt0_area_copy, %function
crt0_area_copy:
    cmp     r0, r1
    itt     lo
    ldrlo   r3, [r2], #4
    strlo   r3, [r0], #4
    blo     crt0_area_copy
    bx      lr

/* crt0_area_clear(uint32_t *dst, uint32_t *dst_end, uint32_t value) */
    .type crt0_area_clear, %function
crt0_area_clear:
    cmp     r0, r1
    it      lo
    strlo   r2, [r0], #4
    blo     crt0_area_clear
    bx      lr
