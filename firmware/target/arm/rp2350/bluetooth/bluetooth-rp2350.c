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
 * Bluetooth headphones as an audio output, the Rockbox part. It contains:
 * - the Bluetooth thread
 * - the switch between the headphones and the DAC
 * - the PCM sink, which passes the audio data to the headphones
 * - the list of paired headphones
 * - the commands from the menu and the USB console
 *
 * Two other files run in the same thread. bt-source.c uses the library BTstack
 * to talk to the headphones. cyw43-rp2350.c talks to the radio chip.
 *
 * The radio has no power until the user switches Bluetooth on. The player then
 * connects to the last headphones. While headphones are connected, they play
 * the audio. Otherwise the DAC plays it.
 *
 * The DAC and the headphones have separate volumes. global_status.volume is
 * always the volume of the current output.
 */
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "audio.h"
#include "button.h"
#include "file.h"
#include "panic.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_mixer.h"
#include "pcm_sink.h"
#include "pcm_sampr.h"
#include "playback.h"
#include "settings.h"
#include "bluetooth-rp2350.h"
#include "bt-port.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "misc.h"
#include "sound.h"
#include "usb-console-rp2350.h"
#include <stdarg.h>
#include <stdio.h>
#include "string-extra.h"

/*
 * Time from the end of the playback to the end of the stream. The player sends
 * silence during this time. A new start of the stream takes some tenths of a
 * second.
 */
#define IDLE_TIMEOUT    (10*HZ)

/* After a lost connection, the player pauses the music before it switches to
 * the DAC. This is the longest wait for the pause. */
#define PAUSE_TIMEOUT   HZ

#define PAIRED_FILE     ROCKBOX_DIR "/bluetooth.txt"
#define PAIRED_TEMP     PAIRED_FILE ".new"
#define PAIRED_LINE     (2 * BT_ADDRESS_LEN + 2 * BT_KEY_LEN + BT_NAME_LEN + 8)

enum { EV_COMMAND = 1 };

static struct event_queue queue;
static char command[48];                /* for the thread, can be empty */
static volatile bool command_pending;
static bool running;                    /* the thread exists */
static long thread_stack[0x1800 / sizeof(long)];

static enum
{
    RADIO_OFF,
    RADIO_STARTING,
    RADIO_ON,
    RADIO_STOPPING,
    RADIO_STOPPED,      /* the thread must clean up and cut the radio power */
} radio;
static long radio_changed;              /* time of the last change */
static bool off_requested;
static bool connected, connecting;

/* Limit for the start and the stop of the radio. The start takes about 1 s,
 * the stop is faster. */
#define RADIO_TIMEOUT   (5*HZ)

static void set_radio(typeof(radio) state)
{
    radio = state;
    radio_changed = current_tick;
}

/* The headphones of the current connection or connection attempt */
static struct bluetooth_device link_device;

static bool scanning;
static struct bluetooth_device found[BLUETOOTH_MAX_FOUND];
static int found_count;

/*
 * The paired headphones. The last connected ones are first.
 *
 * key:  the link key. Both sides store this secret during the pairing.
 * type: type of the link key
 */
static struct
{
    struct bluetooth_device device;
    uint8_t key[BT_KEY_LEN];
    uint8_t type;
} paired[BLUETOOTH_MAX_PAIRED];
static int paired_count;

/*
 * Audio output. Rockbox calls the sink functions to play audio. bt_fill()
 * takes the samples in the Bluetooth thread.
 *
 * Rockbox threads do not interrupt each other, so most of this code needs no
 * lock. The lock is only for a thread that waits while it holds the lock.
 * bt_fill() then returns silence.
 *
 * "locked" does not need to be atomic. Only threads use it, and no interrupt
 * handler. A thread runs until it waits or yields, so ++locked is always
 * complete before another thread runs.
 */
static int locked;                  /* nested sink_lock() calls */
static bool active;                 /* there is music to play */
static const int32_t *src;          /* the rest of the current mixer buffer */
static size_t src_frames;
static long idle_since;

