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
/* assert() for BTstack and cyw43-driver. Rockbox has no assert.h. */
#undef assert
#ifdef NDEBUG
#define assert(x) ((void)0)
#else
void panicf(const char *fmt, ...);
#define assert(x) \
    ((x) ? (void)0 : panicf("Bluetooth: %s:%d", __FILE_NAME__, __LINE__))
#endif
#undef static_assert
#define static_assert _Static_assert
