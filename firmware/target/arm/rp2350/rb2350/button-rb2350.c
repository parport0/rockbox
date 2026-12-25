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
#include "button.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "usb-console-rp2350.h"

static const struct
{
    uint8_t gpio;
    uint8_t button;
} buttons[] = {
    { GPIO_BUTTON_UP,       BUTTON_UP },
    { GPIO_BUTTON_DOWN,     BUTTON_DOWN },
    { GPIO_BUTTON_LEFT,     BUTTON_LEFT },
    { GPIO_BUTTON_RIGHT,    BUTTON_RIGHT },
    { GPIO_BUTTON_SELECT,   BUTTON_SELECT },
    { GPIO_BUTTON_POWER,    BUTTON_POWER },
};

void button_init_device(void)
{
    for (unsigned int i = 0; i < ARRAYLEN(buttons); ++i)
        gpio_init_input(buttons[i].gpio, PAD_PUE);
}

int button_of_number(int number)
{
    static const uint8_t gpios[] = { GPIO_BUTTON_1, GPIO_BUTTON_2, GPIO_BUTTON_3,
                                     GPIO_BUTTON_4, GPIO_BUTTON_5, GPIO_BUTTON_6 };

    for (unsigned int i = 0; i < ARRAYLEN(buttons); ++i)
    {
        if (buttons[i].gpio == gpios[number - 1])
            return buttons[i].button;
    }
    return BUTTON_NONE;
}

int button_read_device(void)
{
    int pressed = usb_console_buttons();

    for (unsigned int i = 0; i < ARRAYLEN(buttons); ++i)
    {
        if (!gpio_get(buttons[i].gpio))
            pressed |= buttons[i].button;
    }

    return pressed;
}
