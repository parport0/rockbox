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
#include "sd.h"
#include "sdmmc.h"
#include "dma-rp2350.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "sd-bus-rb2350.h"
#include <string.h>

/*
 * SD card driver for SD bus mode with 4 data lines. This mode is often called
 * "SDIO". sd-spi-rb2350.c is the alternative for SPI mode.
 *
 * "SD specification" in the comments means the "SD Specifications Part 1,
 * Physical Layer Simplified Specification". It is free on sdcard.org. The
 * section numbers are from version 6.00.
 *
 * The bus has six lines:
 * - SCK: the clock. The player always drives it, also when the card sends
 *   data.
 * - CMD: the player sends commands, and the card answers with responses.
 * - D0 to D3: the data blocks, in both directions. Each clock moves 4 bits.
 *
 * The RP2350 has no SD controller, so this driver uses a PIO block. PIO means
 * "programmable I/O" (RP2350 data sheet, chapter 11). A PIO block runs small
 * programs that drive and sample pins with exact timing.
 *
 * The PIO program and the rest of the chip exchange data through two FIFOs:
 * - TX FIFO: data to send. The CPU or the DMA writes it, the program reads it.
 * - RX FIFO: received data. The program writes it, the CPU or the DMA reads
 *   it.
 *
 * Read, see sd_bus_read():
 * 1. Send CMD17 (one block) or CMD18 (several blocks). Receive the response.
 * 2. Receive the blocks. A CRC follows each block.
 * 3. After CMD18: send CMD12 to stop.
 *
 * Write, see sd_bus_write():
 * 1. Send CMD24 (one block) or CMD25 (several blocks). Receive the response.
 * 2. Send a block and its CRC. Receive the CRC status. Wait while the card is
 *    busy. Repeat for each block.
 * 3. After CMD25: send CMD12 to stop.
 * 4. Send CMD13 to read the card status. Some write errors are only visible
 *    there.
 */
#define PIO             PIO2_BASE

/*
 * Clock dividers for the PIO. The integer part is in bits 16 to 31.
 *
 * One SCK period is 6 PIO cycles. The faster of the two system clocks is
 * 147.4 MHz:
 * - CLKDIV_FAST: 147.4 MHz / 1 / 6 = 24.6 MHz. The limit is 25 MHz.
 * - CLKDIV_INIT: 147.4 MHz / 62 / 6 = 396 kHz. The limit during the card
 *   identification is 400 kHz (SD specification, section 4.2).
 */
#define CLKDIV_FAST     (1u << 16)
#define CLKDIV_INIT     (62u << 16)

/*
 * The PIO program. It drives SCK and moves the bits.
 *
 * The program has four entry points. pio_prepare() selects one of them:
 * - ENTRY_COMMAND: Send X + 1 bits on CMD. Wait for the start bit of the
 *   response. Receive Y + 1 bits on CMD. Stop.
 * - ENTRY_SEND: Send X + 1 nibbles on D0 to D3. Wait for the start bit of the
 *   CRC status. Receive Y + 1 bits on D0. Stop.
 * - ENTRY_RECEIVE: Wait for the start bit of a block on D0. Receive X + 1
 *   nibbles on D0 to D3. Repeat.
 * - ENTRY_CLOCK: Only drive SCK.
 *
 * A nibble is 4 bits, 1 bit on each data line. X and Y are registers of the
 * PIO. pio_prepare() sets them.
 *
 * How to read the listing:
 * - Each line is one instruction. An instruction takes 1 PIO cycle.
 * - "side 0" sets SCK low, "side 1" sets SCK high. This happens at the same
 *   time as the instruction itself. The data sheet calls it "side-set"
 *   (section 11.5.1).
 * - "[2]" adds 2 cycles of delay after the instruction.
 *
 * Timing: SCK is low for 3 cycles, then high for 3 cycles. A cycle is 6.8 ns
 * at 147.4 MHz.
 * - The program changes its outputs when SCK goes low. The card samples them
 *   when SCK goes high.
 * - The card also changes its outputs when SCK goes low. The program samples
 *   them 5 cycles (34 ns) later, at the end of the high phase.
 *
 * The program waits when it needs data and the TX FIFO is empty. It also waits
 * when it has data and the RX FIFO is full. SCK stops during the wait, and the
 * card waits too. So no data is lost if the CPU or the DMA is late.
 */
