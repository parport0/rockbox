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
/*
 * The PIO program and the transfer and register functions are based on
 * cyw43_bus_pio_spi.pio and cyw43_bus_pio_spi.c of the pico-sdk:
 *
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
/*
 * The functions that cyw43-driver needs from the player. cyw43-driver is the
 * driver for the radio chip, a CYW43439. The driver defines the names of these
 * functions. They provide the bus, register access, delays and memory.
 *
 * The bus is SPI with one data line for both directions. PIO0 makes the
 * signals. While the chip is not selected, the data line has a second
 * function: the chip uses it as an interrupt line.
 *
 * Only the Bluetooth thread uses these functions, so they need no lock.
 */
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "cpu.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "dma-rp2350.h"
#include <assert.h>
#include <string.h>
#include "cyw43.h"
#include "cyw43_internal.h"
#include "cyw43_spi.h"
#include "bt-port.h"

/* 153.6 MHz / 2 / 2 cycles per bit = 38.4 MHz. The limit of the chip is
 * 50 MHz. */
#define SPI_CLKDIV          2

/*
 * The PIO program for one transfer. It sends X + 1 bits and then receives Y +
 * 1 bits. cyw43_spi_transfer() sets the PIO registers X and Y.
 *
 * How to read the listing:
 * - Each line is one instruction. An instruction takes 1 PIO cycle. One bit
 *   takes 2 instructions.
 * - "side 0" sets the clock line low, "side 1" sets it high. This happens at
 *   the same time as the instruction itself. The RP2350 data sheet calls it
 *   "side-set" (section 11.5.1).
 *
 * The radio chip changes its data when the clock goes low. The data needs some
 * time to arrive. At this speed, the program reads each bit one full clock
 * period later.
 */
static const uint16_t spi_program[] =
{
    0x6001, /* 0:  out  pins, 1         side 0  */
    0x1040, /* 1:  jmp  x--, 0          side 1  */
    0xe080, /* 2:  set  pindirs, 0      side 0  */
    0xb042, /* 3:  nop                  side 1  */
    0x4001, /* 4:  in   pins, 1         side 0  */
    0x1084, /* 5:  jmp  y--, 4          side 1  */
};
/*
 * WRAP is the last instruction. After it, the program starts again. A transfer
 * that only sends ends at instruction 1. A transfer in both directions ends at
 * instruction 5.
 */
#define WRAP_WRITE          1
#define WRAP_WRITE_READ     5

/* Encoded PIO instructions for pio_exec() */
#define PIO_OP_JMP(addr)        (addr)
#define PIO_OP_OUT_X_32         0x6020
#define PIO_OP_OUT_Y_32         0x6040
#define PIO_OP_SET_PINS(x)      (0xe000 | (x))
#define PIO_OP_SET_PINDIRS(x)   (0xe080 | (x))

/* Autopull and autopush: the PIO moves data between the program and the FIFOs
 * by itself */
#define SHIFTCTRL   (PIO_SHIFTCTRL_AUTOPULL | PIO_SHIFTCTRL_AUTOPUSH)

#define PAD_DATA    (PAD_IE | PAD_SCHMITT | PAD_PDE | PAD_DRIVE_4MA)
#define PAD_CLK     (PAD_IE | PAD_PDE | PAD_DRIVE_12MA | PAD_SLEWFAST)

/* Executes one PIO instruction that is not part of the program, and waits
 * until it is complete. The program must be stopped. */
static void pio_exec(uint32_t op)
{
    PIO_SM_INSTR(PIO0_BASE) = op;
    while (PIO_SM_EXECCTRL(PIO0_BASE) & PIO_EXECCTRL_STALLED);
}

/* Loads the PIO program. cyw43_spi_reset() sets up the pins. */
int cyw43_spi_init(cyw43_int_t *self)
{
    (void)self;
    rp2350_reset_block(RESET_PIO0);

    for (unsigned int i = 0; i < ARRAYLEN(spi_program); ++i)
        PIO_INSTR_MEM(PIO0_BASE, i) = spi_program[i];

    PIO_SM_CLKDIV(PIO0_BASE) = SPI_CLKDIV << 16;
    PIO_SM_SHIFTCTRL(PIO0_BASE) = SHIFTCTRL;
    PIO_SYNC_BYPASS(PIO0_BASE) = 1u << GPIO_RADIO_DATA;

    PIO_SM_PINCTRL(PIO0_BASE) = PIO_PINCTRL_SET(GPIO_RADIO_CLK, 1u);
    pio_exec(PIO_OP_SET_PINS(0));
    pio_exec(PIO_OP_SET_PINDIRS(1));
    PIO_SM_PINCTRL(PIO0_BASE) = PIO_PINCTRL_SIDESET(GPIO_RADIO_CLK, 1u) |
                                PIO_PINCTRL_SET(GPIO_RADIO_DATA, 1u) |
                                PIO_PINCTRL_OUT(GPIO_RADIO_DATA, 1u) |
                                PIO_PINCTRL_IN(GPIO_RADIO_DATA);
    return 0;
}

