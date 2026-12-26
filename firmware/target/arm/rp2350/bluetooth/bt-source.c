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
 * Bluetooth headphones, the BTstack part. It searches for headphones, pairs
 * with them, connects to them, sends audio and receives their buttons.
 *
 * Bluetooth terms in this file:
 * - HCI (host controller interface): the interface to the radio chip.
 * - GAP (generic access profile): search and pairing.
 * - A2DP (advanced audio distribution profile): the music stream. The player
 *   is the "source".
 * - AVDTP: the protocol that A2DP uses for the stream.
 * - AVRCP (audio/video remote control profile): buttons, volume and playback
 *   state.
 * - SBC (subband codec): the audio codec that all headphones support.
 * - SDP (service discovery protocol): tells other devices which profiles the
 *   player has.
 * - cid: the number of a connection in BTstack. 0 means no connection.
 *
 * BTstack calls the *_handler() functions for each event. BTstack defines
 * their arguments: type of the packet, channel, the packet and its size.
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "btstack.h"
#include "cyw43.h"
#include "pico/btstack_hci_transport_cyw43.h"
#include "bt-port.h"

#define MAX_BACKLOG_MS  200             /* drop audio that is later */
#define SCAN_UNITS      8               /* search time, unit 1.28 s */
#define COD_AUDIO_VIDEO 0x0400          /* major device class */
#define COD_MAJOR_MASK  0x1f00
#define COD_SELF        0x20041c        /* portable audio device */
#define SLEEP_CHECK_MS  50              /* interval in bt_source_run() */
#define REQUEST_TIMEOUT_MS 2000         /* to start or stop the stream */
#define AVRCP_WAIT_MS   2000
#define MAX_BITPOOL     53              /* "high quality" in A2DP */
#define MAX_PAYLOAD     1030

static btstack_packet_callback_registration_t hci_registration;
static bool ready, scanning, closing;

/* Pairing is only allowed for a connection that the user has started.
 * Otherwise any device in range could pair with the player. */
static bool may_pair;

static uint16_t a2dp_cid, avrcp_cid;
static hci_con_handle_t link_handle;
static bd_addr_t link_address;
static uint32_t avrcp_wait;                 /* start of the wait for the AVRCP
                                             * connection, 0 = no wait */
static uint8_t local_seid;
static bool stream_open, streaming;
static uint32_t requested;                  /* last start or stop, 0 = none */
static bool playing;                        /* known to the headphones */
static bool volume_refused;                 /* the headphones report their volume,
                                             * but do not let the player set it */

static const btstack_sbc_encoder_t *encoder;
static btstack_sbc_encoder_bluedroid_t encoder_state;
static int frame_size, frame_samples;       /* one SBC frame: bytes, samples */

/* The next audio packet. The first byte is the number of SBC frames. The
 * frames follow. */
static uint8_t payload[1 + MAX_PAYLOAD];
static int payload_size, payload_limit;     /* both without the first byte */
static bool send_requested;                 /* the packet is full */
static uint32_t rtp_time;                   /* time stamp in samples */

/* The amount of audio that must be encoded now: owed_us, calculated at the
 * time last_us */
static uint32_t last_us, owed_us;
static struct bt_stats stats;

/* The SBC settings that the player supports. The headphones select from
 * them. */
static uint8_t sbc_capabilities[] =
{
    /* All headphones must support this sample rate */
    (AVDTP_SBC_44100 << 4) | AVDTP_SBC_JOINT_STEREO | AVDTP_SBC_STEREO,
    0xff,                                   /* all lengths and subbands */
    2, MAX_BITPOOL
};
static uint8_t sbc_configuration[4];
static uint8_t sdp_source[150], sdp_target[200], sdp_controller[200];

static void report(const char *what, uint8_t status)
{
    if (status == ERROR_CODE_SUCCESS)
        bt_printf("%s: ok", what);
    else
        bt_printf("%s: error 0x%02x", what, status);
}