static const uint16_t program[] =
{
            /* ENTRY_COMMAND: send X + 1 bits on CMD */
    0x6201, /* 0:  out  pins, 1         side 0 [2]      */
    0x1240, /* 1:  jmp  x--, 0          side 1 [2]      */
            /* Release the lines (make them inputs) */
    0xe280, /* 2:  set  pindirs, 0      side 0 [2]      */
    0xb242, /* 3:  nop                  side 1 [2]      */
            /* Wait for the start bit, which is 0 */
    0xa242, /* 4:  nop                  side 0 [2]      */
    0xb142, /* 5:  nop                  side 1 [1]      */
    0x10c4, /* 6:  jmp  pin, 4          side 1          */
            /* Receive Y + 1 bits, then stop at 13 */
    0xa042, /* 7:  nop                  side 0          */
    0xa142, /* 8:  nop                  side 0 [1]      */
    0xb142, /* 9:  nop                  side 1 [1]      */
    0x5001, /* 10: in   pins, 1         side 1          */
    0x0088, /* 11: jmp  y--, 8          side 0          */
    0x8020, /* 12: push block           side 0          */
    0x000d, /* 13: jmp  13              side 0          */
            /* ENTRY_SEND: send X + 1 nibbles, go to 2 */
    0x6204, /* 14: out  pins, 4         side 0 [2]      */
    0x124e, /* 15: jmp  x--, 14         side 1 [2]      */
    0x0002, /* 16: jmp  2               side 0          */
            /* ENTRY_RECEIVE: wait for the start bit */
    0xa242, /* 17: nop                  side 0 [2]      */
    0xb142, /* 18: nop                  side 1 [1]      */
    0x10d1, /* 19: jmp  pin, 17         side 1          */
            /* Receive X + 1 nibbles, then go to 17 */
    0xa041, /* 20: mov  y, x            side 0          */
    0xa142, /* 21: nop                  side 0 [1]      */
    0xb142, /* 22: nop                  side 1 [1]      */
    0x5004, /* 23: in   pins, 4         side 1          */
    0x0095, /* 24: jmp  y--, 21         side 0          */
            /* ENTRY_CLOCK: drive SCK, nothing else */
    0xa242, /* 25: nop                  side 0 [2]      */
    0x1219, /* 26: jmp  25              side 1 [2]      */
};
#define ENTRY_COMMAND   0
#define ENTRY_SEND      14
#define ENTRY_RECEIVE   17
#define ENTRY_CLOCK     25

/* The PIO goes from instruction WRAP_TOP to instruction WRAP_BOTTOM without a
 * jump instruction */
#define WRAP_BOTTOM     17
#define WRAP_TOP        24

/* Encoded PIO instructions for pio_exec() */
#define PIO_OP_JMP(addr)        (addr)
#define PIO_OP_OUT_X_32         0x6020
#define PIO_OP_OUT_Y_32         0x6040
#define PIO_OP_SET_PINS(x)      (0xe000 | (x))
#define PIO_OP_SET_PINDIRS(x)   (0xe080 | (x))

/* Autopull: the PIO loads the next word from the TX FIFO by itself. Autopush:
 * the PIO stores a full word in the RX FIFO by itself. */
#define SHIFTCTRL   (PIO_SHIFTCTRL_AUTOPULL | PIO_SHIFTCTRL_AUTOPUSH)

/*
 * The DMA moves the 512 data bytes of a block. The CPU moves the CRC.
 *
 * Rejected alternative: a second DMA channel for the CRC, chained to the first
 * channel. This sometimes lost a byte. The second channel starts before the
 * last transfer of the first channel is complete. Its count of the FIFO level
 * is then wrong.
 */
#define DMA_CH      DMA_CH_SD_RX

/* Each data line has its own CRC16. 4 lines * 2 bytes = 8 bytes. */
#define CRC_SIZE    8

/* Length of a block and its CRC on the bus, in nibbles */
#define BLOCK_NIBBLES ((SD_BLOCK_SIZE + CRC_SIZE) * 2)

#define MAX_BLOCKS  256     /* per read command */

/*
 * Timeouts. The SD specification has these limits for the card:
 * - Read: 100 ms (section 4.6.2.1).
 * - Write: 250 ms, for SDXC cards 500 ms (section 4.6.2.2).
 * - Initialization: 1 s (section 4.2.3).
 * Some cards are slower, so the timeouts here are longer.
 */
#define READ_TIMEOUT    (HZ / 2)
#define WRITE_TIMEOUT   HZ
#define INIT_TIMEOUT    (2 * HZ)

/* Bits of the OCR (operation conditions register), SD specification,
 * section 5.1 */
#define OCR_VOLTAGES    0x00ff8000  /* 2.7 to 3.6 V */
#define OCR_BUSY        (1u << 31)  /* 1 = initialization is complete */

/* The error bits of the card status, SD specification, section 4.10.1 */
#define STATUS_ERRORS   0xfdff8008

/* The CRC status that the card sends after each block of a write. 010 means
 * that the CRC was correct. The last bit is the end bit, 1. */
#define WRITE_ACCEPTED  0x5

/* The response formats, SD specification, section 4.9 */
enum response
{
    RESPONSE_NONE,
    RESPONSE_SHORT,     /* 48 bits with CRC7: R1, R6, R7 */
    RESPONSE_NO_CRC,    /* 48 bits without CRC7: R3 */
    RESPONSE_LONG,      /* 136 bits: R2 */
};

/* The interrupt handler releases this semaphore after each block */
static struct semaphore block_done;