void cyw43_spi_deinit(cyw43_int_t *self)
{
    (void)self;
    PIO_CTRL(PIO0_BASE) = 0;

    /* Set the pins low, because the power of the chip is cut after this.
     * Current from a high pin would flow into the chip through its input. */
    SIO_GPIO_OE_CLR(0) = 1u << GPIO_RADIO_CS;
    gpio_set_function(GPIO_RADIO_DATA, GPIO_FUNC_NULL, PAD_PDE);
    gpio_set_function(GPIO_RADIO_CLK, GPIO_FUNC_NULL, PAD_PDE);
    gpio_set_function(GPIO_RADIO_CS, GPIO_FUNC_NULL, PAD_PDE);
}

void cyw43_spi_gpio_setup(void)
{
    /* The chip selects its interface at power-up. A low level on this line
     * selects SPI. */
    gpio_init_output(GPIO_RADIO_DATA, 0, PAD_DRIVE_4MA);
    gpio_init_output(GPIO_RADIO_CS, 1, PAD_DRIVE_4MA);
}

/* Switches the power of the radio chip off and on. Connects the pins to the
 * PIO. */
void cyw43_spi_reset(void)
{
    gpio_put(GPIO_RADIO_ON, 0);
    cyw43_delay_ms(20);
    gpio_put(GPIO_RADIO_ON, 1);
    cyw43_delay_ms(250);

    SIO_GPIO_OE_CLR(0) = 1u << GPIO_RADIO_DATA;
    gpio_set_function(GPIO_RADIO_DATA, GPIO_FUNC_PIO0, PAD_DATA);
    gpio_set_function(GPIO_RADIO_CLK, GPIO_FUNC_PIO0, PAD_CLK);
}

/*
 * Starts a DMA channel between memory and the PIO.
 *
 * ch:    channel number
 * from:  source address
 * to:    destination address
 * words: number of 32 bit words
 * ctrl:  which address increments, and which signal controls the speed
 */
static void dma_start(int ch, uintptr_t from, uintptr_t to, uint32_t words,
                      uint32_t ctrl)
{
    DMA_READ_ADDR(ch) = from;
    DMA_WRITE_ADDR(ch) = to;
    DMA_TRANS_COUNT(ch) = words;
    DMA_CTRL_TRIG(ch) = ctrl | DMA_CTRL_CHAIN(ch) | DMA_CTRL_BSWAP |
                        DMA_CTRL_SIZE_32 | DMA_CTRL_EN;
}

/*
 * Sends data to the radio chip, and optionally receives data.
 *
 * 1. Select the chip.
 * 2. Prepare the PIO: X and Y are the numbers of bits.
 * 3. Start the DMA and the PIO. Wait until the transfer is complete.
 * 4. Release the data line and deselect the chip.
 *
 * tx, tx_length: data to send. If tx is NULL, send the first tx_length bytes
 *                of rx.
 * rx, rx_length: destination, or NULL to only send. The received data starts
 *                at rx + tx_length. The bytes before it are set to 0.
 * All sizes must be multiples of 4.
 * Returns 0.
 */
