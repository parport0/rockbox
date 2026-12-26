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
 * The Bluetooth menu, a single list with these lines:
 *
 * 1. Bluetooth on or off. The other lines are only visible while Bluetooth is
 *    on.
 * 2. The connected headphones. While this line is visible, lines 3 to 5 are
 *    not. Select it to disconnect.
 * 3. The paired headphones. Select a line to connect.
 * 4. Search.
 * 5. The search results. Select a line to pair and connect.
 * 6. The setting "Sync volume", see bluetooth-rp2350.c.
 *
 * A long press on paired headphones deletes the pairing.
 */
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "action.h"
#include "bluetooth/bluetooth-rp2350.h"
#include "exported_menus.h"
#include "kernel.h"
#include "lang.h"
#include "list.h"
#include "menu.h"
#include "settings.h"
#include "splash.h"
#include "string-extra.h"
#include "yesno.h"

enum line_type { LINE_SWITCH, LINE_LINK, LINE_PAIRED, LINE_SEARCH, LINE_FOUND,
                 LINE_SYNC_VOLUME };

static struct bluetooth_info info;      /* the state that the list shows */

/* The user has started a search since the menu was opened. Without this, the
 * menu could show old search results. */
static bool searched;

/* Type of each line, and its headphones (NULL if the line has none) */
static struct
{
    enum line_type type;
    const struct bluetooth_device *device;
} lines[3 + BLUETOOTH_MAX_PAIRED + BLUETOOTH_MAX_FOUND];

static const char *text(int id)
{
    return (const char *)str(id);
}

/*
 * Adds a line to the list. The text is "label: name". If one of the two is
 * missing, the text is only the other one. Headphones without a name are shown
 * with their address.
 */
static void add_line(enum line_type type, const char *label,
                     const struct bluetooth_device *device)
{
    char address[3 * BT_ADDRESS_LEN];
    const char *name = "";

    if (device)
    {
        const uint8_t *a = device->address;
        snprintf(address, sizeof(address), "%02x:%02x:%02x:%02x:%02x:%02x",
                 a[0], a[1], a[2], a[3], a[4], a[5]);
        name = device->name[0] ? device->name : address;
    }
    lines[simplelist_get_line_count()].type = type;
    lines[simplelist_get_line_count()].device = device;
    simplelist_addline("%s%s%s", label, *label && *name ? ": " : "", name);
}

static void add_sync_volume_line(void)
{
    lines[simplelist_get_line_count()].type = LINE_SYNC_VOLUME;
    lines[simplelist_get_line_count()].device = NULL;
    simplelist_addline("%s: %s", text(LANG_BLUETOOTH_SYNC_VOLUME),
                       text(global_settings.bluetooth_sync_volume ? LANG_ON : LANG_OFF));
}

/* Builds the list from "info" */
static void add_lines(void)
{
    simplelist_reset_lines();

    lines[0].type = LINE_SWITCH;
    lines[0].device = NULL;
    simplelist_addline("%s: %s", text(LANG_BLUETOOTH),
                       info.radio == BLUETOOTH_ON ? text(LANG_ON) :
                       info.radio == BLUETOOTH_OFF ? text(LANG_OFF) : "...");
    if (info.radio != BLUETOOTH_ON)
        return;

    if (info.link != BLUETOOTH_DISCONNECTED)
    {
        add_line(LINE_LINK, info.link == BLUETOOTH_CONNECTED ?
                 text(LANG_BLUETOOTH_CONNECTED) : text(LANG_BLUETOOTH_CONNECTING),
                 &info.device);
        add_sync_volume_line();
        return;
    }
    for (int i = 0; i < info.paired_count; ++i)
        add_line(LINE_PAIRED, "", &info.paired[i]);
    add_line(LINE_SEARCH, info.searching ? text(LANG_BLUETOOTH_SEARCHING) :
             text(LANG_BLUETOOTH_SEARCH), NULL);
    for (int i = 0; searched && i < info.found_count; ++i)
        add_line(LINE_FOUND, text(LANG_BLUETOOTH_PAIR), &info.found[i]);
    add_sync_volume_line();
}

/*
 * Runs a Bluetooth command that needs an address.
 *
 * verb:   for example "connect"
 * device: the headphones
 */
static void device_command(const char *verb, const uint8_t *a)
{
    char command[40];
    snprintf(command, sizeof(command), "%s %02x%02x%02x%02x%02x%02x", verb,
             a[0], a[1], a[2], a[3], a[4], a[5]);
    bluetooth_command(command);
}