/*
 * State of the current read, for the interrupt handler:
 * blocks_left: number of blocks that the DMA has not received yet
 * crc_dest:    where to store the CRC of the next block
 * crc_reads:   number of reads from the RX FIFO for one CRC
 */
static volatile int blocks_left;
static uint32_t (*crc_dest)[2];
static int crc_reads;

/* The last response, without the command number. A 48 bit response uses only
 * response[0]. */
static uint32_t response[4];

/* The received CRCs of the current read */
static uint32_t crcs[MAX_BLOCKS][CRC_SIZE / 4]
    __attribute__((section(".psrambss")));

/*
 * Calculates the last byte of a command or response: CRC7 (7 bits) and the end
 * bit (always 1). SD specification, section 4.5.
 *
 * data, count: the bytes before the CRC
 */
static uint8_t crc7(const uint8_t *data, size_t count)
{
    uint8_t crc = 0;
    while (count--)
    {
        crc ^= *data++;
        for (int i = 0; i < 8; ++i)
            crc = (crc << 1) ^ (crc & 0x80 ? 0x12 : 0);
    }
    return crc | 1;
}

/*
 * Calculates the CRC16 of a block for all four data lines at once. SD
 * specification, section 4.5.
 *
 * The bits of the block are distributed over the lines. D3 carries bits 7 and
 * 3 of each byte, D2 carries bits 6 and 2, and so on. Each line has a CRC16 of
 * its own bits.
 *
 * This function keeps the four CRCs in one 64 bit value. The bits are
 * interleaved in the same way as in the data. Each step then handles 32 bits
 * of data, 8 bits per line.
 *
 * data: 512 bytes. No alignment is necessary.
 * Returns the four CRCs in the order in which they go over the bus.
 */
static uint64_t SRAM_CODE_ATTR crc16_four_lines(const uint8_t *data)
{
    const uint32_t *p = (const uint32_t *)data;
    uint64_t crc = 0;

    for (int i = 0; i < SD_BLOCK_SIZE / 4; ++i)
    {
        uint32_t in, out = crc >> 32;
        /* The compiler assumes that a uint32_t pointer is aligned, but this
         * pointer may be unaligned. The LDR instruction accepts both. REV
         * swaps the bytes, because the first byte on the bus is the high byte
         * here. */
        asm volatile ("ldr %0, [%1], #4\n rev %0, %0" : "=r"(in), "+r"(p)
                      : : "memory");
        out ^= out >> 16;
        out ^= in >> 16;
        /* The CRC16 polynomial has terms at bits 0, 5 and 12. The shifts are 4
         * times larger, because four CRCs are interleaved. */
        uint64_t taps = out ^ in;
        crc = (crc << 32) ^ taps ^ (taps << 20) ^ (taps << 48);
    }
    return crc;
}

/* Executes one PIO instruction that is not part of the program, and waits
 * until it is complete. The program must be stopped. */
static void pio_exec(uint32_t op)
{
    PIO_SM_INSTR(PIO) = op;
    while (PIO_SM_EXECCTRL(PIO) & PIO_EXECCTRL_STALLED);
}

/*
 * Prepares the PIO for one transfer. pio_run() then starts it.
 *
 * 1. Stop the program.
 * 2. Clear both FIFOs.
 * 3. Select the pins.
 * 4. Load X and Y.
 * 5. If the transfer starts with sending, drive the pins high (idle level).
 * 6. Jump to the entry point.
 *
 * entry:     ENTRY_*
 * first_pin: GPIO_SD_CMD or GPIO_SD_D0
 * pins:      number of pins to send on
 * send:      true if the transfer starts with sending
 * x, y:      values for X and Y, see the PIO program
 */
static void pio_prepare(int entry, int first_pin, int pins, bool send,
                        uint32_t x, uint32_t y)
{
    PIO_CTRL(PIO) = 0;
    /* Each change of a FJOIN bit clears both FIFOs. (FJOIN joins the two FIFOs
     * to one long FIFO.) */
    PIO_SM_SHIFTCTRL(PIO) = SHIFTCTRL | PIO_SHIFTCTRL_FJOIN_RX;
    PIO_SM_SHIFTCTRL(PIO) = SHIFTCTRL;
    PIO_SM_EXECCTRL(PIO) = PIO_EXECCTRL_WRAP(WRAP_BOTTOM, WRAP_TOP) |
                           PIO_EXECCTRL_JMP_PIN(first_pin);
    PIO_SM_PINCTRL(PIO) = PIO_PINCTRL_SIDESET(GPIO_SD_SCK, 1u) |
                          PIO_PINCTRL_SET(first_pin, (uint32_t)pins) |
                          PIO_PINCTRL_OUT(first_pin, (uint32_t)pins) |
                          PIO_PINCTRL_IN((uint32_t)first_pin);
    PIO_CTRL(PIO) = PIO_CTRL_SM0_RESTART | PIO_CTRL_SM0_CLKDIV_RST;

    PIO_TXF(PIO, 0) = x;
    pio_exec(PIO_OP_OUT_X_32);
    PIO_TXF(PIO, 0) = y;
    pio_exec(PIO_OP_OUT_Y_32);
    if (send)
    {
        pio_exec(PIO_OP_SET_PINS((1u << pins) - 1));
        pio_exec(PIO_OP_SET_PINDIRS((1u << pins) - 1));
    }
    pio_exec(PIO_OP_JMP(entry));
}