static void sink_nop(void)
{
}

static void sink_set_freq(uint16_t freq)
{
    (void)freq;
}

static void sink_lock(void)
{
    ++locked;
}

static void sink_unlock(void)
{
    --locked;
}

/*
 * Starts playback of a buffer.
 *
 * addr: stereo samples, 32 bits per channel
 * size: in bytes
 */
static void sink_play(const void *addr, size_t size)
{
    src = addr;
    src_frames = size / (2 * sizeof(int32_t));
    active = true;
    pcm_play_dma_status_callback(PCM_DMAST_STARTED);
}

static void sink_stop(void)
{
    active = false;
    src_frames = 0;
    idle_since = current_tick;
}

/* Converts a sample from 32 to 16 bits, with rounding. The highest values
 * cannot overflow. */
static int16_t to_16_bits(int32_t sample)
{
    return sample >= 0x7fff8000 ? 0x7fff : (sample + 0x8000) >> 16;
}

void bt_fill(int16_t *frames, int count)
{
    while (count > 0)
    {
        if (src_frames == 0)
        {
            const void *addr;
            size_t size;

            if (!active || locked ||
                !pcm_play_dma_complete_callback(PCM_DMAST_OK, &addr, &size))
            {
                memset(frames, 0, count * 2 * sizeof(int16_t));
                return;
            }
            src = addr;
            src_frames = size / (2 * sizeof(int32_t));
            pcm_play_dma_status_callback(PCM_DMAST_STARTED);
        }

        int chunk = MIN((size_t)count, src_frames);
        for (int i = 0; i < 2 * chunk; ++i)
            *frames++ = to_16_bits(*src++);
        src_frames -= chunk;
        count -= chunk;
    }
}

/*
 * The player and the headphones have one volume. The player takes it over from
 * the headphones after the connection, because each device remembers its own.
 *
 * For headphones without this function, the player scales the audio.
 * global_status.bluetooth_volume stores this volume. The setting "Sync volume"
 * turns the common volume off, because some headphones do not handle it
 * correctly.
 */
static bool bluetooth_output;       /* the headphones are the output */
static int device_volume = -1;      /* see bt_volume() */
static bool volume_received;        /* device_volume is not applied yet */
static long volume_sent;            /* time of the last bt_source_set_volume() */

/* After the player has set the volume, headphones can report a rounded value.
 * Ignore it, or Volume Up could have no effect. */
#define VOLUME_CONFIRM_TIME HZ

static int to_device_volume(int volume)
{
    int min = sound_min(SOUND_VOLUME), range = sound_max(SOUND_VOLUME) - min;
    return ((volume - min) * BT_MAX_VOLUME + range / 2) / range;
}

/* to_device_volume() must give the same value back */
static int from_device_volume(int volume)
{
    int min = sound_min(SOUND_VOLUME), range = sound_max(SOUND_VOLUME) - min;
    int step = sound_steps(SOUND_VOLUME);
    int steps = (volume * range + BT_MAX_VOLUME * step / 2) / (BT_MAX_VOLUME * step);
    return min + steps * step;
}

static int saved_volume(int volume)
{
    return volume == VOLUME_NOT_SAVED ? sound_default(SOUND_VOLUME) : volume;
}

static bool is_synced(void)
{
    return device_volume >= 0 && global_settings.bluetooth_sync_volume;
}

bool bluetooth_sets_volume(void)
{
    if (!bluetooth_output)
        return false;
    if (!is_synced())
        global_status.bluetooth_volume = global_status.volume;

    /* Some headphones still play at volume 0, so mute the audio too */
    return is_synced() && global_status.volume > sound_min(SOUND_VOLUME);
}

