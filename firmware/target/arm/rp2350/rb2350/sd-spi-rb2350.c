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
#include "nvic-arm.h"
#include "dma-rp2350.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "sd-bus-rb2350.h"
#include <string.h>

/*
 * SD card driver for SPI mode. sd-4bit-rb2350.c is the alternative for SD
 * bus mode.
 *
 * "SD specification" in the comments means the "SD Specifications Part 1,
 * Physical Layer Simplified Specification". It is free on sdcard.org. The
 * section numbers are from version 6.00. SPI mode is in chapter 7.
 *
 * SPI always sends and receives at the same time. To receive a byte, the
 * player sends 0xff. While the card has nothing to send, the player receives
 * 0xff.
 *
 * The CPU moves commands, responses and CRCs. The DMA moves the data blocks.
 *
 * Read, see sd_bus_read():
 * 1. Send CMD17 (one block) or CMD18 (several blocks). Receive the response.
 * 2. For each block: wait for the start token, receive the data and the CRC.
 * 3. After CMD18: send CMD12 to stop.
 *
 * Write, see sd_bus_write():
 * 1. Send CMD24 (one block) or CMD25 (several blocks). Receive the response.
 * 2. For each block: send the start token, the data and the CRC. Receive the
 *    data response. Wait while the card is busy.
 * 3. After CMD25: send the stop token.
 * 4. Send CMD13 to read the card status. Some write errors are only visible
 *    there.
 */

#define SPI             SPI1_BASE

/* In SPI mode the lines of the card have other functions and other names */
#define GPIO_SD_MOSI    GPIO_SD_CMD
#define GPIO_SD_MISO    GPIO_SD_D0
#define GPIO_SD_CS      GPIO_SD_D3

/* Tokens before and after data blocks, SD specification, section 7.3.3.2 */
#define TOKEN_START         0xfe    /* start of a block: CMD17, CMD18, CMD24 */
#define TOKEN_START_MULTI   0xfc    /* start of a block: CMD25 */
#define TOKEN_STOP_MULTI    0xfd    /* end of a CMD25 write */

/* Bits of R1, the first byte of each response. SD specification,
 * section 7.3.2.1. */
#define R1_IDLE         0x01        /* initialization is not complete */
#define R1_ILLEGAL      0x04        /* the card does not know the command */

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

static struct semaphore dma_done;

/* What the DMA sends during a read. Not const, because const data is in flash.
 * The DMA would wait for the flash, and the RX FIFO could overflow. */
static uint8_t dma_ones = 0xff;

static const uint16_t crc16_nibble[16] =
{
    0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50a5, 0x60c6, 0x70e7,
    0x8108, 0x9129, 0xa14a, 0xb16b, 0xc18c, 0xd1ad, 0xe1ce, 0xf1ef
};

/* Calculates the CRC16 of a data block. SD specification, section 4.5. */
static uint16_t crc16(const uint8_t *data, size_t count)
{
    uint32_t crc = 0;
    while (count--)
    {
        crc ^= *data++ << 8;
        crc = ((crc << 4) & 0xffff) ^ crc16_nibble[crc >> 12];
        crc = ((crc << 4) & 0xffff) ^ crc16_nibble[crc >> 12];
    }
    return crc;
}

/*
 * Calculates the last byte of a command: CRC7 (7 bits) and the end bit (always
 * 1). SD specification, section 4.5.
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

/* Sets the SPI clock: system clock / prescaler / (scr + 1) */
static void spi_set_speed(int prescaler, int scr)
{
    SPI_CR1(SPI) = 0;
    SPI_CPSR(SPI) = prescaler;
    SPI_CR0(SPI) = SPI_CR0_SCR(scr) | SPI_CR0_DSS(8);
    SPI_CR1(SPI) = SPI_CR1_SSE;
}

/* Sends a byte. Returns the byte that was received at the same time. */
static uint8_t spi_byte(uint8_t out)
{
    SPI_DR(SPI) = out;
    while (!(SPI_SR(SPI) & SPI_SR_RNE));
    return SPI_DR(SPI);
}