static void pio_run(void)
{
    PIO_CTRL(PIO) = PIO_CTRL_SM0_EN;
}

/*
 * Reads one word from the RX FIFO.
 *
 * word: gets the received word
 * Returns false if there is no word within timeout_us.
 */
static bool pio_receive(uint32_t *word, uint32_t timeout_us)
{
    uint32_t start = usec_timer();
    bool late;

    /* Read the timer first, and the FIFO after that. A long interrupt can come
     * between the two. In the other order, that could look like a timeout
     * although the word has arrived. */
    do
    {
        late = usec_timer() - start > timeout_us;
        if (!(PIO_FSTAT(PIO) & PIO_FSTAT_RXEMPTY0))
        {
            *word = PIO_RXF(PIO, 0);
            return true;
        }
    }
    while (!late);

    return false;
}

/* Writes one word to the TX FIFO. Waits while the FIFO is full. */
static void pio_send(uint32_t word)
{
    while (PIO_FSTAT(PIO) & PIO_FSTAT_TXFULL0);
    PIO_TXF(PIO, 0) = word;
}

/*
 * Sends a command and receives the response.
 *
 * 1. Send 16 idle bits (1) and the 48 bits of the command.
 * 2. Receive the response.
 * 3. Remove the first 8 bits of the response and store the rest in response[].
 * 4. Check the CRC7. For 48 bit responses, also check the command number.
 *
 * cmd:  command number, SD_* in sdmmc.h
 * arg:  argument of the command, 32 bits
 * type: expected format of the response
 * Returns 0 if response[] is valid, -60 if there was no response, -61 if the
 * response was damaged. The caller must check the error bits in the response.
 */
static int send_command(int cmd, uint32_t arg, enum response type)
{
    /* The card starts its response after at most 64 clocks. In total: 64 bits
     * sent + 64 clocks + 136 bits received = 264 clocks. That is 0.7 ms at
     * 396 kHz. */
    const uint32_t timeout_us =
        PIO_SM_CLKDIV(PIO) == CLKDIV_FAST ? 200 : 2000;
    const uint8_t frame[5] = { 0x40 | cmd, arg >> 24, arg >> 16, arg >> 8, arg };
    /* The response has 136 or 48 bits. The PIO program does not store the
     * start bit. */
    const int bits = type == RESPONSE_LONG ? 135 : 47;

    /* After a response, the card needs 8 more clocks to complete the operation
     * (SD specification, section 4.4). The idle bits provide them. */
    pio_prepare(ENTRY_COMMAND, GPIO_SD_CMD, 1, true, 64 - 1, bits - 1);
    PIO_TXF(PIO, 0) = 0xffff0000 | frame[0] << 8 | frame[1];
    PIO_TXF(PIO, 0) = arg << 8 | crc7(frame, sizeof(frame));
    pio_run();

    uint32_t raw[5];
    if (type == RESPONSE_NONE)
    {
        pio_receive(raw, timeout_us);
        return 0;
    }

    for (int i = 0; i < bits / 32 + 1; ++i)
    {
        if (!pio_receive(&raw[i], timeout_us))
            return -60;
    }

    /* raw[] starts with 7 bits that are not part of the content: the
     * transmission bit (0) and the command number (6 bits). So the content is
     * shifted by 7. */
    if (type == RESPONSE_LONG)
    {
        for (int i = 0; i < 3; ++i)
            response[i] = raw[i] << 7 | raw[i + 1] >> 25;
        response[3] = raw[3] << 7 | (raw[4] & 0x7f);

        uint8_t check[15];
        for (unsigned int i = 0; i < sizeof(check); ++i)
            check[i] = response[i / 4] >> (24 - i % 4 * 8);
        return (response[3] & 0xff) == crc7(check, sizeof(check)) ? 0 : -61;
    }

    response[0] = raw[0] << 7 | ((raw[1] >> 8) & 0x7f);
    if (type == RESPONSE_SHORT)
    {
        const uint32_t r = response[0];
        const uint8_t check[5] = { cmd, r >> 24, r >> 16, r >> 8, r };
        if (raw[0] >> 25 != (uint32_t)cmd ||
            (raw[1] & 0xff) != crc7(check, sizeof(check)))
            return -61;
    }
    return 0;
}

/*
 * Sends an application command (ACMD): first CMD55 (APP_CMD), then the command
 * itself.
 *
 * The arguments and the return value are the same as for send_command().
 */
static int send_app_command(const tCardInfo *card, int cmd, uint32_t arg,
                            enum response type)
{
    int rc = send_command(SD_APP_CMD, card->rca << 16, RESPONSE_SHORT);
    return rc < 0 ? rc : send_command(cmd, arg, type);
}