/* Sends the audio packet. BTstack calls for this when it has space. */
static void send_payload(void)
{
    int frames = payload_size / frame_size;

    send_requested = false;
    if (!frames)
        return;
    payload[0] = frames;
    a2dp_source_stream_send_media_payload_rtp(a2dp_cid, local_seid, 0, rtp_time,
                                              payload, 1 + payload_size);
    rtp_time += frames * frame_samples;
    payload_size = 0;
    stats.packets++;
}

/*
 * Encodes and sends audio in real time. The headphones cannot ask for data, so
 * the clock of the player controls the speed.
 *
 * 1. Add the time since the last call to owed_us.
 * 2. If the radio is more than MAX_BACKLOG_MS late, drop the late audio.
 * 3. Encode frames until owed_us is used up or the packet is full.
 * 4. If the packet is full, ask BTstack to send it. BTstack then causes the
 *    call of send_payload().
 */
static void send_audio(void)
{
    uint32_t now = bt_port_us();
    owed_us += now - last_us;
    last_us = now;

    if (owed_us / 1000 > stats.max_backlog_ms)
        stats.max_backlog_ms = owed_us / 1000;
    if (owed_us > MAX_BACKLOG_MS * 1000)
    {
        stats.dropped_ms += owed_us / 1000;
        owed_us = 0;
    }
    if (send_requested)
        return;

    const uint32_t frame_us = frame_samples * 1000000ull / BT_SAMPLE_RATE;
    int16_t pcm[128 * 2];

    while (owed_us >= frame_us && payload_size + frame_size <= payload_limit)
    {
        bt_fill(pcm, frame_samples);
        uint32_t start = bt_port_us();
        encoder->encode_signed_16(&encoder_state, pcm, &payload[1 + payload_size]);
        stats.encode_us += bt_port_us() - start;
        stats.frames++;
        if (encoder->sbc_buffer_length(&encoder_state) != frame_size)
            stats.bad_size++;
        payload_size += frame_size;
        owed_us -= frame_us;
    }

    if (payload_size + frame_size > payload_limit)
    {
        send_requested = true;
        a2dp_source_stream_endpoint_request_can_send_now(a2dp_cid, local_seid);
    }
}

/* Starts or stops the audio data. Call it after the headphones have accepted
 * the start or the stop. */
static void stream_run(bool run)
{
    streaming = run;
    requested = 0;
    payload_size = 0;
    send_requested = false;
    if (!run)
        return;

    /* A packet can contain at most 15 frames, because the number of frames has
     * 4 bits */
    payload_limit = btstack_min(a2dp_max_media_payload_size(a2dp_cid, local_seid) - 1,
                                MAX_PAYLOAD);
    payload_limit = btstack_min(payload_limit, 15 * frame_size);
    last_us = bt_port_us();
    owed_us = 0;
}

