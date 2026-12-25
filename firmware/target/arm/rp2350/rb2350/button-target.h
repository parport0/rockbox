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
#ifndef __RB2350_BUTTON_TARGET_H__
#define __RB2350_BUTTON_TARGET_H__

/* The buttons have the same names as in HM60X_PAD. The target uses that keypad
 * type, because the plugins already have a keymap for it. */
#define BUTTON_UP           0x00000001
#define BUTTON_POWER        0x00000002
#define BUTTON_DOWN         0x00000004
#define BUTTON_LEFT         0x00000008
#define BUTTON_RIGHT        0x00000010
#define BUTTON_SELECT       0x00000020

#define BUTTON_MAIN         0x0000003f

/* Converts a button number (1 to 6, see gpio-target.h) to a BUTTON_* value */
int button_of_number(int number);

#define POWEROFF_BUTTON     BUTTON_POWER
#define POWEROFF_COUNT      30

#endif /* __RB2350_BUTTON_TARGET_H__ */