/*
 * Waits until the card is not busy. A busy card holds D0 low.
 *
 * The card needs clocks to release D0, so SCK runs during the wait. Other
 * threads can run if the wait takes longer than 200 us.
 *
 * timeout: in ticks
 * Returns false if the card is still busy after the timeout.
 */
static bool wait_ready(long timeout)
{
    pio_prepare(ENTRY_CLOCK, GPIO_SD_D0, 4, false, 0, 0);
    pio_run();

    long end = current_tick + timeout;
    uint32_t start = usec_timer();
    bool ready;

    udelay(PIO_SM_CLKDIV(PIO) == CLKDIV_FAST ? 1 : 20);
    while (!(ready = gpio_get(GPIO_SD_D0)) && TIME_BEFORE(current_tick, end))
    {
        /* A thread switch takes longer than most waits, so do not yield at
         * first */
        if (usec_timer() - start > 200)
            yield();
    }

    PIO_CTRL(PIO) = 0;
    return ready;
}

/*
 * Interrupt handler: the DMA has moved the 512 bytes of one block.
 *
 * Read:
 * 1. Read the CRC of the block from the RX FIFO and store it in crc_dest. The
 *    CRC arrives less than 1 us after the block, so this waits for it.
 * 2. Start the DMA for the next block. If the next block arrives before that,
 *    it waits in the RX FIFO. SCK stops when the FIFO is full.
 * 3. Release block_done.
 *
 * Write: only release block_done. send_block() sends the CRC.
 */
void dma2_irq_handler(void)
{
    DMA_INTS(DMA_IRQ_SD) = 1u << DMA_CH;

    if (blocks_left > 0)
    {
        uint32_t words[2] = { 0 }, start = usec_timer();
        for (int i = 0; i < crc_reads; ++i)
        {
            while ((PIO_FSTAT(PIO) & PIO_FSTAT_RXEMPTY0) &&
                   usec_timer() - start < 20);
            uint32_t *word = &words[i * 2 / crc_reads];
            *word = crc_reads == 2 ? PIO_RXF(PIO, 0)
                                   : *word << 8 | PIO_RXF(PIO, 0);
        }
        (*crc_dest)[0] = words[0];
        (*crc_dest)[1] = words[1];
        crc_dest++;

        /* The DMA channel keeps its write address and reloads its count. So it
         * continues at the next block of the buffer. */
        if (--blocks_left > 0)
            DMA_MULTI_TRIGGER = 1u << DMA_CH;
    }

    semaphore_release(&block_done);
}

/* Stops the DMA after an error. No interrupt and no DMA access of the failed
 * transfer can come after this. */
static void dma_stop(void)
{
    int irq = disable_irq_save();
    blocks_left = 0;
    dma_abort(1u << DMA_CH);
    DMA_INTS(DMA_IRQ_SD) = 1u << DMA_CH;
    restore_irq(irq);
    while (semaphore_wait(&block_done, TIMEOUT_NOBLOCK) == OBJ_WAIT_SUCCEEDED);
}

/*
 * Selects how the DMA accesses the buffer: 32 bit words if the buffer is
 * aligned to 4 bytes, otherwise single bytes.
 *
 * The PIO sends the high byte of a word first, but the first byte of the
 * buffer is the low byte. So the DMA swaps the bytes of each word.
 *
 * buf:        the buffer
 * ctrl:       gets the bits for the DMA control register
 * thresholds: gets the bits for the PIO: the number of bits per FIFO word
 * Returns the size of an access in bytes, 4 or 1.
 */
static uint32_t dma_unit(const void *buf, uint32_t *ctrl, uint32_t *thresholds)
{
    if ((uintptr_t)buf & 3)
    {
        *ctrl = DMA_CTRL_SIZE_8 | DMA_CTRL_EN;
        *thresholds = PIO_SHIFTCTRL_PUSH_THRESH(8u) |
                      PIO_SHIFTCTRL_PULL_THRESH(8u);
        return 1;
    }
    *ctrl = DMA_CTRL_SIZE_32 | DMA_CTRL_BSWAP | DMA_CTRL_EN;
    *thresholds = 0;
    return 4;
}

/*
 * Receives the data blocks after CMD17 or CMD18.
 *
 * 1. Prepare the PIO and the DMA for the first block, and start them.
 * 2. Wait for the interrupt of each block, then compare the CRC. The next
 *    block arrives at the same time.
 *
 * count: number of blocks, 1 to MAX_BLOCKS
 * buf:   destination
 * Returns 0, -71 (timeout) or -72 (wrong CRC).
 */