/* Handles the events of the radio, the search and the pairing */
static void hci_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    bd_addr_t address;
    (void)channel; (void)size;

    if (type != HCI_EVENT_PACKET)
        return;

    switch (hci_event_packet_get_type(packet))
    {
    case BTSTACK_EVENT_STATE:
        if (btstack_event_state_get_state(packet) == HCI_STATE_WORKING)
        {
            gap_local_bd_addr(address);
            bt_printf("radio: running, address %s", bd_addr_to_str(address));
            ready = true;
            bt_event(BT_READY);
        }
        else if (closing && btstack_event_state_get_state(packet) == HCI_STATE_OFF)
        {
            bt_event(BT_OFF);
        }
        break;

    case GAP_EVENT_INQUIRY_RESULT:
    {
        uint32_t cod = gap_event_inquiry_result_get_class_of_device(packet);
        char name[BT_NAME_LEN] = "";
        int rssi = 0;

        gap_event_inquiry_result_get_bd_addr(packet, address);
        if (gap_event_inquiry_result_get_rssi_available(packet))
            rssi = (int8_t)gap_event_inquiry_result_get_rssi(packet);
        if (gap_event_inquiry_result_get_name_available(packet))
            snprintf(name, sizeof(name), "%.*s",
                     gap_event_inquiry_result_get_name_len(packet),
                     (const char *)gap_event_inquiry_result_get_name(packet));
        bt_found(address, name, rssi, (cod & COD_MAJOR_MASK) == COD_AUDIO_VIDEO);
        break;
    }

    case GAP_EVENT_INQUIRY_COMPLETE:
        if (scanning)
            bt_event(BT_SCAN_DONE);
        scanning = false;
        break;

    case HCI_EVENT_PIN_CODE_REQUEST:
        hci_event_pin_code_request_get_bd_addr(packet, address);
        bt_printf("pairing: PIN asked for, %s", may_pair ? "trying 0000" : "refused");
        if (may_pair)
            gap_pin_code_response(address, "0000");
        else
            gap_pin_code_negative(address);
        break;

    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        /* The standard asks the user to compare numbers on both devices.
         * Headphones have no display, so accept the numbers. */
        hci_event_user_confirmation_request_get_bd_addr(packet, address);
        bt_printf("pairing: %s", may_pair ? "accepted" : "refused");
        if (may_pair)
            gap_ssp_confirmation_response(address);
        else
            gap_ssp_confirmation_negative(address);
        break;

    case HCI_EVENT_SIMPLE_PAIRING_COMPLETE:
        report("pairing", hci_event_simple_pairing_complete_get_status(packet));
        break;

    case HCI_EVENT_DISCONNECTION_COMPLETE:
        bt_printf("link: closed, reason 0x%02x",
               hci_event_disconnection_complete_get_reason(packet));
        break;
    }
}

/* Sets up the SBC encoder with the settings that the headphones have
 * selected */
static void configure_encoder(const uint8_t *packet)
{
    int mode = a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet);
    int blocks = a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
    int subbands = a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
    int bitpool = a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);
    int allocation = a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet);

    encoder = btstack_sbc_encoder_bluedroid_init_instance(&encoder_state);
    encoder->configure(&encoder_state, SBC_MODE_STANDARD, blocks, subbands,
                       (btstack_sbc_allocation_method_t)(allocation - 1),
                       BT_SAMPLE_RATE, bitpool,
                       mode == AVDTP_CHANNEL_MODE_JOINT_STEREO ?
                           SBC_CHANNEL_MODE_JOINT_STEREO : SBC_CHANNEL_MODE_STEREO);

    /* Calculate the frame size with the formula from the A2DP specification.
     * The encoder reports the size only after the first frame, which is too
     * late. */
    frame_samples = blocks * subbands;
    frame_size = 4 + subbands +
        (blocks * bitpool + (mode == AVDTP_CHANNEL_MODE_JOINT_STEREO ? subbands : 0) + 7) / 8;
    bt_printf("codec: SBC, %s, %d blocks, %d subbands, bitpool %d, %d kbit/s",
              mode == AVDTP_CHANNEL_MODE_JOINT_STEREO ? "joint stereo" : "stereo",
              blocks, subbands, bitpool,
              frame_size * 8 * BT_SAMPLE_RATE / frame_samples / 1000);
}

/*
 * Handles the events of the A2DP connection. They come in this order:
 *
 * 1. SIGNALING_CONNECTION_ESTABLISHED, also after a failure.
 * 2. MEDIA_CODEC_SBC_CONFIGURATION: the selected SBC settings.
 * 3. STREAM_ESTABLISHED: ready to play.
 * 4. STREAM_STARTED and STREAM_SUSPENDED: for each start and stop.
 * 5. STREAM_RELEASED, then SIGNALING_CONNECTION_RELEASED.
 */
