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
#include "backlight.h"
#include "backlight-target.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "lcd-target.h"

/*
 * Commands for the display, a Waveshare 1.5 inch RGB OLED module. It has
 * 128x128 pixels and an SSD1351 controller. "Data sheet" in this file means
 * the SSD1351 data sheet.
 *
 * Each pixel of an OLED makes its own light, so the display has no backlight.
 * The backlight functions of Rockbox work like this here:
 * - Brightness sets the current of all pixels.
 * - "Backlight off" puts the display into sleep mode. This also prevents
 *   burn-in.
 */

/* Command bytes, data sheet, section 9 */
#define SSD1351_SETCOLUMN       0x15
#define SSD1351_WRITERAM        0x5c
#define SSD1351_SETROW          0x75
#define SSD1351_SETREMAP        0xa0
#define SSD1351_STARTLINE       0xa1
#define SSD1351_OFFSET          0xa2
#define SSD1351_NORMALDISPLAY   0xa6
#define SSD1351_FUNCTION        0xab
#define SSD1351_SLEEP           0xae
#define SSD1351_WAKE            0xaf
#define SSD1351_PRECHARGE       0xb1
#define SSD1351_ENHANCE         0xb2
#define SSD1351_CLOCKDIV        0xb3
#define SSD1351_SETVSL          0xb4
#define SSD1351_PRECHARGE2      0xb6
#define SSD1351_PRECHARGELEVEL  0xbb
#define SSD1351_VCOMH           0xbe
#define SSD1351_CONTRAST        0xc1
#define SSD1351_MASTERCONTRAST  0xc7
#define SSD1351_MUXRATIO        0xca
#define SSD1351_LOCK            0xfd

/*
 * Bits for SSD1351_SETREMAP (data sheet, section 10.1.5). They select how the
 * display shows its memory.
 *
 * The module is mounted with a rotation of 90 degrees counterclockwise. These
 * bits rotate the picture back:
 * - REMAP_VERTICAL: a line of the framebuffer fills a column of the display.
 * - REMAP_COLUMNS: reverses the order of the columns.
 *
 * As a result, a row of the framebuffer is a column for the display. See
 * lcd_panel_start_write().
 */
#define REMAP_VERTICAL      0x01
#define REMAP_COLUMNS       0x02
#define REMAP_BGR           0x04    /* the red pixels are on segment C */
#define REMAP_COM_REVERSED  0x10
#define REMAP_COM_SPLIT     0x20
#define REMAP_65K_COLORS    0x40

/* The display accepts commands 300 ms after power-up (data sheet,
 * section 8.9) */
#define POWER_UP_TICKS      MS_TO_TICKS(300)

struct command
{
    uint8_t cmd;
    uint8_t count;
    uint8_t data[3];
};

/* Settings of the display. The values are from the example code of Waveshare,
 * except CLOCKDIV, PRECHARGE and PRECHARGE2. */
static const struct command init_commands[] =
{
    { SSD1351_LOCK,           1, { 0x12 } },    /* unlock the commands */
    { SSD1351_LOCK,           1, { 0xb1 } },    /* unlock protected commands */
    { SSD1351_SLEEP,          0, { 0 } },
    /* Clock divider 1 (data sheet, section 10.1.13). The refresh rate is then
     * about 150 Hz. The example code uses divider 2, and the display flickers
     * visibly.
     *
     * PRECHARGE and PRECHARGE2 count these clock cycles. The clock is twice as
     * fast as in the example code, so the two values are doubled. */
    { SSD1351_CLOCKDIV,       1, { 0xf0 } },
    { SSD1351_MUXRATIO,       1, { LCD_HEIGHT - 1 } },
    { SSD1351_SETREMAP,       1, { REMAP_65K_COLORS | REMAP_COM_SPLIT |
                                   REMAP_COM_REVERSED | REMAP_BGR |
                                   REMAP_COLUMNS | REMAP_VERTICAL } },
    { SSD1351_STARTLINE,      1, { 0 } },
    { SSD1351_OFFSET,         1, { 0 } },       /* a reset does not clear it */
    { SSD1351_FUNCTION,       1, { 0x01 } },    /* SPI, internal supply */
    { SSD1351_SETVSL,         3, { 0xa0, 0xb5, 0x55 } },
    { SSD1351_CONTRAST,       3, { 0xc8, 0x80, 0xc0 } },
    { SSD1351_MASTERCONTRAST, 1, { DEFAULT_BRIGHTNESS_SETTING - 1 } },
    { SSD1351_PRECHARGE,      1, { 0x64 } },
    { SSD1351_ENHANCE,        3, { 0xa4, 0x00, 0x00 } },
    { SSD1351_PRECHARGELEVEL, 1, { 0x17 } },
    { SSD1351_PRECHARGE2,     1, { 0x02 } },
    { SSD1351_VCOMH,          1, { 0x05 } },
    { SSD1351_NORMALDISPLAY,  0, { 0 } },
};

void lcd_panel_init(void)
{
    gpio_init_output(GPIO_LCD_RESET, 0, PAD_DRIVE_4MA);
    sleep(MS_TO_TICKS(10));
    gpio_put(GPIO_LCD_RESET, 1);
    while (TIME_BEFORE(current_tick, POWER_UP_TICKS))
        sleep(1);

    for (unsigned int i = 0; i < ARRAYLEN(init_commands); ++i)
        lcd_command(init_commands[i].cmd, init_commands[i].data,
                    init_commands[i].count);
}

void lcd_panel_start_write(int y, int height)
{
    /* A row of the framebuffer is a column of the display, see
     * REMAP_VERTICAL */
    const uint8_t columns[] = { y, y + height - 1 };
    const uint8_t rows[] = { 0, LCD_WIDTH - 1 };

    lcd_command(SSD1351_SETCOLUMN, columns, sizeof(columns));
    lcd_command(SSD1351_SETROW, rows, sizeof(rows));
    lcd_command(SSD1351_WRITERAM, NULL, 0);
}

void lcd_panel_show(void)
{
    lcd_command(SSD1351_WAKE, NULL, 0);
}

void lcd_panel_sleep(void)
{
    lcd_command(SSD1351_SLEEP, NULL, 0);
}

bool backlight_hw_init(void)
{
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
    backlight_hw_on();
    return true;
}

void backlight_hw_on(void)
{
    lcd_enable(true);
}

void backlight_hw_off(void)
{
    lcd_enable(false);
}

void backlight_hw_brightness(int brightness)
{
    const uint8_t level = brightness - 1;
    lcd_locked_command(SSD1351_MASTERCONTRAST, &level, 1);
}