static int receive_blocks(int count, uint8_t *buf)
{
    uint32_t ctrl, thresholds;
    const uint32_t unit = dma_unit(buf, &ctrl, &thresholds);
    ctrl |= DMA_CTRL_TREQ(DREQ_PIO2_RX0) | DMA_CTRL_INCR_WRITE;

    pio_prepare(ENTRY_RECEIVE, GPIO_SD_D0, 4, false, BLOCK_NIBBLES - 1, 0);
    PIO_SM_SHIFTCTRL(PIO) = SHIFTCTRL | PIO_SHIFTCTRL_FJOIN_RX | thresholds;

    blocks_left = count;
    crc_dest = crcs;
    crc_reads = CRC_SIZE / unit;
    DMA_READ_ADDR(DMA_CH) = (uintptr_t)&PIO_RXF(PIO, 0);
    DMA_WRITE_ADDR(DMA_CH) = (uintptr_t)buf;
    DMA_TRANS_COUNT(DMA_CH) = SD_BLOCK_SIZE / unit;
    DMA_CTRL_TRIG(DMA_CH) = ctrl | DMA_CTRL_CHAIN(DMA_CH);
    pio_run();

    for (int i = 0; i < count; ++i)
    {
        if (semaphore_wait(&block_done, READ_TIMEOUT) != OBJ_WAIT_SUCCEEDED)
        {
            dma_stop();
            return -71;
        }

        uint64_t crc = crc16_four_lines(buf + i * SD_BLOCK_SIZE);
        if (crcs[i][0] != (uint32_t)(crc >> 32) ||
            crcs[i][1] != (uint32_t)crc)
        {
            dma_stop();
            return -72;
        }
    }
    return 0;
}

/*
 * Sends CMD12 (STOP_TRANSMISSION) and waits until the card is not busy.
 *
 * timeout: for the busy state, in ticks
 * Returns 0, -73 (CMD12 failed) or -74 (timeout).
 */
static int stop_transmission(long timeout)
{
    /* Ignore the OUT_OF_RANGE bit. The card reads ahead. After a read of the
     * last block of the card, it reports OUT_OF_RANGE although the read was
     * correct. */
    if (send_command(SD_STOP_TRANSMISSION, 0, RESPONSE_SHORT) != 0 ||
        (response[0] & STATUS_ERRORS & ~SD_R1_OUT_OF_RANGE))
        return -73;
    return wait_ready(timeout) ? 0 : -74;
}

/*
 * Reads up to MAX_BLOCKS blocks with one command (CMD17 or CMD18).
 *
 * addr:  first block, see sd_bus_read()
 * count: number of blocks
 * buf:   destination
 * Returns 0 or a negative error code.
 */
static int read_run(uint32_t addr, int count, uint8_t *buf)
{
    if (send_command(count > 1 ? SD_READ_MULTIPLE_BLOCK : SD_READ_SINGLE_BLOCK,
                     addr, RESPONSE_SHORT) != 0 ||
        (response[0] & STATUS_ERRORS))
        return -70;

    int rc = receive_blocks(count, buf);
    if (count > 1)
    {
        int stop = stop_transmission(READ_TIMEOUT);
        if (rc == 0)
            rc = stop;
    }
    return rc;
}

/*
 * Sends one data block during a write, and receives the CRC status of the
 * card. After this the card is busy. The caller must call wait_ready().
 *
 * The order on D0 to D3:
 * 1. Idle nibbles and a start nibble. The CPU writes them.
 * 2. The 512 bytes of the block. The DMA writes them.
 * 3. The CRC16 of each line and an end nibble. The CPU writes them.
 *
 * buf: 512 bytes. No alignment is necessary.
 * Returns 0, -81 (the DMA did not complete), -82 (no CRC status) or -83 (the
 * card did not accept the block).
 */
static int send_block(const uint8_t *buf)
{
    uint32_t ctrl, thresholds, status;
    const uint32_t unit = dma_unit(buf, &ctrl, &thresholds);
    const uint64_t crc = crc16_four_lines(buf);
    ctrl |= DMA_CTRL_TREQ(DREQ_PIO2_TX0) | DMA_CTRL_INCR_READ;

    /* X: number of nibbles to send. 8 (or 4) nibbles before the data, the last
     * one is the start nibble. Then the block, the CRC and 1 end nibble.
     * Y: number of bits to receive. 3 bits of CRC status and the end bit. */
    pio_prepare(ENTRY_SEND, GPIO_SD_D0, 4, true,
                (unit == 4 ? 8 : 4) + BLOCK_NIBBLES + 1 - 1, 4 - 1);
    PIO_SM_SHIFTCTRL(PIO) = SHIFTCTRL | thresholds;
    if (unit == 4)
    {
        /* 7 idle nibbles (1111) and the start nibble (0000) */
        PIO_TXF(PIO, 0) = 0xfffffff0;
    }
    else
    {
        /* The same with 8 bits per FIFO word: 3 idle nibbles and the start
         * nibble */
        PIO_TXF(PIO, 0) = 0xffffffff;
        PIO_TXF(PIO, 0) = 0xf0f0f0f0;
    }

    DMA_READ_ADDR(DMA_CH) = (uintptr_t)buf;
    DMA_WRITE_ADDR(DMA_CH) = (uintptr_t)&PIO_TXF(PIO, 0);
    DMA_TRANS_COUNT(DMA_CH) = SD_BLOCK_SIZE / unit;
    DMA_CTRL_TRIG(DMA_CH) = ctrl | DMA_CTRL_CHAIN(DMA_CH);
    pio_run();

    if (semaphore_wait(&block_done, HZ) != OBJ_WAIT_SUCCEEDED)
    {
        dma_stop();
        return -81;
    }

    /* Send the CRC. SCK has stopped because the TX FIFO is empty, so a delay
     * here is no problem. */
    if (unit == 4)
    {
        pio_send(crc >> 32);
        pio_send(crc);
    }
    else
    {
        /* With 8 bits per FIFO word, the PIO uses only the high byte of a
         * word */
        for (int i = 0; i < CRC_SIZE; ++i)
            pio_send((uint32_t)((crc << (8 * i)) >> 32));
    }
    /* The end nibble. The PIO program does not send the rest of this word. */
    pio_send(0xffffffff);

    if (!pio_receive(&status, 100))
        return -82;
    return (status & 0xf) == WRITE_ACCEPTED ? 0 : -83;
}