void bt_volume(int volume)
{
    if (volume >= 0 && device_volume >= 0 &&
        TIME_BEFORE(current_tick, volume_sent + VOLUME_CONFIRM_TIME))
        return;
    bt_printf("headphones: volume %d", volume);
    device_volume = volume;
    volume_received = global_settings.bluetooth_sync_volume;
}

static void use_bluetooth_volume(void)
{
    volume_received = false;
    global_status.volume = is_synced() ? from_device_volume(device_volume) :
                           saved_volume(global_status.bluetooth_volume);
    setvol();
}

/* If the headphones are busy, the next call tries again */
static void update_volume(void)
{
    static bool was_synced;

    /* The user can change the setting during the connection */
    if (volume_received || is_synced() != was_synced)
        use_bluetooth_volume();
    was_synced = is_synced();
    if (!was_synced)
        return;

    int volume = to_device_volume(global_status.volume);
    if (volume != device_volume && bt_source_set_volume(volume))
    {
        device_volume = volume;
        volume_sent = current_tick;
    }
}

/*
 * Switches the audio output, also during playback.
 *
 * bluetooth: true for the headphones, false for the DAC
 */
static void switch_output(bool bluetooth)
{
    /* The headphones always receive 44.1 kHz. Change the sample rate while the
     * DAC is still the output. Some music is already decoded with the old
     * rate, and only the DAC can play it. */
    if (bluetooth)
        audio_set_playback_frequency(BT_SAMPLE_RATE);

    /* Lock the DAC sink. Its interrupt handler takes audio data too and must
     * not run during the switch. Set the volume first, so that the new output
     * starts with it. */
    builtin_pcm_sink.ops.lock();
    bluetooth_output = bluetooth;
    if (bluetooth)
    {
        global_status.wired_volume = global_status.volume;
        use_bluetooth_volume();
    }
    else
    {
        global_status.volume = saved_volume(global_status.wired_volume);
        global_status.wired_volume = VOLUME_NOT_SAVED;
        setvol();
    }
    mixer_switch_sink(bluetooth ? PCM_SINK_BLUETOOTH : PCM_SINK_BUILTIN);
    builtin_pcm_sink.ops.unlock();

    if (!bluetooth)
        audio_set_playback_frequency(global_settings.play_frequency);
    idle_since = current_tick;
}

static bool is_playing(void)
{
    return (audio_status() & (AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE)) ==
           AUDIO_STATUS_PLAY;
}

/*
 * Selects the output, and starts or stops the stream to the headphones. The
 * thread calls this in each cycle.
 *
 * - Connected: use the headphones. The stream runs during playback and for
 *   IDLE_TIMEOUT after it.
 * - Connection lost: pause the playback and wait for the pause. Then switch to
 *   the DAC. So the music does not continue on the DAC.
 */
static void update_output(void)
{
    static long lost_at;
    static bool lost;

    if (connected)
    {
        lost = false;
        if (pcm_current_sink() != PCM_SINK_BLUETOOTH)
            switch_output(true);

        update_volume();
        bt_source_show_playing(is_playing());
        if (active)
            bt_source_play(true);
        else if (TIME_AFTER(current_tick, idle_since + IDLE_TIMEOUT))
            bt_source_play(false);
    }
    else if (pcm_current_sink() == PCM_SINK_BLUETOOTH)
    {
        if (!lost)
        {
            lost = true;
            lost_at = current_tick;
            if (is_playing())
                button_queue_post(BUTTON_MULTIMEDIA_PLAYPAUSE, 0);
        }
        if (!is_playing() || TIME_AFTER(current_tick, lost_at + PAUSE_TIMEOUT))
            switch_output(false);
    }
}

/* The list of paired headphones is stored in PAIRED_FILE. Each line has four
 * fields: address, link key, type of the key (all in hex) and name. */

/* Returns the value of a hex digit, or -1 */
static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/*
 * Reads bytes in hex. Colons between the bytes are allowed.
 *
 * text:  the text
 * bytes: gets the bytes
 * count: number of bytes
 * Returns the text after the bytes, or NULL if the text has a different
 * format.
 */