/*
 * Moves a data block with the DMA. Other threads can run during the transfer.
 *
 * Read: two DMA channels. One sends 0xff, the other stores the received bytes.
 * The transfer is complete when the last byte is stored.
 *
 * Write: only one DMA channel, which sends the data. The received bytes have no
 * meaning, so the RX FIFO can overflow. Rejected alternative: a second channel
 * that empties the RX FIFO. While the PSRAM is busy, the DMA can be late by
 * more than the 8 bytes of the FIFO. A byte is then lost, and the second
 * channel waits for it forever.
 *
 * tx:    data to send, or NULL for a read
 * rx:    destination of a read, not used for a write
 * count: number of bytes
 * Returns false if the transfer is not complete after 1 second.
 */
static bool spi_dma(const uint8_t *tx, uint8_t *rx, size_t count)
{
    const uint32_t common = DMA_CTRL_SIZE_8 | DMA_CTRL_EN;
    const uint32_t channels = (1u << DMA_CH_SD_RX) | (1u << DMA_CH_SD_TX);

    /* Both channels set their interrupt flag at the end. Enable only the
     * interrupt of the channel that ends the transfer. */
    DMA_INTS(DMA_IRQ_SD) = channels;
    DMA_INTE(DMA_IRQ_SD) = 1u << (tx ? DMA_CH_SD_TX : DMA_CH_SD_RX);

    if (!tx)
    {
        DMA_READ_ADDR(DMA_CH_SD_RX) = (uintptr_t)&SPI_DR(SPI);
        DMA_WRITE_ADDR(DMA_CH_SD_RX) = (uintptr_t)rx;
        DMA_TRANS_COUNT(DMA_CH_SD_RX) = count;
        DMA_CTRL_TRIG(DMA_CH_SD_RX) = common | DMA_CTRL_TREQ(DREQ_SPI1_RX) |
                                      DMA_CTRL_CHAIN(DMA_CH_SD_RX) |
                                      DMA_CTRL_INCR_WRITE;
    }

    DMA_READ_ADDR(DMA_CH_SD_TX) = (uintptr_t)(tx ? tx : &dma_ones);
    DMA_WRITE_ADDR(DMA_CH_SD_TX) = (uintptr_t)&SPI_DR(SPI);
    DMA_TRANS_COUNT(DMA_CH_SD_TX) = count;
    DMA_CTRL_TRIG(DMA_CH_SD_TX) = common | DMA_CTRL_TREQ(DREQ_SPI1_TX) |
                                  DMA_CTRL_CHAIN(DMA_CH_SD_TX) |
                                  (tx ? DMA_CTRL_INCR_READ : 0);

    const bool done = semaphore_wait(&dma_done, HZ) == OBJ_WAIT_SUCCEEDED;
    if (!done)
    {
        dma_abort(channels);
        semaphore_wait(&dma_done, TIMEOUT_NOBLOCK);
    }

    if (tx || !done)
    {
        /* The DMA is done, but the last bytes are still in the TX FIFO. Wait
         * until they are sent, then remove the received bytes. */
        while (SPI_SR(SPI) & SPI_SR_BSY);
        while (SPI_SR(SPI) & SPI_SR_RNE)
            (void)SPI_DR(SPI);
        SPI_ICR(SPI) = SPI_ICR_RORIC;
    }
    return done;
}

void dma2_irq_handler(void)
{
    DMA_INTS(DMA_IRQ_SD) = (1u << DMA_CH_SD_RX) | (1u << DMA_CH_SD_TX);
    semaphore_release(&dma_done);
}

/*
 * Receives bytes until the card is ready or sends something. Other threads can
 * run if the wait takes longer than 200 us.
 *
 * busy:    true: wait for 0xff, which means that the card is not busy. false:
 *          wait for any other byte, for example a start token.
 * timeout: in ticks
 * Returns the byte that ended the wait, or -1 after the timeout.
 */
