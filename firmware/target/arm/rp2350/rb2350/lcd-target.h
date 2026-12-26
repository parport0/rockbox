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
#ifndef __RB2350_LCD_TARGET_H__
#define __RB2350_LCD_TARGET_H__

#include <stdint.h>

/*
 * The display driver has two parts:
 * - lcd-rb2350.c: the SPI bus, the DMA and the functions that Rockbox
 *   calls.
 * - ssd1351-rb2350.c: the commands of the SSD1351.
 *
 * To use another display, replace the second file. The new file must contain
 * the lcd_panel_*() functions below.
 */

/*
 * The SSD1351 data sheet allows 4.5 MHz (section 13: clock cycle of 220 ns). A
 * full screen has 128 * 128 * 16 = 262144 bits, which takes 58 ms at 4.5 MHz.
 * The example code from Waveshare uses 8 MHz, and so does this driver.
 */
#define LCD_SPI_FREQ    8000000     /* full screen: 36 ms */

/*
 * Send a command to the display.
 *
 * lcd_command() does not wait for the end of a transfer. Use it only in the
 * lcd_panel_*() functions, which are called when the bus is free. Use
 * lcd_locked_command() everywhere else.
 *
 * cmd:   command byte
 * data:  arguments of the command
 * count: number of arguments, at most 8
 */
void lcd_command(uint8_t cmd, const uint8_t *data, int count);
void lcd_locked_command(uint8_t cmd, const uint8_t *data, int count);

/* Resets the display and sends its settings. The display stays off. */
void lcd_panel_init(void);

/*
 * Selects the rows that the next pixels are for.
 *
 * y, height: the rows
 */
void lcd_panel_start_write(int y, int height);

/* Switch the display on and off. The display memory accepts data in both
 * states. */
void lcd_panel_show(void);
void lcd_panel_sleep(void);

#endif /* __RB2350_LCD_TARGET_H__ */