static void a2dp_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    uint8_t status;
    (void)channel; (void)size;

    if (type != HCI_EVENT_PACKET ||
        hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META)
        return;

    switch (hci_event_a2dp_meta_get_subevent_code(packet))
    {
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
        status = a2dp_subevent_signaling_connection_established_get_status(packet);
        report("connect", status);
        a2dp_cid = status == ERROR_CODE_SUCCESS ?
            a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet) : 0;
        if (a2dp_cid)
        {
            link_handle = a2dp_subevent_signaling_connection_established_get_con_handle(packet);
            a2dp_subevent_signaling_connection_established_get_bd_addr(packet, link_address);
            bt_connecting(link_address);
        }
        else
        {
            may_pair = false;
            bt_event(BT_DISCONNECTED);
        }
        break;

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
        configure_encoder(packet);
        break;

    case A2DP_SUBEVENT_SIGNALING_DELAY_REPORT:
        bt_printf("headphones: delay %d ms",
               a2dp_subevent_signaling_delay_report_get_delay_100us(packet) / 10);
        break;

    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        status = a2dp_subevent_stream_established_get_status(packet);
        report("stream", status);
        stream_open = status == ERROR_CODE_SUCCESS;
        may_pair = false;
        if (stream_open)
        {
            avrcp_wait = bt_port_ms() | 1;
            bt_event(BT_CONNECTED);
        }
        else if (a2dp_cid)
            a2dp_source_disconnect(a2dp_cid);
        break;

    case A2DP_SUBEVENT_STREAM_STARTED:
        bt_printf("stream: playing");
        stream_run(true);
        break;

    case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
        if (streaming)
            send_payload();
        break;

    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        bt_printf("stream: paused");
        stream_run(false);
        break;

    case A2DP_SUBEVENT_STREAM_RELEASED:
        bt_printf("stream: closed");
        stream_run(false);
        stream_open = false;
        break;

    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        bt_printf("connection: closed");
        stream_run(false);
        stream_open = false;
        a2dp_cid = 0;
        avrcp_wait = 0;
        may_pair = false;
        /* Close the radio link to the headphones too. Otherwise it stays open
         * for some seconds, and a new connection would use it without a
         * pairing check. This would be wrong if the user has just deleted the
         * pairing. */
        gap_disconnect(link_handle);
        bt_event(BT_DISCONNECTED);
        break;
    }
}

static avrcp_playback_status_t playback_status(void)
{
    return playing ? AVRCP_PLAYBACK_STATUS_PLAYING : AVRCP_PLAYBACK_STATUS_PAUSED;
}

/* Handles the events of the AVRCP connection: buttons, requests for the
 * playback state, and volume changes on the headphones */
static void avrcp_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET ||
        hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META)
        return;

    switch (packet[2])
    {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
        report("remote control", avrcp_subevent_connection_established_get_status(packet));
        if (avrcp_subevent_connection_established_get_status(packet) != ERROR_CODE_SUCCESS)
            break;
        avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
        volume_refused = false;
        avrcp_target_support_event(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
        avrcp_target_set_playback_status(avrcp_cid, playback_status());
        avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
        avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_BATT_STATUS_CHANGED);
        break;

    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        avrcp_cid = 0;
        bt_volume(-1);
        break;

    case AVRCP_SUBEVENT_OPERATION:
    {
        int operation = avrcp_subevent_operation_get_operation_id(packet);
        if (!avrcp_subevent_operation_get_button_pressed(packet))
            break;
        bt_printf("headphones: button %s", avrcp_operation2str(operation));
        switch (operation)
        {
        case AVRCP_OPERATION_ID_PLAY:     bt_event(BT_BUTTON_PLAY);  break;
        case AVRCP_OPERATION_ID_PAUSE:    bt_event(BT_BUTTON_PAUSE); break;
        case AVRCP_OPERATION_ID_STOP:     bt_event(BT_BUTTON_STOP);  break;
        case AVRCP_OPERATION_ID_FORWARD:  bt_event(BT_BUTTON_NEXT);  break;
        case AVRCP_OPERATION_ID_BACKWARD: bt_event(BT_BUTTON_PREV);  break;
        }
        break;
    }

    case AVRCP_SUBEVENT_PLAY_STATUS_QUERY:
        avrcp_target_play_status(avrcp_cid, 0, 0, playback_status());
        break;

    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
        if (!volume_refused)
            bt_volume(avrcp_subevent_notification_volume_changed_get_absolute_volume(packet));
        break;

    case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE:
        if (avrcp_subevent_set_absolute_volume_response_get_command_type(packet) !=
            AVRCP_CTYPE_RESPONSE_ACCEPTED)
        {
            volume_refused = true;
            bt_volume(-1);
        }
        break;
    }
}