/*
 * Writes blocks with one command (CMD24 or CMD25).
 *
 * card:  the card, for its address (RCA)
 * addr:  first block, see sd_bus_write()
 * count: number of blocks
 * buf:   source
 * Returns 0 or a negative error code.
 */
static int write_run(const tCardInfo *card, uint32_t addr, int count,
                     const uint8_t *buf)
{
    if (send_command(count > 1 ? SD_WRITE_MULTIPLE_BLOCK : SD_WRITE_BLOCK,
                     addr, RESPONSE_SHORT) != 0 ||
        (response[0] & STATUS_ERRORS))
        return -80;

    int rc = 0;
    for (int i = 0; i < count && rc == 0; ++i)
    {
        rc = send_block(buf + i * SD_BLOCK_SIZE);
        if (!wait_ready(WRITE_TIMEOUT) && rc == 0)
            rc = -84;
    }

    if (count > 1)
    {
        int stop = stop_transmission(WRITE_TIMEOUT);
        if (rc == 0)
            rc = stop;
    }

    /* CMD13: read the card status. If the card could not store the last block,
     * no other response shows this error. */
    if (rc == 0 &&
        (send_command(SD_SEND_STATUS, card->rca << 16, RESPONSE_SHORT) != 0 ||
         (response[0] & STATUS_ERRORS)))
        rc = -85;
    return rc;
}

/* The card of the last call to sd_bus_card_init() */
static const tCardInfo *current_card;

int sd_bus_read(uint32_t addr, int count, uint8_t *buf)
{
    const uint32_t step = current_card->ocr & OCR_CCS ? 1 : SD_BLOCK_SIZE;
    int rc = 0;

    while (count > 0 && rc == 0)
    {
        int run = MIN(count, MAX_BLOCKS);
        rc = read_run(addr, run, buf);
        addr += run * step;
        buf += run * SD_BLOCK_SIZE;
        count -= run;
    }
    PIO_CTRL(PIO) = 0;
    return rc;
}

int sd_bus_write(uint32_t addr, int count, const uint8_t *buf)
{
    int rc = write_run(current_card, addr, count, buf);
    PIO_CTRL(PIO) = 0;
    return rc;
}

/*
 * Initializes the card. The order is from the SD specification, sections 4.2.3
 * and 4.3. ACMDn is an application command, see send_app_command().
 *
 * 1. At least 74 clocks at 400 kHz or less
 * 2. CMD0 (GO_IDLE_STATE): reset the card
 * 3. CMD8 (SEND_IF_COND): find out if the card has version 2.00 or later
 * 4. ACMD41 (SD_SEND_OP_COND): start the initialization, repeat until complete
 * 5. CMD2 (ALL_SEND_CID): read the CID register (card identification)
 * 6. CMD3 (SEND_RELATIVE_ADDR): get the RCA (relative card address)
 * 7. CMD9 (SEND_CSD): read the CSD register (card size and properties)
 * 8. CMD7 (SELECT_CARD): go to the data transfer mode
 * 9. Set SCK to 24.6 MHz
 * 10. ACMD42 (SET_CLR_CARD_DETECT): disconnect the pull-up resistor on D3
 *     inside the card
 * 11. ACMD6 (SET_BUS_WIDTH): use 4 data lines
 * 12. CMD16 (SET_BLOCKLEN): set the block length to 512 bytes. Only SDSC cards
 *     need this.
 *
 * card: gets the registers CID, CSD and OCR, the RCA and the card size
 * Returns 0 or a negative error code. Each step has its own code.
 */