static const char *parse_hex(const char *text, uint8_t *bytes, int count)
{
    while (count-- > 0)
    {
        int high = hex_digit(text[0]);
        int low = high < 0 ? -1 : hex_digit(text[1]);
        if (low < 0)
            return NULL;
        *bytes++ = high << 4 | low;
        text += 2;
        if (count > 0 && *text == ':')
            ++text;
    }
    return text;
}

/* Writes bytes in hex, and a zero byte at the end. Returns the position of the
 * zero byte. */
static char *format_hex(char *text, const uint8_t *bytes, int count)
{
    while (count-- > 0)
        text += snprintf(text, 3, "%02x", *bytes++);
    return text;
}

/* Converts an address to text. The next call overwrites the result. */
static const char *address_text(const uint8_t *address)
{
    static char text[2 * BT_ADDRESS_LEN + 1];
    format_hex(text, address, BT_ADDRESS_LEN);
    return text;
}

/* Loads the list from the SD card. Ignores damaged lines. */
static void load_paired(void)
{
    static char text[BLUETOOTH_MAX_PAIRED * PAIRED_LINE + 1];

    paired_count = 0;
    int fd = open(PAIRED_FILE, O_RDONLY);
    if (fd < 0)
        return;
    int size = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[MAX(size, 0)] = '\0';

    for (char *line = text; *line && paired_count < BLUETOOTH_MAX_PAIRED; )
    {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';

        typeof(paired[0]) *p = &paired[paired_count];
        const char *next = parse_hex(line, p->device.address, BT_ADDRESS_LEN);
        if (next && *next == ' ')
            next = parse_hex(next + 1, p->key, BT_KEY_LEN);
        if (next && *next == ' ')
            next = parse_hex(next + 1, &p->type, 1);
        if (next && *next == ' ')
        {
            strlcpy(p->device.name, next + 1, sizeof(p->device.name));
            ++paired_count;
        }

        if (!end)
            break;
        line = end + 1;
    }
}

/* Saves the list to the SD card. The power can fail at any time. So write a
 * new file first, and then replace the old file. */
