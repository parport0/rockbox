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
#include "action.h"
#include "list.h"
#include "adc.h"
#include "pcm-target.h"
#include "powermgmt.h"
#include "boot-guard-rp2350.h"
#include <stdio.h>

/* The lines of the hardware page in the debug menu */
enum
{
    ITEM_UNDERRUNS,
    ITEM_FAILURE,
    ITEM_FAILURE_THREAD,
    ITEM_FAILURE_PC,
    ITEM_FAILURE_LR,
    ITEM_BATTERY,
    ITEM_FLASH_TIMING,
    ITEM_PSRAM_TIMING,
    ITEM_COUNT
};

static const char *get_name(int item, void *data, char *buf, size_t size)
{
    (void)data;
    const struct boot_guard_record *last = boot_guard_last_failure();

    buf[0] = '\0';
    switch (item)
    {
    case ITEM_UNDERRUNS:
        snprintf(buf, size, "I2S underruns: %d", pcm_underrun_count);
        break;
    case ITEM_FAILURE:
        snprintf(buf, size, "Failure: %.31s", last ? last->reason : "none");
        break;
    case ITEM_FAILURE_THREAD:
        if (last)
            snprintf(buf, size, "  %.11s, %lu ms", last->snap.thread,
                     (unsigned long)last->snap.uptime_ms);
        break;
    case ITEM_FAILURE_PC:
        if (last)
            snprintf(buf, size, "  pc %08lx", (unsigned long)last->snap.pc);
        break;
    case ITEM_FAILURE_LR:
        if (last)
            snprintf(buf, size, "  lr %08lx", (unsigned long)last->snap.lr);
        break;
    case ITEM_BATTERY:
        snprintf(buf, size, "VBAT: %d mV", _battery_voltage());
        break;
    case ITEM_FLASH_TIMING:
        snprintf(buf, size, "M0: %08lx", (unsigned long)QMI_M0_TIMING);
        break;
    case ITEM_PSRAM_TIMING:
        snprintf(buf, size, "M1: %08lx", (unsigned long)QMI_M1_TIMING);
        break;
    default:
        return "";
    }
    return buf;
}

/* Draws the list again at each timeout, so the values stay current */
static int action_cb(int action, struct gui_synclist *lists)
{
    (void)lists;
    return action == ACTION_NONE ? ACTION_REDRAW : action;
}

bool dbg_hw_info(void)
{
    struct simplelist_info info;
    simplelist_info_init(&info, MODEL_NAME, ITEM_COUNT, NULL);
    info.action_callback = action_cb;
    info.get_name = get_name;
    info.timeout = HZ;
    return simplelist_show_list(&info);
}