static int card_init_steps(tCardInfo *card)
{
    int rc;

    PIO_SM_CLKDIV(PIO) = CLKDIV_INIT;

    /* At least 74 clocks (SD specification, section 6.4.1.1). wait_ready() has
     * prepared the PIO to drive SCK. 250 us * 396 kHz = 99 clocks. */
    wait_ready(0);
    pio_run();
    udelay(250);

    /* CMD0. It has no response, so send it twice in case the first is lost. */
    send_command(SD_GO_IDLE_STATE, 0, RESPONSE_NONE);
    send_command(SD_GO_IDLE_STATE, 0, RESPONSE_NONE);

    /* CMD8. 0x1aa: 1 = supply of 2.7 to 3.6 V, 0xaa = check pattern. The card
     * must send both back. Cards before version 2.00 do not answer. */
    rc = send_command(SD_SEND_IF_COND, 0x1aa, RESPONSE_SHORT);
    if (rc == 0)
    {
        if ((response[0] & 0xfff) != 0x1aa)
            return -62;
        card->sd2plus = 1;
    }

    /* ACMD41. OCR_CCS tells the card that this driver supports SDHC and
     * SDXC. */
    long end = current_tick + INIT_TIMEOUT;
    while (1)
    {
        rc = send_app_command(card, SD_APP_OP_COND,
                              OCR_VOLTAGES | (card->sd2plus ? OCR_CCS : 0),
                              RESPONSE_NO_CRC);
        if (rc < 0)
            return rc;
        if (response[0] & OCR_BUSY)
            break;
        if (TIME_AFTER(current_tick, end))
            return -63;
        sleep(1);
    }
    card->ocr = response[0];

    /* CMD2 */
    if (send_command(SD_ALL_SEND_CID, 0, RESPONSE_LONG) != 0)
        return -64;
    memcpy(card->cid, response, sizeof(card->cid));

    /* CMD3 */
    if (send_command(SD_SEND_RELATIVE_ADDR, 0, RESPONSE_SHORT) != 0)
        return -65;
    card->rca = response[0] >> 16;

    /* CMD9 */
    if (send_command(SD_SEND_CSD, card->rca << 16, RESPONSE_LONG) != 0)
        return -66;
    memcpy(card->csd, response, sizeof(card->csd));
    sd_parse_csd(card);

    /* CMD7 */
    if (send_command(SD_SELECT_CARD, card->rca << 16, RESPONSE_SHORT) != 0 ||
        !wait_ready(READ_TIMEOUT))
        return -67;

    PIO_SM_CLKDIV(PIO) = CLKDIV_FAST;

    /* ACMD42, ACMD6 (2 = 4 data lines), CMD16 */
    if (send_app_command(card, SD_SET_CLR_CARD_DETECT, 0, RESPONSE_SHORT) != 0 ||
        send_app_command(card, SD_SET_BUS_WIDTH, 2, RESPONSE_SHORT) != 0 ||
        send_command(SD_SET_BLOCKLEN, SD_BLOCK_SIZE, RESPONSE_SHORT) != 0)
        return -68;
    return 0;
}

int sd_bus_card_init(tCardInfo *card)
{
    const uint32_t line = PAD_IE | PAD_SCHMITT | PAD_PUE | PAD_DRIVE_4MA;

    /* Set the levels and directions in the PIO before the pins are connected
     * to it: SCK is a low output, CMD and D0 to D3 are inputs. */
    PIO_CTRL(PIO) = 0;
    PIO_SM_PINCTRL(PIO) = PIO_PINCTRL_SET(GPIO_SD_CMD, 5u);
    pio_exec(PIO_OP_SET_PINDIRS(0));
    PIO_SM_PINCTRL(PIO) = PIO_PINCTRL_SET(GPIO_SD_SCK, 1u);
    pio_exec(PIO_OP_SET_PINS(0));
    pio_exec(PIO_OP_SET_PINDIRS(1));

    gpio_set_function(GPIO_SD_SCK, GPIO_FUNC_PIO2, PAD_DRIVE_8MA);
    gpio_set_function(GPIO_SD_CMD, GPIO_FUNC_PIO2, line);
    gpio_set_function(GPIO_SD_D0, GPIO_FUNC_PIO2, line);
    gpio_set_function(GPIO_SD_D1, GPIO_FUNC_PIO2, line);
    gpio_set_function(GPIO_SD_D2, GPIO_FUNC_PIO2, line);
    gpio_set_function(GPIO_SD_D3, GPIO_FUNC_PIO2, line);
    DMA_INTE(DMA_IRQ_SD) = 1u << DMA_CH;

    current_card = card;
    int rc = card_init_steps(card);
    PIO_CTRL(PIO) = 0;
    return rc;
}

void sd_bus_init(void)
{
    semaphore_init(&block_done, MAX_BLOCKS, 0);
    rp2350_reset_block(RESET_PIO2);

    for (unsigned int i = 0; i < ARRAYLEN(program); ++i)
        PIO_INSTR_MEM(PIO, i) = program[i];

    /* Each input normally goes through a synchronizer, which adds a delay of 2
     * cycles. The PIO program needs the inputs without this delay. */
    PIO_SYNC_BYPASS(PIO) = 0x1fu << GPIO_SD_CMD;
}