/*
 * The run loop. It calls the parts of BTstack that have work to do. Each
 * system needs its own run loop. BTstack provides most of the functions for
 * this one. bt_source_run() does the work.
 */
static bool poll_radio, poll_sources;   /* work for bt_source_run() */
static uint32_t radio_checked;          /* time of the last poll, in ms */

static void set_timer(btstack_timer_source_t *ts, uint32_t timeout_ms)
{
    ts->timeout = bt_port_ms() + timeout_ms + 1;
}

static void poll_data_sources(void)
{
    poll_sources = true;
}

static const btstack_run_loop_t run_loop =
{
    .init                          = btstack_run_loop_base_init,
    .add_data_source               = btstack_run_loop_base_add_data_source,
    .remove_data_source            = btstack_run_loop_base_remove_data_source,
    .enable_data_source_callbacks  = btstack_run_loop_base_enable_data_source_callbacks,
    .disable_data_source_callbacks = btstack_run_loop_base_disable_data_source_callbacks,
    .set_timer                     = set_timer,
    .add_timer                     = btstack_run_loop_base_add_timer,
    .remove_timer                  = btstack_run_loop_base_remove_timer,
    .dump_timer                    = btstack_run_loop_base_dump_timer,
    .get_time_ms                   = bt_port_ms,
    .poll_data_sources_from_irq    = poll_data_sources,
    .execute_on_main_thread        = btstack_run_loop_base_add_callback,
};

/* The radio driver calls this when it needs a poll. func is always
 * cyw43_poll(). */
void cyw43_schedule_internal_poll_dispatch(void (*func)(void))
{
    (void)func;
    poll_radio = true;
}

void bt_source_run(void)
{
    /* Most headphones open the AVRCP connection. Wait, so that the two sides do
     * not start at the same time. */
    if (avrcp_wait && bt_port_ms() - avrcp_wait >= AVRCP_WAIT_MS)
    {
        avrcp_wait = 0;
        if (!avrcp_cid)
        {
            uint8_t status = avrcp_connect(link_address, NULL);
            if (status != ERROR_CODE_SUCCESS)
                report("remote control", status);
        }
    }

    /* The driver counts polls without work in cyw43_sleep. At 0, it lets the
     * radio sleep. So poll regularly until the radio sleeps. */
    if (cyw43_sleep && bt_port_ms() - radio_checked >= SLEEP_CHECK_MS)
        poll_radio = true;

    if (cyw43_poll && (poll_radio || cyw43_hal_pin_read(CYW43_PIN_WL_HOST_WAKE)))
    {
        poll_radio = false;
        radio_checked = bt_port_ms();
        if (cyw43_sleep)
            cyw43_sleep--;
        cyw43_poll();
    }
    if (poll_sources)
    {
        poll_sources = false;
        btstack_run_loop_base_poll_data_sources();
    }
    btstack_run_loop_base_execute_callbacks();
    btstack_run_loop_base_process_timers(bt_port_ms());

    if (streaming)
        send_audio();
}

/* Link keys of paired headphones. BTstack uses these functions.
 * bluetooth-rp2350.c stores the keys. */
static void link_keys_nop(void)
{
}

static void link_keys_set_local(bd_addr_t address)
{
    (void)address;
}

static int link_keys_get(bd_addr_t address, link_key_t key, link_key_type_t *type)
{
    uint8_t t;
    if (!bt_key_get(address, key, &t))
        return 0;
    *type = t;
    return 1;
}

/* Decides if a device can connect to the player. Only paired devices can.
 * Headphones connect by themselves when the user switches them on. */
