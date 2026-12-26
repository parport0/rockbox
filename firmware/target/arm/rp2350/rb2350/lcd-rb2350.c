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
#include "lcd.h"
#include "nvic-arm.h"
#include "dma-rp2350.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "backlight-target.h"
#include "lcd-target.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"

/*
 * Display driver, the part that works for any SPI display: the SPI bus, the
 * DMA transfer and the functions that Rockbox calls. The commands for the
 * SSD1351 are in ssd1351-rb2350.c. lcd-target.h is the interface between
 * the two files.
 */

#define SPI             SPI0_BASE

/* SPI clock = CPU_FREQ / SPI_CPSR_VAL / (SPI_SCR_VAL + 1) */
#define SPI_CPSR_VAL    2
#define SPI_SCR_VAL     ((CPU_FREQ - 1) / SPI_CPSR_VAL / LCD_SPI_FREQ)

static struct mutex lcd_mutex;      /* protects the bus and display_on */
static struct semaphore dma_done;
static bool display_on;

/*
 * Sets the size of an SPI word: 8 bits for commands and their arguments,
 * 16 bits for pixels.
 *
 * The display expects the high byte of a pixel first. A 16 bit SPI word is
 * sent in this order.
 */
static void spi_set_bits(int bits)
{
    SPI_CR1(SPI) = 0;
    SPI_CR0(SPI) = SPI_CR0_SCR(SPI_SCR_VAL) | SPI_CR0_DSS(bits);
    SPI_CR1(SPI) = SPI_CR1_SSE;
}

/* Waits until the SPI has sent everything. The SPI also receives while it
 * sends. The display sends no data, so discard the received words. */
static void spi_flush(void)
{
    while (SPI_SR(SPI) & SPI_SR_BSY);

    while (SPI_SR(SPI) & SPI_SR_RNE)
        (void)SPI_DR(SPI);
    SPI_ICR(SPI) = SPI_ICR_RORIC;
}

void lcd_command(uint8_t cmd, const uint8_t *data, int count)
{
    gpio_put(GPIO_LCD_DC, 0);
    gpio_put(GPIO_LCD_CS, 0);
    SPI_DR(SPI) = cmd;
    spi_flush();

    gpio_put(GPIO_LCD_DC, 1);
    for (int i = 0; i < count; ++i)
        SPI_DR(SPI) = data[i];  /* at most 8 words, the size of the FIFO */
    spi_flush();

    gpio_put(GPIO_LCD_CS, 1);
}

/*
 * Checks if the caller can wait while other threads run. The panic screen
 * cannot do this. Its code runs with interrupts masked, or in an interrupt
 * handler.
 */
static bool can_block(void)
{
    return irq_enabled() && is_thread_context();
}

/*
 * Sends rows of the framebuffer to the display with the DMA. If the caller can
 * wait, other threads run during the transfer.
 *
 * The caller must hold lcd_mutex. The panic screen is the only exception.
 *
 * y, height: the rows
 */
static void send_rows(int y, int height)
{
    lcd_panel_start_write(y, height);

    bool block = can_block();

    spi_set_bits(16);
    gpio_put(GPIO_LCD_CS, 0);

    DMA_READ_ADDR(DMA_CH_LCD) = (uintptr_t)FBADDR(0, y);
    DMA_WRITE_ADDR(DMA_CH_LCD) = (uintptr_t)&SPI_DR(SPI);
    DMA_TRANS_COUNT(DMA_CH_LCD) = LCD_WIDTH * height;
    DMA_CTRL_TRIG(DMA_CH_LCD) = DMA_CTRL_TREQ(DREQ_SPI0_TX) |
                                DMA_CTRL_CHAIN(DMA_CH_LCD) |
                                DMA_CTRL_INCR_READ | DMA_CTRL_SIZE_16 |
                                DMA_CTRL_EN;

    if (block)
        semaphore_wait(&dma_done, TIMEOUT_BLOCK);
    else
        while (DMA_CTRL_TRIG(DMA_CH_LCD) & DMA_CTRL_BUSY);

    spi_flush();
    gpio_put(GPIO_LCD_CS, 1);
    spi_set_bits(8);
}