static void save_paired(void)
{
    int fd = open(PAIRED_TEMP, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool ok = fd >= 0;

    for (int i = 0; i < paired_count && ok; ++i)
    {
        char line[PAIRED_LINE], *p = line;
        p = format_hex(p, paired[i].device.address, BT_ADDRESS_LEN);
        *p++ = ' ';
        p = format_hex(p, paired[i].key, BT_KEY_LEN);
        p += snprintf(p, line + sizeof(line) - p, " %02x %s\n", paired[i].type,
                      paired[i].device.name);
        ok = write(fd, line, p - line) == p - line;
    }
    if (fd >= 0 && close(fd) < 0)
        ok = false;

    if (!ok || rename(PAIRED_TEMP, PAIRED_FILE) < 0)
        bt_printf("cannot write " PAIRED_FILE);
}

/* Return the index of an address in paired[] or found[], or -1 */
static int find_paired(const uint8_t *address)
{
    for (int i = 0; i < paired_count; ++i)
    {
        if (!memcmp(paired[i].device.address, address, BT_ADDRESS_LEN))
            return i;
    }
    return -1;
}

static int find_found(const uint8_t *address)
{
    for (int i = 0; i < found_count; ++i)
    {
        if (!memcmp(found[i].address, address, BT_ADDRESS_LEN))
            return i;
    }
    return -1;
}

/* Moves an entry of paired[] to the start of the list */
static void move_to_front(int index)
{
    typeof(paired[0]) copy = paired[index];
    memmove(&paired[1], &paired[0], index * sizeof(paired[0]));
    paired[0] = copy;
}

bool bt_key_get(const uint8_t *address, uint8_t *key, uint8_t *type)
{
    int i = find_paired(address);
    if (i < 0)
        return false;
    memcpy(key, paired[i].key, BT_KEY_LEN);
    *type = paired[i].type;
    return true;
}

void bt_key_put(const uint8_t *address, const uint8_t *key, uint8_t type)
{
    int i = find_paired(address);
    if (i < 0)
    {
        i = paired_count < BLUETOOTH_MAX_PAIRED ? paired_count++ : BLUETOOTH_MAX_PAIRED - 1;
        memcpy(paired[i].device.address, address, BT_ADDRESS_LEN);
        paired[i].device.name[0] = '\0';
        int j = find_found(address);
        if (j >= 0)
            paired[i].device = found[j];
    }
    memcpy(paired[i].key, key, BT_KEY_LEN);
    paired[i].type = type;
    move_to_front(i);
    save_paired();
}

void bt_key_delete(const uint8_t *address)
{
    int i = find_paired(address);
    if (i < 0)
        return;
    --paired_count;
    memmove(&paired[i], &paired[i + 1], (paired_count - i) * sizeof(paired[0]));
    save_paired();
}

/* The functions below are the ones that bt-source.c calls, see bt-port.h */
void bt_printf(const char *fmt, ...)
{
    char text[160];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    size_t length = strlen(text);
    if (length > 0 && text[length - 1] == '\n')
        text[length - 1] = '\0';
    usb_console_printf("bt: %s", text);
}

/*
 * Do not calculate this from usec_timer(). usec_timer() wraps after 71
 * minutes, and the result would then jump back to 0. BTstack cannot handle
 * this.
 */
uint32_t bt_port_ms(void)
{
    return current_tick * (1000 / HZ);
}

uint32_t bt_port_us(void)
{
    return usec_timer();
}

/* Starts a connection. The event BT_CONNECTED or BT_DISCONNECTED reports the
 * result. */
static void connect(const uint8_t *address)
{
    if (connected || connecting)
        return;
    bt_printf("connecting to %s", address_text(address));
    bt_connecting(address);
    bt_source_connect(address);
}

void bt_connecting(const uint8_t *address)
{
    int p = find_paired(address), f = find_found(address);

    connecting = true;
    memset(&link_device, 0, sizeof(link_device));
    if (p >= 0)
        link_device = paired[p].device;
    else if (f >= 0)
        link_device = found[f];
    memcpy(link_device.address, address, BT_ADDRESS_LEN);
}

/* The headphones are ready to play. Move them to the start of the list. The
 * player then connects to them first the next time. */
static void now_connected(void)
{
    connecting = false;
    connected = true;
    found_count = 0;

    int i = find_paired(link_device.address);
    if (i > 0)
    {
        move_to_front(i);
        save_paired();
    }
}

void bt_event(enum bt_event event)
{
    switch (event)
    {
    case BT_READY:
        set_radio(RADIO_ON);
        if (paired_count > 0 && !off_requested)
            connect(paired[0].device.address);
        break;

    case BT_OFF:
        set_radio(RADIO_STOPPED);
        break;

    case BT_SCAN_DONE:
        scanning = false;
        bt_printf("scan: done");
        break;

    case BT_CONNECTED:
        now_connected();
        break;

    case BT_DISCONNECTED:
        connecting = connected = false;
        device_volume = -1;
        break;

    case BT_BUTTON_PLAY:
        if (!is_playing())
            button_queue_post(BUTTON_MULTIMEDIA_PLAYPAUSE, 0);
        break;

    case BT_BUTTON_PAUSE:
        if (is_playing())
            button_queue_post(BUTTON_MULTIMEDIA_PLAYPAUSE, 0);
        break;

    case BT_BUTTON_STOP:
        button_queue_post(BUTTON_MULTIMEDIA_STOP, 0);
        break;

    case BT_BUTTON_NEXT:
        button_queue_post(BUTTON_MULTIMEDIA_NEXT, 0);
        break;

    case BT_BUTTON_PREV:
        button_queue_post(BUTTON_MULTIMEDIA_PREV, 0);
        break;
    }
}

void bt_found(const uint8_t *address, const char *name, int rssi, bool audio)
{
    bt_printf("found %s%s, %d dBm, '%s'", address_text(address),
              audio ? " audio" : "", rssi, name);
    if (!audio)
        return;

    int i = find_found(address);
    if (i < 0)
    {
        if (found_count == BLUETOOTH_MAX_FOUND)
            return;
        i = found_count++;
        memcpy(found[i].address, address, BT_ADDRESS_LEN);
        found[i].name[0] = '\0';
    }
    if (*name)
        strlcpy(found[i].name, name, sizeof(found[i].name));
}

void bluetooth_get_info(struct bluetooth_info *info)
{
    /* No lock is necessary. This function does not wait, so the Bluetooth
     * thread cannot run during the copy. */
    memset(info, 0, sizeof(*info));
    info->radio = radio == RADIO_ON && !off_requested ? BLUETOOTH_ON :
                  radio == RADIO_OFF ? BLUETOOTH_OFF :
                  radio == RADIO_STARTING && !off_requested ? BLUETOOTH_STARTING :
                  BLUETOOTH_STOPPING;
    info->searching = scanning;

    for (int i = 0; i < paired_count; ++i)
        info->paired[info->paired_count++] = paired[i].device;
    for (int i = 0; i < found_count; ++i)
    {
        if (find_paired(found[i].address) < 0)
            info->found[info->found_count++] = found[i];
    }

    if (connected || connecting)
    {
        info->link = connected ? BLUETOOTH_CONNECTED : BLUETOOTH_CONNECTING;
        info->device = link_device;
    }
}

/* Deletes a pairing. If these headphones are connected, disconnects them. */
static void forget(const uint8_t *address)
{
    if ((connected || connecting) &&
        !memcmp(link_device.address, address, BT_ADDRESS_LEN))
        bt_source_disconnect();
    bt_key_delete(address);
    found_count = 0;
}

static void show_status(void)
{
    static const char * const names[] =
        { "off", "starting", "on", "stopping", "stopped" };
    struct bt_stats stats;

    bt_printf("radio %s, %s, %s", names[radio],
              connected ? "connected" : connecting ? "connecting" : "not connected",
              bt_source_streaming() ? "streaming" : "not streaming");
    for (int i = 0; i < paired_count; ++i)
        bt_printf("paired: %s '%s'", address_text(paired[i].device.address),
                  paired[i].device.name);

    bt_source_get_stats(&stats);
    bt_printf("%lu packets, %lu us/frame, %lu bad, %lu ms dropped, backlog %lu ms",
              (unsigned long)stats.packets,
              (unsigned long)(stats.frames ? stats.encode_us / stats.frames : 0),
              (unsigned long)stats.bad_size, (unsigned long)stats.dropped_ms,
              (unsigned long)stats.max_backlog_ms);
}

/* Runs a command in the Bluetooth thread. bluetooth_command() describes the
 * commands. */
static void run_command(const char *cmd)
{
    if (!strcmp(cmd, "status"))
    {
        show_status();
    }
    else if (!strcmp(cmd, "on"))
    {
        if (radio != RADIO_OFF)
            return;
        load_paired();
        found_count = 0;
        off_requested = false;
        set_radio(RADIO_STARTING);
        if (!bt_source_start())
        {
            bt_printf("the radio does not start");
            set_radio(RADIO_STOPPED);
        }
    }
    else if (!strcmp(cmd, "off"))
    {
        off_requested = true;
    }
    else if (radio != RADIO_ON)
    {
        bt_printf("the radio is not on");
    }
    else if (!strcmp(cmd, "scan"))
    {
        if (scanning)
            return;
        found_count = 0;
        scanning = true;
        bt_source_scan();
    }
    else if (!strcmp(cmd, "disconnect"))
    {
        bt_source_disconnect();
    }
    else if (!strcmp(cmd, "connect") && paired_count > 0)
    {
        connect(paired[0].device.address);
    }
    else if (!strncmp(cmd, "connect ", 8))
    {
        uint8_t address[BT_ADDRESS_LEN];
        if (parse_hex(cmd + 8, address, BT_ADDRESS_LEN))
            connect(address);
        else
            bt_printf("not an address");
    }
    else if (!strcmp(cmd, "forget"))
    {
        while (paired_count > 0)
            forget(paired[0].device.address);
    }
    else if (!strncmp(cmd, "forget ", 7))
    {
        uint8_t address[BT_ADDRESS_LEN];
        if (parse_hex(cmd + 7, address, BT_ADDRESS_LEN))
            forget(address);
        else
            bt_printf("not an address");
    }
    else
    {
        bt_printf("on off scan connect [<address>] disconnect "
                  "forget [<address>] status");
    }
}

void bluetooth_command(const char *cmd)
{
    if (command_pending || !running)
        return;
    strlcpy(command, cmd, sizeof(command));
    command_pending = true;
    queue_post(&queue, EV_COMMAND, 0);
}

void bluetooth_power_off(void)
{
    gpio_put(GPIO_RADIO_ON, 0);
    SIO_GPIO_OE_CLR(0) = 1u << GPIO_RADIO_CS;
    RP_SET(RESETS_RESET) = RESET_PIO0;
}

/*
 * The Bluetooth thread. While the radio is off, it only waits for commands.
 * Otherwise it repeats these steps in each kernel tick:
 *
 * 1. Run a command, if there is one.
 * 2. If the radio must be off, start the shutdown.
 * 3. If the start or the shutdown takes too long, stop it by force.
 * 4. If the radio has stopped, clean up and switch to the DAC.
 * 5. Call bt_source_run() and update the output.
 */
static void bluetooth_thread(void)
{
    struct queue_event ev;

    while (1)
    {
        if (radio == RADIO_OFF)
            queue_wait(&queue, &ev);
        else
            queue_wait_w_tmo(&queue, &ev, 1);

        if (ev.id == EV_COMMAND)
        {
            run_command(command);
            command_pending = false;
        }

        if (radio == RADIO_ON && off_requested)
        {
            set_radio(RADIO_STOPPING);
            bt_source_shutdown();
        }
        if ((radio == RADIO_STARTING || radio == RADIO_STOPPING) &&
            TIME_AFTER(current_tick, radio_changed + RADIO_TIMEOUT))
        {
            bt_printf("the radio does not answer");
            radio = RADIO_STOPPED;
        }

        if (radio == RADIO_STOPPED)
        {
            connected = connecting = scanning = false;
            device_volume = -1;
            bt_source_stop();
            if (pcm_current_sink() == PCM_SINK_BLUETOOTH)
                switch_output(false);
            radio = RADIO_OFF;
            bt_printf("off");
        }
        if (radio != RADIO_OFF)
        {
            bt_source_run();
            update_output();
        }
    }
}

/* Rockbox calls this once during the start. Creates the Bluetooth thread. */
static void sink_postinit(void)
{
    queue_init(&queue, true);
    running = true;
    create_thread(bluetooth_thread, thread_stack, sizeof(thread_stack), 0,
                  "bluetooth" IF_PRIO(, PRIORITY_REALTIME) IF_COP(, CPU));
}

static const unsigned long sample_rates[] = { BT_SAMPLE_RATE };

struct pcm_sink bluetooth_pcm_sink =
{
    .caps = {
        .samprs       = sample_rates,
        .num_samprs   = ARRAYLEN(sample_rates),
        .default_freq = 0,
        .volume_type  = PCM_SINK_SWVOL,
    },
    .ops = {
        .init     = sink_nop,
        .postinit = sink_postinit,
        .set_freq = sink_set_freq,
        .lock     = sink_lock,
        .unlock   = sink_unlock,
        .play     = sink_play,
        .stop     = sink_stop,
    },
};