static int wait_byte(bool busy, long timeout)
{
    long end = current_tick + timeout;
    uint32_t start = usec_timer();

    do
    {
        uint8_t byte = spi_byte(0xff);
        if ((byte == 0xff) == busy)
            return byte;

        /* A thread switch takes longer than most waits, so do not yield at
         * first */
        if (usec_timer() - start > 200)
            yield();
    }
    while (TIME_BEFORE(current_tick, end));

    return -1;
}

/* Ends a command: sets CS (chip select) high */
static void deselect(void)
{
    /* The card releases its output (MISO) only after 8 more clocks */
    gpio_put(GPIO_SD_CS, 1);
    spi_byte(0xff);
}

/*
 * Sends a command and receives the first byte of the response.
 *
 * 1. Set CS low and wait until the card is not busy.
 * 2. Send 6 bytes: command number, argument (4 bytes), CRC7.
 * 3. Receive bytes until the response R1 arrives, at most 10 bytes.
 *
 * CS stays low, because more bytes of the response or data can follow. The
 * caller must call deselect() at the end.
 *
 * cmd: command number, SD_* in sdmmc.h
 * arg: argument of the command, 32 bits
 * Returns R1 (0 = no error), -1 (the card is busy) or -2 (no response).
 */
static int send_command(int cmd, uint32_t arg)
{
    gpio_put(GPIO_SD_CS, 0);
    if (cmd != SD_GO_IDLE_STATE && cmd != SD_STOP_TRANSMISSION &&
        wait_byte(true, WRITE_TIMEOUT) < 0)
        return -1;

    uint8_t frame[6] = { 0x40 | cmd, arg >> 24, arg >> 16, arg >> 8, arg };
    frame[5] = crc7(frame, 5);
    for (int i = 0; i < 6; ++i)
        spi_byte(frame[i]);

    if (cmd == SD_STOP_TRANSMISSION)
        spi_byte(0xff);     /* The first byte after CMD12 is not valid */

    for (int i = 0; i < 10; ++i)
    {
        uint8_t r1 = spi_byte(0xff);
        /* Bit 7 of R1 is always 0 */
        if (!(r1 & 0x80))
            return r1;
    }
    return -2;
}

/*
 * Sends an application command (ACMD): first CMD55 (APP_CMD), then the command
 * itself.
 *
 * Returns the same as send_command(), or -3 if CMD55 failed.
 */
static int send_app_command(int cmd, uint32_t arg)
{
    int r1 = send_command(SD_APP_CMD, 0);
    if (r1 < 0 || (r1 & ~R1_IDLE))
        return r1 < 0 ? r1 : -3;
    deselect();
    return send_command(cmd, arg);
}

static uint32_t read_u32(void)
{
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i)
        value = (value << 8) | spi_byte(0xff);
    return value;
}

/*
 * Receives one data block: start token, data, CRC16.
 *
 * buf:  destination
 * size: number of data bytes
 * Returns 0, -10 (timeout), -11 (the DMA did not complete) or -12 (wrong CRC).
 */
static int read_data(uint8_t *buf, size_t size)
{
    if (wait_byte(false, READ_TIMEOUT) != TOKEN_START)
        return -10;
    if (!spi_dma(NULL, buf, size))
        return -11;

    uint16_t crc = spi_byte(0xff) << 8;
    crc |= spi_byte(0xff);
    return crc == crc16(buf, size) ? 0 : -12;
}

/*
 * Reads a register of the card. The card sends it like a data block.
 *
 * cmd: SD_SEND_CSD or SD_SEND_CID
 * out: gets the register, 16 bytes, high byte first
 * Returns 0 or a negative error code.
 */
