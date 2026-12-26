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
#ifndef __RB2350_GPIO_TARGET_H__
#define __RB2350_GPIO_TARGET_H__

/*
 * The buttons are numbered in the order of their pins. A pressed button
 * connects its pin to ground.
 *
 * This is the layout of the buttons below the display:
 *
 *    6 Power    4 Up      2 Select
 *    5 Left     3 Down    1 Right
 *
 * To change the function of a button, change only the defines below.
 */
#define GPIO_BUTTON_1       2
#define GPIO_BUTTON_2       3
#define GPIO_BUTTON_3       6
#define GPIO_BUTTON_4       7
#define GPIO_BUTTON_5       8
#define GPIO_BUTTON_6       9

#define GPIO_BUTTON_UP      GPIO_BUTTON_4
#define GPIO_BUTTON_DOWN    GPIO_BUTTON_3
#define GPIO_BUTTON_LEFT    GPIO_BUTTON_5
#define GPIO_BUTTON_RIGHT   GPIO_BUTTON_1
#define GPIO_BUTTON_SELECT  GPIO_BUTTON_2
#define GPIO_BUTTON_POWER   GPIO_BUTTON_6

/*
 * Hold both buttons to enter the bootloader, see boot-guard-rp2350.h. These
 * defines use button numbers. So the two buttons stay the same if the
 * functions of the buttons change.
 */
#define GPIO_ESCAPE_1       GPIO_BUTTON_1
#define GPIO_ESCAPE_2       GPIO_BUTTON_6

#define GPIO_I2C_SDA        4
#define GPIO_I2C_SCL        5

/* SD card. The PIO needs CMD, D0, D1, D2 and D3 on consecutive pins. */
#define GPIO_SD_SCK         10
#define GPIO_SD_CMD         11
#define GPIO_SD_D0          12
#define GPIO_SD_D1          13
#define GPIO_SD_D2          14
#define GPIO_SD_D3          15
#define GPIO_SD_DETECT      16      /* high = card is inserted */

#define GPIO_I2S_BCLK       20
#define GPIO_I2S_LRCLK      21      /* must be the pin after BCLK */
#define GPIO_I2S_DATA       22

#define GPIO_RADIO_ON       23
#define GPIO_RADIO_DATA     24
#define GPIO_RADIO_CS       25
#define GPIO_RADIO_CLK      29

#define GPIO_LCD_DC         32
#define GPIO_LCD_CS         33
#define GPIO_LCD_SCK        34
#define GPIO_LCD_MOSI       35
#define GPIO_LCD_RESET      36      /* active low */

#define GPIO_BATTERY        43
#define GPIO_PSRAM_CS       47

#endif /* __RB2350_GPIO_TARGET_H__ */