void dma1_irq_handler(void)
{
    DMA_INTS(DMA_IRQ_LCD) = 1u << DMA_CH_LCD;
    semaphore_release(&dma_done);
}

void lcd_locked_command(uint8_t cmd, const uint8_t *data, int count)
{
    const bool block = can_block();

    if (block)
        mutex_lock(&lcd_mutex);
    lcd_command(cmd, data, count);
    if (block)
        mutex_unlock(&lcd_mutex);
}

/* Sets up the SPI, the DMA and the display. Then switches the display on. */
void lcd_init_device(void)
{
    mutex_init(&lcd_mutex);
    semaphore_init(&dma_done, 1, 0);

    rp2350_reset_block(RESET_SPI0);
    SPI_CPSR(SPI) = SPI_CPSR_VAL;
    SPI_DMACR(SPI) = SPI_DMACR_TX;
    spi_set_bits(8);

    gpio_init_output(GPIO_LCD_CS, 1, PAD_DRIVE_4MA);
    gpio_init_output(GPIO_LCD_DC, 1, PAD_DRIVE_4MA);
    gpio_set_function(GPIO_LCD_SCK, GPIO_FUNC_SPI, PAD_DRIVE_4MA);
    gpio_set_function(GPIO_LCD_MOSI, GPIO_FUNC_SPI, PAD_DRIVE_4MA);

    DMA_INTE(DMA_IRQ_LCD) = 1u << DMA_CH_LCD;
    nvic_enable_irq(NVIC_IRQN_DMA_1);

    lcd_panel_init();

    /* After a reset of the RP2350, the display memory still contains the old
     * picture. Overwrite it before the display goes on. */
    send_rows(0, LCD_HEIGHT);
    lcd_panel_show();
    display_on = true;
}

bool lcd_active(void)
{
    return display_on;
}

/*
 * Switches the display on or off.
 *
 * The driver sends nothing to the display while it is off. So this function
 * sends the full framebuffer before it switches the display on.
 */
void lcd_enable(bool enable)
{
    if (enable == display_on)
        return;

    usb_console_printf("display %s", enable ? "on" : "off");

    mutex_lock(&lcd_mutex);
    if (enable)
    {
        send_rows(0, LCD_HEIGHT);
        lcd_panel_show();
    }
    else
    {
        lcd_panel_sleep();
    }
    display_on = enable;
    mutex_unlock(&lcd_mutex);

    if (enable)
        send_event(LCD_EVENT_ACTIVATION, NULL);
}

void lcd_shutdown(void)
{
    lcd_enable(false);
}

/*
 * Updates the rows y to y + height - 1. Always sends full rows and ignores x
 * and width, because full rows need only one DMA transfer.
 *
 * Does nothing while the display is off. The panic screen is an exception: it
 * switches the display on.
 */
void lcd_update_rect(int x, int y, int width, int height)
{
    (void)x;
    (void)width;

    if (y < 0)
    {
        height += y;
        y = 0;
    }
    if (height > LCD_HEIGHT - y)
        height = LCD_HEIGHT - y;
    if (height <= 0)
        return;

    if (can_block())
    {
        if (!display_on)
            return;
        mutex_lock(&lcd_mutex);
        send_rows(y, height);
        mutex_unlock(&lcd_mutex);
        boot_guard_progress();
    }
    else
    {
        /* This is the panic screen. The panic can come in the middle of a
         * transfer, so stop that transfer first. */
        dma_abort(1u << DMA_CH_LCD);
        spi_flush();
        gpio_put(GPIO_LCD_CS, 1);
        spi_set_bits(8);
        send_rows(y, height);

        if (!display_on)
            lcd_panel_show();
        display_on = true;
        backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
        backlight_hw_on();
    }
}

void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}