static int read_register(int cmd, uint32_t out[4])
{
    uint8_t raw[16];
    int rc = send_command(cmd, 0);
    if (rc != 0)
        return -20;
    rc = read_data(raw, sizeof(raw));
    deselect();
    if (rc == 0)
    {
        for (int i = 0; i < 4; ++i)
            out[i] = (uint32_t)raw[i*4] << 24 | raw[i*4+1] << 16 |
                     raw[i*4+2] << 8 | raw[i*4+3];
    }
    return rc;
}

/*
 * Initializes the card. The order is from the SD specification, section 7.2.1.
 * ACMDn is an application command, see send_app_command().
 *
 * 1. At least 74 clocks at 400 kHz or less, with CS high
 * 2. CMD0 (GO_IDLE_STATE) with CS low: reset the card and select SPI mode
 * 3. CMD8 (SEND_IF_COND): find out if the card has version 2.00 or later
 * 4. CMD59 (CRC_ON_OFF): let the card check the CRCs. In SPI mode this is off
 *    after a reset.
 * 5. ACMD41 (SD_SEND_OP_COND): start the initialization, repeat until complete
 * 6. CMD58 (READ_OCR): find out if addresses are block numbers or byte offsets
 * 7. CMD16 (SET_BLOCKLEN): set the block length to 512 bytes. Only SDSC cards
 *    need this.
 * 8. Set a fast clock
 * 9. CMD9 (SEND_CSD): read the CSD register (card size and properties)
 * 10. CMD10 (SEND_CID): read the CID register (card identification)
 *
 * card: gets the registers CID, CSD and OCR, and the card size
 * Returns 0 or a negative error code. Each step has its own code.
 */
static int card_init_steps(tCardInfo *card)
{
    int r1;

    /* 147.4 MHz / 24 / (15 + 1) = 384 kHz. 16 bytes * 8 = 128 clocks. */
    spi_set_speed(24, 15);
    gpio_put(GPIO_SD_CS, 1);
    for (int i = 0; i < 16; ++i)
        spi_byte(0xff);

    /* CMD0. If a transfer was interrupted, the card can still be sending
     * data and miss the command. So try up to 11 times, with 512 clocks in
     * between. */
    for (int i = 0; ; ++i)
    {
        r1 = send_command(SD_GO_IDLE_STATE, 0);
        deselect();
        if (r1 == R1_IDLE)
            break;
        if (i == 10)
            return -30;
        for (int j = 0; j < 64; ++j)
            spi_byte(0xff);
        sleep(1);
    }

    /* CMD8. 0x1aa: 1 = supply of 2.7 to 3.6 V, 0xaa = check pattern. The
     * card must send both back. Cards before version 2.00 answer "illegal
     * command". */
    r1 = send_command(SD_SEND_IF_COND, 0x1aa);
    if (r1 < 0)
        return -31;
    if (!(r1 & R1_ILLEGAL))
    {
        if ((read_u32() & 0xfff) != 0x1aa)
            return -32;
        card->sd2plus = 1;
    }
    deselect();

    send_command(59, 1);        /* CRC_ON_OFF */
    deselect();

    /* ACMD41. OCR_CCS tells the card that this driver supports SDHC and
     * SDXC. */
    long end = current_tick + INIT_TIMEOUT;
    while (1)
    {
        r1 = send_app_command(SD_APP_OP_COND, card->sd2plus ? OCR_CCS : 0);
        deselect();
        if (r1 == 0)
            break;
        if (r1 != R1_IDLE || TIME_AFTER(current_tick, end))
            return -33;
        sleep(1);
    }

    /* READ_OCR. If the card was in SD bus mode before, it can reject this
     * command as illegal until it loses power. */
    r1 = send_command(58, 0);
    if (r1 != 0)
        return -34;
    card->ocr = read_u32();
    deselect();

    if (!(card->ocr & OCR_CCS))
    {
        r1 = send_command(SD_SET_BLOCKLEN, SD_BLOCK_SIZE);
        deselect();
        if (r1 != 0)
            return -35;
    }

    /* 147.4 MHz / 2 / (3 + 1) = 18.4 MHz. The limit is 25 MHz. */
    spi_set_speed(2, 3);

    if (read_register(SD_SEND_CSD, card->csd) != 0)
        return -36;
    if (read_register(SD_SEND_CID, card->cid) != 0)
        return -37;
    sd_parse_csd(card);

    return 0;
}