static int accept_connection(bd_addr_t address, hci_link_type_t link_type)
{
    uint8_t key[BT_KEY_LEN], type;
    return link_type == HCI_LINK_TYPE_ACL && bt_key_get(address, key, &type);
}

static void link_keys_put(bd_addr_t address, link_key_t key, link_key_type_t type)
{
    bt_key_put(address, key, type);
}

static void link_keys_delete(bd_addr_t address)
{
    bt_key_delete(address);
}

/* BTstack requires these three functions to list all keys. The player does not
 * use them. */
static int link_keys_iterator_init(btstack_link_key_iterator_t *it)
{
    (void)it;
    return 0;
}

static int link_keys_iterator_next(btstack_link_key_iterator_t *it, bd_addr_t address,
                                   link_key_t key, link_key_type_t *type)
{
    (void)it; (void)address; (void)key; (void)type;
    return 0;
}

static void link_keys_iterator_done(btstack_link_key_iterator_t *it)
{
    (void)it;
}

static const btstack_link_key_db_t link_keys =
{
    .open              = link_keys_nop,
    .set_local_bd_addr = link_keys_set_local,
    .close             = link_keys_nop,
    .get_link_key      = link_keys_get,
    .put_link_key      = link_keys_put,
    .delete_link_key   = link_keys_delete,
    .iterator_init     = link_keys_iterator_init,
    .iterator_get_next = link_keys_iterator_next,
    .iterator_done     = link_keys_iterator_done,
};

/* Prints the error messages of BTstack. Ignores all other log messages. */
static void log_message(int level, const char *format, va_list args)
{
    char text[120];
    (void)level;
    vsnprintf(text, sizeof(text), format, args);
    bt_printf("%s", text);
}

static void ignore_packet(uint8_t type, uint8_t in, uint8_t *packet, uint16_t len)
{
    (void)type; (void)in; (void)packet; (void)len;
}

static void ignore_reset(void)
{
}

static const hci_dump_t error_log =
{
    .reset       = ignore_reset,
    .log_packet  = ignore_packet,
    .log_message = log_message,
};

/*
 * Starts BTstack and the radio, see bt-port.h. BTstack requires this order:
 *
 * 1. Radio driver, run loop and HCI.
 * 2. GAP: who can find the player and who can connect to it.
 * 3. A2DP, for the music.
 * 4. AVRCP: the "target" receives buttons, the "controller" sends the volume.
 * 5. SDP, with one record for each of these profiles.
 * 6. Radio on. The event BT_READY follows.
 */
bool bt_source_start(void)
{
    ready = scanning = closing = may_pair = false;
    a2dp_cid = avrcp_cid = 0;
    avrcp_wait = 0;
    stream_open = streaming = false;
    requested = 0;

    cyw43_init(&cyw43_state);
    btstack_memory_init();
    btstack_run_loop_init(&run_loop);
    hci_dump_init(&error_log);
    hci_init(hci_transport_cyw43_instance(), NULL);
    hci_set_link_key_db(&link_keys);

    /* Other devices cannot find the player. Only paired headphones can
     * connect. */
    gap_discoverable_control(0);
    gap_connectable_control(1);
    gap_register_classic_connection_filter(accept_connection);
    gap_set_local_name("Rockbox");
    gap_set_class_of_device(COD_SELF);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    hci_set_master_slave_policy(HCI_ROLE_MASTER);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);

    l2cap_init();
    /* A2DP */
    a2dp_source_init();
    a2dp_source_register_packet_handler(a2dp_handler);
    avdtp_stream_endpoint_t *endpoint = a2dp_source_create_stream_endpoint(
        AVDTP_AUDIO, AVDTP_CODEC_SBC, sbc_capabilities, sizeof(sbc_capabilities),
        sbc_configuration, sizeof(sbc_configuration));
    if (!endpoint)
        return false;
    avdtp_set_preferred_sampling_frequency(endpoint, 44100);
    local_seid = avdtp_local_seid(endpoint);
    avdtp_source_register_delay_reporting_category(local_seid);

    /* AVRCP */
    avrcp_init();
    avrcp_register_packet_handler(avrcp_handler);
    avrcp_target_init();
    avrcp_target_register_packet_handler(avrcp_handler);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(avrcp_handler);

    /* SDP */
    sdp_init();
    a2dp_source_create_sdp_record(sdp_source, sdp_create_service_record_handle(),
                                  AVDTP_SOURCE_FEATURE_MASK_PLAYER, NULL, NULL);
    sdp_register_service(sdp_source);
    avrcp_target_create_sdp_record(sdp_target, sdp_create_service_record_handle(),
                                   AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER, NULL, NULL);
    sdp_register_service(sdp_target);
    avrcp_controller_create_sdp_record(sdp_controller, sdp_create_service_record_handle(),
                                       AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER, NULL, NULL);
    sdp_register_service(sdp_controller);

    hci_registration.callback = hci_handler;
    hci_add_event_handler(&hci_registration);
    return hci_power_control(HCI_POWER_ON) == 0;
}

