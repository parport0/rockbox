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
#ifndef __BT_PORT_H__
#define __BT_PORT_H__

/*
 * Interface between bluetooth-rp2350.c and bt-source.c.
 *
 * bluetooth-rp2350.c uses the headers of Rockbox. bt-source.c uses the headers
 * of BTstack. These headers have conflicts, so no file can include both.
 *
 * Only the Bluetooth thread can call these functions. The exceptions are
 * bt_printf() and bt_port_ms().
 */

#include <stdbool.h>
#include <stdint.h>
#include "gcc_extensions.h"

#define BT_ADDRESS_LEN  6
#define BT_KEY_LEN      16
#define BT_NAME_LEN     32
#define BT_SAMPLE_RATE  44100
#define BT_MAX_VOLUME   127

/* Functions in bluetooth-rp2350.c. bt-source.c calls them. */
enum bt_event
{
    BT_READY,           /* the radio has started */
    BT_OFF,             /* the radio has stopped, its power can be cut */
    BT_SCAN_DONE,
    BT_CONNECTED,       /* ready to play, always after bt_connecting() */
    BT_DISCONNECTED,    /* also after a failed connection */
    BT_BUTTON_PLAY,
    BT_BUTTON_PAUSE,
    BT_BUTTON_STOP,
    BT_BUTTON_NEXT,
    BT_BUTTON_PREV,
};

/* Prints a line on the USB console */
void bt_printf(const char *fmt, ...) ATTRIBUTE_PRINTF(1, 2);

/* Time since the start in ms and in us. Both values wrap to 0. */
uint32_t bt_port_ms(void);
uint32_t bt_port_us(void);

void bt_event(enum bt_event event);

/* Reports the volume of the headphones, 0 to BT_MAX_VOLUME, or -1 if the player
 * cannot set it */
void bt_volume(int volume);

/* A connection starts. The player or the headphones can start it. */
void bt_connecting(const uint8_t *address);

/*
 * The search has found a device. This can come more than once for each device.
 *
 * name:  empty if not known yet
 * rssi:  signal strength in dBm, 0 if unknown
 * audio: true if it is an audio device
 */
void bt_found(const uint8_t *address, const char *name, int rssi, bool audio);

/*
 * Gets audio data to send. If no music plays, the data is silence.
 *
 * frames: gets the stereo samples, 16 bits per channel, BT_SAMPLE_RATE
 * count:  number of stereo samples
 */
void bt_fill(int16_t *frames, int count);

/* Get, store and delete the link keys of paired headphones. bt_key_get()
 * returns false if there is no key. */
bool bt_key_get(const uint8_t *address, uint8_t *key, uint8_t *type);
void bt_key_put(const uint8_t *address, const uint8_t *key, uint8_t type);
void bt_key_delete(const uint8_t *address);

/* Functions in bt-source.c. bluetooth-rp2350.c calls them. */
struct bt_stats
{
    uint32_t packets;
    uint32_t frames;            /* SBC frames sent */
    uint32_t encode_us;
    uint32_t bad_size;          /* frames with an unexpected size */
    uint32_t dropped_ms;        /* not sent, the radio was too slow */
    uint32_t max_backlog_ms;    /* since the last bt_source_get_stats() */
};

/* Starts the radio and BTstack. The event BT_READY follows later. Returns
 * false if the start fails at once. */
bool bt_source_start(void);

/* Does all the work: handles received data, runs the timers of BTstack and
 * sends audio. After bt_source_start(), call it at least every 10 ms. */
void bt_source_run(void);

/* Closes the connections and stops the radio. The event BT_OFF follows
 * later. */
void bt_source_shutdown(void);

/* Frees all resources and cuts the power of the radio. Call it after BT_OFF,
 * or if the radio does not answer. */
void bt_source_stop(void);

/* Searches for devices. bt_found() reports each device. The event BT_SCAN_DONE
 * reports the end. */
void bt_source_scan(void);

/* Connects to headphones, and pairs with them if necessary. The event
 * BT_CONNECTED or BT_DISCONNECTED follows. */
void bt_source_connect(const uint8_t *address);
void bt_source_disconnect(void);

/* Starts or stops the audio stream. This takes some time. The caller can
 * repeat the call until bt_source_streaming() returns the new state. */
void bt_source_play(bool play);

/* Tells the headphones if music plays. Some headphones have one button for
 * play and pause. They use this state to select the command. */
void bt_source_show_playing(bool playing);

/* Sets the volume of the headphones, 0 to BT_MAX_VOLUME. Returns false if this
 * is not possible at the moment. */
bool bt_source_set_volume(int volume);

/* Returns true while the audio stream runs */
bool bt_source_streaming(void);

/* Gets the numbers for the "status" command. Resets max_backlog_ms. */
void bt_source_get_stats(struct bt_stats *stats);

#endif