int sd_bus_card_init(tCardInfo *card)
{
    int rc = card_init_steps(card);
    deselect();
    return rc;
}

int sd_bus_read(uint32_t addr, int count, uint8_t *buf)
{
    if (send_command(count > 1 ? SD_READ_MULTIPLE_BLOCK
                               : SD_READ_SINGLE_BLOCK, addr) != 0)
    {
        deselect();
        return -40;
    }

    int rc = 0;
    for (int i = 0; i < count && rc == 0; ++i)
        rc = read_data(buf + i * SD_BLOCK_SIZE, SD_BLOCK_SIZE);

    if (count > 1)
    {
        send_command(SD_STOP_TRANSMISSION, 0);
        if (wait_byte(true, READ_TIMEOUT) < 0 && rc == 0)
            rc = -41;
    }
    deselect();
    return rc;
}

int sd_bus_write(uint32_t addr, int count, const uint8_t *buf)
{
    if (send_command(count > 1 ? SD_WRITE_MULTIPLE_BLOCK
                               : SD_WRITE_BLOCK, addr) != 0)
    {
        deselect();
        return -50;
    }

    int rc = 0;
    spi_byte(0xff);
    for (int i = 0; i < count && rc == 0; ++i)
    {
        const uint8_t *data = buf + i * SD_BLOCK_SIZE;
        uint16_t crc = crc16(data, SD_BLOCK_SIZE);

        spi_byte(count > 1 ? TOKEN_START_MULTI : TOKEN_START);
        if (!spi_dma(data, NULL, SD_BLOCK_SIZE))
            rc = -51;
        spi_byte(crc >> 8);
        spi_byte(crc);

        /* Data response, SD specification, section 7.3.3.1.
         * 0x05 = accepted. */
        if (rc == 0 && (spi_byte(0xff) & 0x1f) != 0x05)
            rc = -52;
        if (wait_byte(true, WRITE_TIMEOUT) < 0 && rc == 0)
            rc = -53;
    }

    if (count > 1)
    {
        spi_byte(TOKEN_STOP_MULTI);
        spi_byte(0xff);
        if (wait_byte(true, WRITE_TIMEOUT) < 0 && rc == 0)
            rc = -54;
    }

    /* CMD13: read the card status. If the card could not store the last block,
     * no other response shows this error. */
    if (rc == 0)
    {
        deselect();

        if (send_command(SD_SEND_STATUS, 0) != 0 || spi_byte(0xff) != 0)
            rc = -55;
    }
    deselect();
    return rc;
}

void sd_bus_init(void)
{
    semaphore_init(&dma_done, 1, 0);

    rp2350_reset_block(RESET_SPI1);
    SPI_DMACR(SPI) = SPI_DMACR_RX | SPI_DMACR_TX;
    spi_set_speed(24, 15);

    /* SPI mode does not use D1 and D2, but they need a pull-up resistor too.
     * Without pull-up resistors, some cards leave SPI mode. */
    gpio_init_output(GPIO_SD_CS, 1, PAD_DRIVE_4MA);
    gpio_init_input(GPIO_SD_D1, PAD_PUE);
    gpio_init_input(GPIO_SD_D2, PAD_PUE);
    gpio_set_function(GPIO_SD_SCK, GPIO_FUNC_SPI, PAD_DRIVE_8MA);
    gpio_set_function(GPIO_SD_MOSI, GPIO_FUNC_SPI, PAD_DRIVE_4MA | PAD_PUE);
    gpio_set_function(GPIO_SD_MISO, GPIO_FUNC_SPI, PAD_IE | PAD_SCHMITT | PAD_PUE);
}