void bt_source_shutdown(void)
{
    closing = true;
    stream_run(false);
    hci_power_control(HCI_POWER_OFF);
}

void bt_source_stop(void)
{
    hci_close();
    a2dp_source_deinit();
    avrcp_controller_deinit();
    avrcp_target_deinit();
    avrcp_deinit();
    sdp_deinit();
    l2cap_deinit();
    btstack_run_loop_deinit();
    btstack_memory_deinit();

    cyw43_deinit(&cyw43_state);
    /* cyw43_deinit() does not cut the power if the start of the radio has
     * failed */
    cyw43_hal_pin_low(CYW43_PIN_WL_REG_ON);
    ready = false;
}

void bt_source_scan(void)
{
    if (!ready)
        return;
    scanning = gap_inquiry_start(SCAN_UNITS) == ERROR_CODE_SUCCESS;
    if (!scanning)
        bt_event(BT_SCAN_DONE);
}

void bt_source_connect(const uint8_t *address)
{
    bd_addr_t copy;

    if (scanning)
    {
        gap_inquiry_stop();
        scanning = false;
        bt_event(BT_SCAN_DONE);
    }
    memcpy(copy, address, sizeof(copy));
    may_pair = true;
    uint8_t status = a2dp_source_establish_stream(copy, &a2dp_cid);
    if (status != ERROR_CODE_SUCCESS)
    {
        report("connect", status);
        may_pair = false;
        bt_event(BT_DISCONNECTED);
    }
}

void bt_source_disconnect(void)
{
    if (avrcp_cid)
        avrcp_disconnect(avrcp_cid);
    if (a2dp_cid)
        a2dp_source_disconnect(a2dp_cid);
}

void bt_source_play(bool play)
{
    uint32_t now = bt_port_ms() | 1;    /* 0 means "no request" */

    if (!stream_open || play == streaming ||
        (requested && now - requested < REQUEST_TIMEOUT_MS))
        return;

    requested = now;
    uint8_t status = play ? a2dp_source_start_stream(a2dp_cid, local_seid) :
                            a2dp_source_pause_stream(a2dp_cid, local_seid);
    if (status != ERROR_CODE_SUCCESS)
        report(play ? "play" : "pause", status);
}

bool bt_source_streaming(void)
{
    return streaming;
}

void bt_source_show_playing(bool now_playing)
{
    if (playing == now_playing)
        return;
    playing = now_playing;
    if (avrcp_cid)
        avrcp_target_set_playback_status(avrcp_cid, playback_status());
}

bool bt_source_set_volume(int volume)
{
    return avrcp_cid &&
           avrcp_controller_set_absolute_volume(avrcp_cid, volume) == ERROR_CODE_SUCCESS;
}

void bt_source_get_stats(struct bt_stats *out)
{
    *out = stats;
    stats.max_backlog_ms = 0;
}