int cyw43_spi_transfer(cyw43_int_t *self, const uint8_t *tx, size_t tx_length,
                       uint8_t *rx, size_t rx_length)
{
    (void)self;
    const int wrap = rx ? WRAP_WRITE_READ : WRAP_WRITE;
    if (!tx)
        tx = rx;

    gpio_put(GPIO_RADIO_CS, 0);

    PIO_CTRL(PIO0_BASE) = 0;
    PIO_SM_EXECCTRL(PIO0_BASE) = PIO_EXECCTRL_WRAP(0, wrap);
    /* Each change of a FJOIN bit clears both FIFOs. (FJOIN joins the two FIFOs
     * to one long FIFO.) */
    PIO_SM_SHIFTCTRL(PIO0_BASE) = SHIFTCTRL | PIO_SHIFTCTRL_FJOIN_RX;
    PIO_SM_SHIFTCTRL(PIO0_BASE) = SHIFTCTRL;
    pio_exec(PIO_OP_SET_PINS(0));
    pio_exec(PIO_OP_SET_PINDIRS(1));
    PIO_CTRL(PIO0_BASE) = PIO_CTRL_SM0_RESTART | PIO_CTRL_SM0_CLKDIV_RST;

    PIO_TXF(PIO0_BASE, 0) = tx_length * 8 - 1;
    pio_exec(PIO_OP_OUT_X_32);
    PIO_TXF(PIO0_BASE, 0) = rx ? (rx_length - tx_length) * 8 - 1 : 0;
    pio_exec(PIO_OP_OUT_Y_32);
    pio_exec(PIO_OP_JMP(0));

    dma_start(DMA_CH_RADIO_TX, (uintptr_t)tx, (uintptr_t)&PIO_TXF(PIO0_BASE, 0),
              tx_length / 4, DMA_CTRL_TREQ(DREQ_PIO0_TX0) | DMA_CTRL_INCR_READ);
    if (rx)
        dma_start(DMA_CH_RADIO_RX, (uintptr_t)&PIO_RXF(PIO0_BASE, 0),
                  (uintptr_t)rx + tx_length, (rx_length - tx_length) / 4,
                  DMA_CTRL_TREQ(DREQ_PIO0_RX0) | DMA_CTRL_INCR_WRITE);

    PIO_CTRL(PIO0_BASE) = PIO_CTRL_SM0_EN;
    while (DMA_CTRL_TRIG(DMA_CH_RADIO_TX) & DMA_CTRL_BUSY);

    if (rx)
    {
        while (DMA_CTRL_TRIG(DMA_CH_RADIO_RX) & DMA_CTRL_BUSY);
        asm volatile("dmb" ::: "memory");
        memset(rx, 0, tx_length);
    }
    else
    {
        PIO_FDEBUG(PIO0_BASE) = PIO_FDEBUG_TXSTALL0;
        while (!(PIO_FDEBUG(PIO0_BASE) & PIO_FDEBUG_TXSTALL0));
    }

    PIO_CTRL(PIO0_BASE) = 0;
    pio_exec(PIO_OP_SET_PINDIRS(0));
    gpio_put(GPIO_RADIO_CS, 1);

    /* The chip needs some time before it uses the data line as an interrupt
     * line again */
    udelay(1);
    return 0;
}

/*
 * Builds the command word at the start of each transfer.
 *
 * write: true for a write
 * fn:    part of the chip: bus, backplane or WLAN
 * addr:  address in this part
 * size:  in bytes
 */
static uint32_t make_cmd(bool write, uint32_t fn, uint32_t addr, uint32_t size)
{
    return (uint32_t)write << 31 | 1u << 30 | fn << 28 |
           (addr & 0x1ffff) << 11 | size;
}

/* Read and write a register right after power-up. The chip then uses 16 bit
 * words. The driver later switches the chip to 32 bit words. */
uint32_t read_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg)
{
    uint32_t buf[2] = { swap_odd_even32(make_cmd(false, fn, reg, 4)), 0 };
    cyw43_spi_transfer(self, NULL, 4, (uint8_t *)buf, 8);
    return swap_odd_even32(buf[1]);
}

int write_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val)
{
    uint32_t buf[2] = { swap_odd_even32(make_cmd(true, fn, reg, 4)),
                        swap_odd_even32(val) };
    return cyw43_spi_transfer(self, (uint8_t *)buf, 8, NULL, 0);
}

static uint32_t read_reg(cyw43_int_t *self, uint32_t fn, uint32_t reg, int size)
{
    /* The backplane is the internal bus of the radio chip. It is slow, so the
     * chip sends some padding before the answer. */
    uint32_t buf[2 + CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4];
    int words = fn == BACKPLANE_FUNCTION ? ARRAYLEN(buf) : 2;

    buf[0] = make_cmd(false, fn, reg, size);
    cyw43_spi_transfer(self, NULL, 4, (uint8_t *)buf, words * 4);
    return buf[words - 1];
}

uint32_t cyw43_read_reg_u32(cyw43_int_t *self, uint32_t fn, uint32_t reg)
{
    return read_reg(self, fn, reg, 4);
}

int cyw43_read_reg_u16(cyw43_int_t *self, uint32_t fn, uint32_t reg)
{
    return read_reg(self, fn, reg, 2);
}

int cyw43_read_reg_u8(cyw43_int_t *self, uint32_t fn, uint32_t reg)
{
    return read_reg(self, fn, reg, 1);
}

static int write_reg(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val,
                     int size)
{
    uint32_t buf[2] = { make_cmd(true, fn, reg, size), val };
    return cyw43_spi_transfer(self, (uint8_t *)buf, 8, NULL, 0);
}

int cyw43_write_reg_u32(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val)
{
    return write_reg(self, fn, reg, val, 4);
}