static void select_line(int line)
{
    switch (lines[line].type)
    {
    case LINE_SWITCH:
        bluetooth_command(info.radio == BLUETOOTH_OFF ? "on" : "off");
        break;

    case LINE_LINK:
        bluetooth_command("disconnect");
        break;

    case LINE_PAIRED:
    case LINE_FOUND:
        device_command("connect", lines[line].device->address);
        break;

    case LINE_SEARCH:
        searched = true;
        bluetooth_command("scan");
        break;

    case LINE_SYNC_VOLUME:
        global_settings.bluetooth_sync_volume = !global_settings.bluetooth_sync_volume;
        settings_save();
        break;
    }
}

/* Asks the user for confirmation, then deletes the pairing of the headphones
 * on this line */
static void forget_line(int line)
{
    if (lines[line].type != LINE_PAIRED && lines[line].type != LINE_LINK)
        return;

    /* Make a copy, because the list can change while the question is on the
     * screen */
    struct bluetooth_device device = *lines[line].device;
    if (yesno_pop(ID2P(LANG_BLUETOOTH_FORGET)))
        device_command("forget", device.address);
}

/*
 * Updates the list after a change of the state.
 *
 * Lines can move or disappear, so the selection must move too. The function
 * selects the same headphones again. If they are gone, it selects a line of
 * the same type.
 */
static void update_list(struct gui_synclist *list, const struct bluetooth_info *now)
{
    int selected = gui_synclist_get_sel_pos(list);
    enum line_type type = LINE_SWITCH;
    struct bluetooth_device device;
    bool has_device = false;

    if (selected < simplelist_get_line_count())
    {
        type = lines[selected].type;
        has_device = lines[selected].device != NULL;
        if (has_device)
            device = *lines[selected].device;
    }

    info = *now;
    add_lines();

    int count = simplelist_get_line_count();
    selected = MIN(selected, count - 1);
    for (int i = 0; i < count; ++i)
    {
        if (has_device ? lines[i].device && !memcmp(lines[i].device->address,
                                       device.address, BT_ADDRESS_LEN) :
                         lines[i].type == type)
            selected = i;
    }
    gui_synclist_set_nb_items(list, count);
    gui_synclist_select_item(list, selected);
}

/*
 * Callback of the list. The list calls it for each button, and regularly
 * without a button.
 *
 * - Runs the action for the selected line.
 * - Updates the list after a change of the Bluetooth state.
 * - Shows a message after a failed connection.
 *
 * Returns the action that the list must do.
 */
static int menu_callback(int action, struct gui_synclist *list)
{
    static struct bluetooth_info now;
    static bool failed;
    static long failed_at;

    if (action == ACTION_STD_OK)
    {
        select_line(gui_synclist_get_sel_pos(list));
        action = ACTION_REDRAW;
    }
    else if (action == ACTION_STD_CONTEXT)
    {
        forget_line(gui_synclist_get_sel_pos(list));
        action = ACTION_REDRAW;
    }

    bluetooth_get_info(&now);
    bool dropped = info.link == BLUETOOTH_CONNECTING &&
                   now.link == BLUETOOTH_DISCONNECTED;
    if (action == ACTION_REDRAW || memcmp(&now, &info, sizeof(info)))
    {
        update_list(list, &now);
        /* Do not replace other actions. One of them can be the action that
         * closes the menu. */
        if (action == ACTION_NONE)
            action = ACTION_REDRAW;
    }

    /* Wait 1 s before the message. If the player and the headphones connect at
     * the same time, the first connection fails and the second one works. */

    if (dropped)
    {
        failed = true;
        failed_at = current_tick;
    }
    if (now.radio != BLUETOOTH_ON || now.link != BLUETOOTH_DISCONNECTED)
        failed = false;
    if (failed && TIME_AFTER(current_tick, failed_at + HZ))
    {
        failed = false;
        splash(HZ, ID2P(LANG_BLUETOOTH_FAILED));
        action = ACTION_REDRAW;
    }
    return action;
}

static int show_bluetooth(void)
{
    struct simplelist_info list;

    bluetooth_get_info(&info);
    searched = info.searching;
    simplelist_info_init(&list, str(LANG_BLUETOOTH), 0, NULL);
    list.action_callback = menu_callback;
    return simplelist_show_list(&list) ? 1 : 0;
}

MENUITEM_FUNCTION(bluetooth_menu, 0, ID2P(LANG_BLUETOOTH), show_bluetooth, NULL,
                  Icon_Audio);