int cyw43_write_reg_u16(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint16_t val)
{
    return write_reg(self, fn, reg, val, 2);
}

int cyw43_write_reg_u8(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val)
{
    return write_reg(self, fn, reg, val, 1);
}

/*
 * Read or write a block of data. The size is rounded up to a multiple of 4.
 *
 * The data goes through self->spid_buf. The driver places self->spi_header
 * directly before this buffer. The header has space for the command and the
 * padding, so everything is one transfer.
 */
int cyw43_read_bytes(cyw43_int_t *self, uint32_t fn, uint32_t addr, size_t len,
                     uint8_t *buf)
{
    const int pad = CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4;
    uint32_t *start = &self->spi_header[fn == BACKPLANE_FUNCTION ? 0 : pad];

    *start = make_cmd(false, fn, addr, len);
    cyw43_spi_transfer(self, NULL, 4, (uint8_t *)start,
                       self->spid_buf - (uint8_t *)start + ALIGN_UP(len, 4));
    if (buf != self->spid_buf)
        memcpy(buf, self->spid_buf, len);
    return 0;
}

int cyw43_write_bytes(cyw43_int_t *self, uint32_t fn, uint32_t addr, size_t len,
                      const uint8_t *src)
{
    uint32_t *start = &self->spi_header[CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4];

    /* Wait until the chip can accept a packet */
    if (fn == WLAN_FUNCTION)
    {
        int tries = 1000;
        while (!(cyw43_read_reg_u32(self, BUS_FUNCTION, SPI_STATUS_REGISTER) &
                 STATUS_F2_RX_READY))
        {
            if (--tries == 0)
                return -CYW43_EIO;
        }
    }

    *start = make_cmd(true, fn, addr, len);
    if (src != self->spid_buf)
        memcpy(self->spid_buf, src, len);
    return cyw43_spi_transfer(self, (uint8_t *)start, 4 + ALIGN_UP(len, 4), NULL, 0);
}

/* Time, pins and memory */
uint32_t cyw43_hal_ticks_us(void)
{
    return usec_timer();
}

uint32_t cyw43_hal_ticks_ms(void)
{
    return bt_port_ms();
}

int cyw43_hal_pin_read(int pin)
{
    return gpio_get(pin);
}

void cyw43_hal_pin_set(int pin, bool level)
{
    gpio_put(pin, level);
}

void cyw43_delay_ms(uint32_t ms)
{
    sleep(ms * HZ / 1000 + 1);
}

void cyw43_delay_us(uint32_t us)
{
    udelay(us);
}

void cyw43_port_wait(void)
{
    yield();
}

/*
 * Memory for the driver. The driver only needs two buffers, while it loads the
 * Bluetooth firmware into the chip. When both buffers are free, the complete
 * heap is free again.
 */
static uint32_t heap[1024 / sizeof(uint32_t)] __attribute__((section(".psrambss")));
static size_t heap_used;
static int heap_blocks;

void *cyw43_malloc(size_t size)
{
    size = ALIGN_UP(size, sizeof(uint32_t));
    if (heap_used + size > sizeof(heap))
        return NULL;
    void *p = (char *)heap + heap_used;
    heap_used += size;
    ++heap_blocks;
    return p;
}

void cyw43_free(void *p)
{
    if (p && --heap_blocks == 0)
        heap_used = 0;
}

void cyw43_hal_get_mac(int idx, uint8_t buf[6])
{
    (void)idx;
    memcpy(buf, cyw43_state.mac, 6);
}

/* The MAC address for a chip that has no address of its own */
void cyw43_hal_generate_laa_mac(int idx, uint8_t buf[6])
{
    static const uint8_t address[6] = { 0x02, 0x50, 0x69, 0x63, 0x6f, 0x01 };
    (void)idx;
    memcpy(buf, address, 6);
}

/* The driver calls these functions for Wi-Fi. The player does not use
 * Wi-Fi. */
void cyw43_cb_tcpip_init(cyw43_t *self, int itf) { (void)self; (void)itf; }
void cyw43_cb_tcpip_deinit(cyw43_t *self, int itf) { (void)self; (void)itf; }
void cyw43_cb_tcpip_set_link_up(cyw43_t *self, int itf) { (void)self; (void)itf; }
void cyw43_cb_tcpip_set_link_down(cyw43_t *self, int itf) { (void)self; (void)itf; }
void cyw43_cb_process_ethernet(void *cb_data, int itf, size_t len, const uint8_t *buf)
{
    (void)cb_data; (void)itf; (void)len; (void)buf;
}
int cyw43_tcpip_link_status(cyw43_t *self, int itf)
{
    (void)self; (void)itf;
    return 0;
}
