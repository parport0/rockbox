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

#ifdef HAVE_USB_CONSOLE

#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "button.h"
#include "lcd.h"
#include "pcm-target.h"
#include "powermgmt.h"
#include "version.h"
#include "nvic-arm.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"
#ifdef HAVE_BLUETOOTH
#include "bluetooth/bluetooth-rp2350.h"
#endif
#include "usb-receive-rp2350.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * USB console: the driver for the USB controller and the commands of the
 * console.
 *
 * "Data sheet" in this file means the RP2350 data sheet. The USB controller is
 * in section 12.7.
 *
 * The player is a USB device of the class CDC (communications device class).
 * The computer shows it as a serial port. The device has three endpoints:
 * - Endpoint 0: control requests of the computer, for example to identify the
 *   device. Every USB device has it.
 * - EP_NOTIFY: the class CDC requires it. This driver never sends data on it.
 * - EP_DATA: the text of the console, in both directions.
 *
 * Names in this file, as in the USB specification:
 * - IN: from the player to the computer.
 * - OUT: from the computer to the player.
 * - PID: a bit that changes with each packet of an endpoint. It shows if a
 *   packet is a repeated one.
 *
 * Almost all work happens in the interrupt handler, also the commands.
 */

/* USB IDs for tests, from pid.codes. A product needs its own IDs. */
#define USB_VENDOR_ID       0x1209
#define USB_PRODUCT_ID      0x0001

#define PACKET_SIZE         64
#define EP_NOTIFY           1       /* IN, sends no data */
#define EP_DATA             2       /* IN and OUT */

/* Addresses of the endpoint buffers in the memory of the USB controller */
#define EP0_BUF             0x100
#define NOTIFY_BUF          0x180
#define DATA_IN_BUF         0x1c0
#define DATA_OUT_BUF        0x200

/* Requests to endpoint 0. The requests with CDC in the name are for the serial
 * port. */
#define REQ_GET_STATUS          0x00
#define REQ_CLEAR_FEATURE       0x01
#define REQ_SET_FEATURE         0x03
#define REQ_SET_ADDRESS         0x05
#define REQ_GET_DESCRIPTOR      0x06
#define REQ_GET_CONFIGURATION   0x08
#define REQ_SET_CONFIGURATION   0x09
#define REQ_GET_INTERFACE       0x0a
#define REQ_SET_INTERFACE       0x0b
#define REQ_CDC_SET_LINE_CODING 0x20
#define REQ_CDC_GET_LINE_CODING 0x21
#define REQ_CDC_SET_LINE_STATE  0x22
#define REQ_CDC_SEND_BREAK      0x23

#define WORD(x)             ((x) & 0xff), ((x) >> 8)

static const uint8_t device_descriptor[] =
{
    18, 1, WORD(0x0200), 2, 0, 0, PACKET_SIZE,
    WORD(USB_VENDOR_ID), WORD(USB_PRODUCT_ID), WORD(0x0100), 1, 2, 3, 1
};

static const uint8_t config_descriptor[] =
{
    9, 2, WORD(67), 2, 1, 0, 0x80, 250,         /* 500 mA, for the charger */
    /* control interface: CDC, abstract control model */
    9, 4, 0, 0, 1, 2, 2, 0, 0,
    5, 0x24, 0, WORD(0x0110),                   /* header */
    5, 0x24, 1, 0, 1,                           /* call management */
    4, 0x24, 2, 2,                              /* line coding and state */
    5, 0x24, 6, 0, 1,                           /* union */
    7, 5, 0x80 | EP_NOTIFY, 3, WORD(8), 255,
    /* data interface */
    9, 4, 1, 0, 2, 0x0a, 0, 0, 0,
    7, 5, 0x80 | EP_DATA, 2, WORD(PACKET_SIZE), 0,
    7, 5, EP_DATA, 2, WORD(PACKET_SIZE), 0,
};

static const char *const strings[] = { "Rockbox", MODEL_NAME " console", "1" };

/*
 * The current request to endpoint 0.
 *
 * A request has up to three stages:
 * 1. Setup: the computer sends a packet that describes the request.
 * 2. Data (optional): one or more packets in one direction.
 * 3. Status: an empty packet in the other direction.
 */
static struct
{
    const uint8_t *data;    /* the data that is not sent yet */
    int left;
    bool zero_packet;       /* send an empty packet after the data */
    bool in_data;           /* the data stage is IN */
    bool line_coding;       /* next OUT packet: data of SET_LINE_CODING */
    uint8_t pid;
    uint8_t address;        /* valid after the status stage */
    uint8_t buf[PACKET_SIZE];
} ep0;

/*
 * configured: the computer has configured the device
 * port_open:  a program on the computer has opened the serial port
 */
static bool initialized, configured, port_open;
static bool in_busy;            /* an IN packet of EP_DATA is not sent yet */
static bool out_held;           /* the computer must wait */
static uint8_t in_pid, out_pid;

/*
 * Speed (115200 baud) and format of the serial port. The computer can change
 * them. They have no effect, because there is no real serial port.
 */
static uint8_t line_coding[7] = { 0x00, 0xc2, 0x01, 0x00, 0, 0, 8 };

/*
 * Ring buffer for the output of the console.
 *
 * log_head is the number of bytes written since the start. log_tail is the
 * number of bytes sent since the start. The position in the buffer is the
 * number modulo USB_CONSOLE_LOG_SIZE.
 */
static char log_buf[USB_CONSOLE_LOG_SIZE];
static uint32_t log_head, log_tail;

/* Binary data that follows the text output. It is sent when log_tail reaches
 * dump_at. */
static const uint8_t *dump;
static uint32_t dump_left, dump_at;

static char line[160];
static unsigned int line_length;

/* The button that the "key" command holds down, and the end time */
static int key_mask;
static long key_end;

/*
 * Copy data to and from the memory of the USB controller, one byte at a time.
 * memcpy() can make unaligned accesses, and these cause a fault in this
 * memory.
 */
static void usb_ram_write(uint32_t offset, const uint8_t *src, int count)
{
    volatile uint8_t *dst = (volatile uint8_t *)(USB_DPRAM_BASE + offset);
    while (count-- > 0)
        *dst++ = *src++;
}

static void usb_ram_read(uint8_t *dst, uint32_t offset, int count)
{
    const volatile uint8_t *src =
        (const volatile uint8_t *)(USB_DPRAM_BASE + offset);
    while (count-- > 0)
        *dst++ = *src++;
}

/*
 * Gives a buffer to the USB controller, which then sends it or receives data
 * into it.
 *
 * This needs two writes with a pause between them. The controller runs at
 * 48 MHz, slower than the processor. The AVAILABLE bit must arrive last (data
 * sheet, section 12.7.3.7.1).
 *
 * ctrl:  buffer control register
 * value: USB_BUF_* bits and the number of bytes
 */
static void arm_buffer(volatile uint32_t *ctrl, uint32_t value)
{
    *ctrl = value;
    arm_dsb();
    for (int i = 0; i < 12; ++i)
        asm volatile ("nop");
    *ctrl = value | USB_BUF_AVAILABLE;
}

/* Endpoint 0 */

/* Sends the next packet of the data stage */
static void ep0_send_packet(void)
{
    int count = MIN(ep0.left, PACKET_SIZE);
    usb_ram_write(EP0_BUF, ep0.data, count);
    ep0.data += count;
    ep0.left -= count;
    if (count < PACKET_SIZE)
        ep0.zero_packet = false;

    arm_buffer(&USB_BUF_CTRL_IN(0),
               USB_BUF_FULL | (ep0.pid ? USB_BUF_DATA1 : 0) | count);
    ep0.pid ^= 1;
}

/*
 * Sends the answer to a request. If the answer needs more than one packet,
 * ep0_in_done() sends the rest.
 *
 * data:  the answer. It must stay valid until it is sent.
 * count: size of the answer in bytes
 * max:   the size that the computer asked for. 0 sends only the empty packet
 *        of the status stage.
 */
static void ep0_reply(const void *data, int count, int max)
{
    ep0.data = data;
    ep0.left = MIN(count, max);
    ep0.zero_packet = count < max && count % PACKET_SIZE == 0;
    ep0.in_data = max > 0;
    ep0_send_packet();
}

/* Rejects a request (USB: STALL) */
static void ep0_stall(void)
{
    RP_SET(USB_EP_STALL_ARM) = 3;
    USB_BUF_CTRL_IN(0) = USB_BUF_STALL;
    USB_BUF_CTRL_OUT(0) = USB_BUF_STALL;
}

/*
 * Answers a request for a descriptor. Descriptors tell the computer what the
 * device is.
 *
 * type:  1 = device, 2 = configuration, 3 = string
 * index: number of the string
 * max:   the size that the computer asked for
 * Returns false if the descriptor does not exist.
 */
static bool get_descriptor(int type, unsigned int index, int max)
{
    if (type == 1)
    {
        ep0_reply(device_descriptor, sizeof(device_descriptor), max);
    }
    else if (type == 2)
    {
        ep0_reply(config_descriptor, sizeof(config_descriptor), max);
    }
    else if (type == 3 && index <= ARRAYLEN(strings))
    {
        int n = 2;
        if (index == 0)
        {
            ep0.buf[n++] = 0x09;    /* language: English (US) */
            ep0.buf[n++] = 0x04;
        }
        else
        {
            const char *s = strings[index - 1];
            while (*s && n < PACKET_SIZE)
            {
                ep0.buf[n++] = *s++;
                ep0.buf[n++] = 0;
            }
        }
        ep0.buf[0] = n;
        ep0.buf[1] = 3;
        ep0_reply(ep0.buf, n, max);
    }
    else
    {
        return false;
    }
    return true;
}

static void send_log(void);

/* Allows the computer to send the next packet to EP_DATA */
static void receive(void)
{
    arm_buffer(&USB_BUF_CTRL_OUT(EP_DATA),
               (out_pid ? USB_BUF_DATA1 : 0) | PACKET_SIZE);
    out_pid ^= 1;
}

/*
 * Starts or stops the endpoints.
 *
 * value: 1 = the computer has configured the device. 0 = stop, also used after
 *        a bus reset.
 */
static void set_configuration(int value)
{
    configured = value != 0;
    in_busy = out_held = false;
    in_pid = out_pid = 0;

    if (configured)
    {
        USB_EP_CTRL_IN(EP_NOTIFY) = USB_EP_ENABLE | USB_EP_IRQ |
                                    USB_EP_TYPE_INTERRUPT | NOTIFY_BUF;
        USB_EP_CTRL_IN(EP_DATA) = USB_EP_ENABLE | USB_EP_IRQ |
                                  USB_EP_TYPE_BULK | DATA_IN_BUF;
        USB_EP_CTRL_OUT(EP_DATA) = USB_EP_ENABLE | USB_EP_IRQ |
                                   USB_EP_TYPE_BULK | DATA_OUT_BUF;
        USB_BUF_CTRL_IN(EP_NOTIFY) = 0;
        USB_BUF_CTRL_IN(EP_DATA) = 0;
        receive();
    }
}

/* Handles the opening and closing of the serial port on the computer. When it
 * opens, the text that is still in the buffer is sent. */
static void set_line_state(bool open)
{
    if (open && !port_open)
    {
        log_tail = log_head > USB_CONSOLE_LOG_SIZE ?
                   log_head - USB_CONSOLE_LOG_SIZE : 0;
        dump_left = 0;
        line_length = 0;
    }

    if (!open)
        usb_receive_abort();
    port_open = open;
    send_log();
}

/* Handles CLEAR_FEATURE(ENDPOINT_HALT): the computer resets an endpoint after
 * an error. The PID starts at 0 again. */
static void clear_halt(int endpoint)
{
    if (endpoint == (0x80 | EP_DATA))
        in_pid = 0;
    else if (endpoint == EP_DATA)
    {
        out_pid = 0;
        receive();
    }
}

/*
 * Handles a setup packet, the first stage of a request.
 *
 * 1. Decode the packet.
 * 2. Handle the request. Requests with a data stage return here.
 * 3. For other requests, send the empty packet of the status stage. Reject
 *    unknown requests.
 */
static void handle_setup(void)
{
    uint8_t setup[8];
    usb_ram_read(setup, 0, sizeof(setup));

    const int request = setup[1];
    const int value = setup[2] | setup[3] << 8;
    const int index = setup[4] | setup[5] << 8;
    const int length = setup[6] | setup[7] << 8;
    static uint8_t reply[2];
    bool ok = true;

    ep0.pid = 1;
    ep0.line_coding = false;
    ep0.address = 0;
    USB_BUF_CTRL_OUT(0) = 0;

    /* Bits 5 and 6 are the type of the request: 0x20 = class (CDC),
     * 0x00 = standard */
    if ((setup[0] & 0x60) == 0x20)
    {
        switch (request)
        {
        case REQ_CDC_SET_LINE_CODING:
            ep0.line_coding = true;
            ep0.in_data = false;
            arm_buffer(&USB_BUF_CTRL_OUT(0), USB_BUF_DATA1 | PACKET_SIZE);
            return;
        case REQ_CDC_GET_LINE_CODING:
            ep0_reply(line_coding, sizeof(line_coding), length);
            return;
        case REQ_CDC_SET_LINE_STATE:
            set_line_state(value & 1);
            break;
        case REQ_CDC_SEND_BREAK:
            break;
        default:
            ok = false;
        }
    }
    else if ((setup[0] & 0x60) == 0)
    {
        switch (request)
        {
        case REQ_GET_DESCRIPTOR:
            if (get_descriptor(value >> 8, value & 0xff, length))
                return;
            ok = false;
            break;
        case REQ_SET_ADDRESS:
            ep0.address = value;
            break;
        case REQ_SET_CONFIGURATION:
            set_configuration(value);
            break;
        case REQ_GET_CONFIGURATION:
            reply[0] = configured;
            ep0_reply(reply, 1, length);
            return;
        case REQ_GET_STATUS:
            reply[0] = reply[1] = 0;
            ep0_reply(reply, 2, length);
            return;
        case REQ_GET_INTERFACE:
            reply[0] = 0;
            ep0_reply(reply, 1, length);
            return;
        case REQ_CLEAR_FEATURE:
            if (setup[0] == 2)
                clear_halt(index);
            break;
        case REQ_SET_FEATURE:
        case REQ_SET_INTERFACE:
            break;
        default:
            ok = false;
        }
    }
    else
    {
        ok = false;
    }

    if (ok)
        ep0_reply(NULL, 0, 0);
    else
        ep0_stall();
}

/* Endpoint 0 has sent a packet */
static void ep0_in_done(void)
{
    /* The status stage is complete, so the new address is now valid */
    if (ep0.address)
    {
        USB_ADDR_ENDP = ep0.address;
        ep0.address = 0;
    }
    else if (ep0.in_data)
    {
        if (ep0.left > 0 || ep0.zero_packet)
        {
            ep0_send_packet();
        }
        else
        {
            ep0.in_data = false;
            arm_buffer(&USB_BUF_CTRL_OUT(0), USB_BUF_DATA1);
        }
    }
}

/* Endpoint 0 has received a packet. Only SET_LINE_CODING has OUT data. */
static void ep0_out_done(void)
{
    if (ep0.line_coding)
    {
        ep0.line_coding = false;
        if ((USB_BUF_CTRL_OUT(0) & USB_BUF_LENGTH) >= sizeof(line_coding))
            usb_ram_read(line_coding, EP0_BUF, sizeof(line_coding));
        ep0_reply(NULL, 0, 0);
    }
}

/* Output */

/*
 * Sends the next packet of the text output or of the binary data.
 *
 * Does nothing if no program has opened the port, or if the last packet is not
 * sent yet. The interrupt handler calls this again after each packet.
 *
 * Call it with interrupts masked or in the interrupt handler.
 */
static void send_log(void)
{
    if (!configured || !port_open || in_busy)
        return;

    /* The buffer has overflowed. Continue with the oldest text that is still
     * there. */
    if (log_head - log_tail > USB_CONSOLE_LOG_SIZE)
        log_tail = log_head - USB_CONSOLE_LOG_SIZE;

    uint8_t packet[PACKET_SIZE];
    uint32_t limit = dump_left ? dump_at : log_head;
    int count = 0;

    /* The result is negative if newer text has already overwritten the text
     * before the binary data */
    if ((int32_t)(limit - log_tail) > 0)
    {
        while (count < PACKET_SIZE && log_tail != limit)
            packet[count++] = log_buf[log_tail++ % USB_CONSOLE_LOG_SIZE];
    }
    else if (dump_left)
    {
        count = MIN(dump_left, PACKET_SIZE);
        memcpy(packet, dump, count);
        dump += count;
        dump_left -= count;
    }

    if (count == 0)
        return;

    usb_ram_write(DATA_IN_BUF, packet, count);
    in_busy = true;
    arm_buffer(&USB_BUF_CTRL_IN(EP_DATA),
               USB_BUF_FULL | (in_pid ? USB_BUF_DATA1 : 0) | count);
    in_pid ^= 1;
}

/* Adds text to the ring buffer. Does not send it. */
static void log_write(const char *s)
{
    while (*s)
        log_buf[log_head++ % USB_CONSOLE_LOG_SIZE] = *s++;
}

void usb_console_printf(const char *fmt, ...)
{
    char text[200], stamp[16];
    uint32_t ms = usec_timer() / 1000;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    snprintf(stamp, sizeof(stamp), "[%4lu.%03lu] ", (unsigned long)ms / 1000,
             (unsigned long)ms % 1000);

    int irq = disable_irq_save();
    log_write(stamp);
    log_write(text);
    log_write("\r\n");
    if (initialized)
        send_log();
    restore_irq(irq);
}

/* Commands. They run in the interrupt handler, so they must not wait. */
static void show_threads(void)
{
    for (unsigned int i = 0; i < MAXTHREADS; ++i)
    {
        struct thread_debug_info info;
        if (thread_get_debug_info(i, &info) > 0)
            usb_console_printf("%2u %-3s prio %2d/%2d stack %3u%% %3u%% %s", i,
                               info.statusstr, info.base_priority,
                               info.current_priority, info.stack_usage_cur,
                               info.stack_usage, info.name);
    }
}

/*
 * Prints the record of the last failure from the boot guard. The numbers are
 * code addresses. "arm-none-eabi-addr2line -e rockbox.elf" converts them to
 * source lines.
 */
static void show_record(void)
{
    const struct boot_guard_record *r = boot_guard_last_failure();

    if (!r)
    {
        usb_console_printf("no failure recorded");
        return;
    }

    usb_console_printf("last failure: \"%.31s\", start %lu, %lu ms, thread %.11s",
                       r->reason, (unsigned long)r->failed_starts,
                       (unsigned long)r->snap.uptime_ms, r->snap.thread);
    usb_console_printf("  pc %08lx lr %08lx", (unsigned long)r->snap.pc,
                       (unsigned long)r->snap.lr);
    for (int i = 0; i + 3 < BOOT_GUARD_RETURNS; i += 4)
        usb_console_printf("  %08lx %08lx %08lx %08lx",
                           (unsigned long)r->snap.returns[i],
                           (unsigned long)r->snap.returns[i + 1],
                           (unsigned long)r->snap.returns[i + 2],
                           (unsigned long)r->snap.returns[i + 3]);
}

static void show_status(void)
{
    usb_console_printf("Rockbox %s, start %s, tick %ld", rbversion,
                       boot_guard_confirmed() ? "confirmed" : "not confirmed",
                       current_tick);
    usb_console_printf("battery %d mV, average %d mV, lcd %s",
                       _battery_voltage(), battery_voltage(),
                       lcd_active() ? "on" : "off");
    usb_console_printf("I2S underruns: %d", pcm_underrun_count);

    static uint32_t last_time, last_sleep;
    uint32_t time = usec_timer(), slept = rp2350_sleep_time;
    uint32_t load = 1000 - (uint64_t)(slept - last_sleep) * 1000 / (time - last_time);
    usb_console_printf("processor load %lu.%lu%% in the last %lu s",
                       (unsigned long)load / 10, (unsigned long)load % 10,
                       (unsigned long)(time - last_time) / 1000000);
    last_time = time;
    last_sleep = slept;
}

/*
 * Command "key": presses a button.
 *
 * arg: button number, then optionally the time in ms
 */
static void press_key(const char *arg)
{
    char *end;
    unsigned long key = strtoul(arg, &end, 10);
    unsigned long ms = strtoul(end, NULL, 10);

    if (key < 1 || key > 6)
    {
        usb_console_printf("key <1-6> [ms]");
        return;
    }
    key_end = current_tick + (ms ? ms : 100) * HZ / 1000;
    key_mask = button_of_number(key);
    usb_console_printf("key %lu", key);
}

int usb_console_buttons(void)
{
    if (key_mask && TIME_AFTER(current_tick, key_end))
        key_mask = 0;
    return key_mask;
}

/*
 * Command "screen": sends the contents of the framebuffer.
 *
 * First comes a line with the size. Then come the pixels, two bytes each, low
 * byte first.
 */
static void dump_screen(void)
{
    usb_console_printf("screen %d %d", LCD_WIDTH, LCD_HEIGHT);
    dump_at = log_head;
    dump = (const uint8_t *)FBADDR(0, 0);
    dump_left = LCD_WIDTH * LCD_HEIGHT * sizeof(fb_data);
}

static void run_command(const char *cmd)
{
    if (!strcmp(cmd, "status"))
        show_status();
    else if (!strcmp(cmd, "threads"))
        show_threads();
    else if (!strcmp(cmd, "record"))
        show_record();
    else if (!strcmp(cmd, "screen"))
        dump_screen();
    else if (!strncmp(cmd, "key ", 4))
        press_key(cmd + 4);
    else if (!strncmp(cmd, "put ", 4))
        usb_receive_command(cmd + 4);
#ifdef HAVE_BLUETOOTH
    else if (!strncmp(cmd, "bt ", 3))
        bluetooth_command(cmd + 3);
#endif
    else if (!strcmp(cmd, "standby"))
        sys_poweroff();
    else if (!strcmp(cmd, "reboot"))
    {
        boot_guard_clean_reset();
        rp2350_chip_reset();
    }
    else if (!strcmp(cmd, "bootloader"))
        boot_guard_enter_bootloader(NULL);
    else if (!strcmp(cmd, "help"))
        usb_console_printf("status threads record screen "
                           "key <1-6> [ms] put standby reboot bootloader"
#ifdef HAVE_BLUETOOTH
                           " bt"
#endif
                           );
    /* Do not answer unknown commands. ModemManager on Linux sends modem
     * commands to each new serial port. An answer could look like the answer
     * of a modem. */
}

/* EP_DATA has received a packet. Collects the characters of a line, and runs
 * the line as a command. */
static void data_received(void)
{
    uint8_t packet[PACKET_SIZE];
    int count = USB_BUF_CTRL_OUT(EP_DATA) & USB_BUF_LENGTH;
    count = MIN(count, PACKET_SIZE);
    usb_ram_read(packet, DATA_OUT_BUF, count);

    for (int i = usb_receive_data(packet, count); i < count; ++i)
    {
        if (packet[i] == '\r' || packet[i] == '\n')
        {
            line[line_length] = '\0';
            line_length = 0;
            if (line[0])
                run_command(line);
        }
        else if (line_length < sizeof(line) - 1)
        {
            line[line_length++] = packet[i];
        }
    }

    /* The packet can be part of a file. If the file buffer is full, do not
     * allow the next packet. usb_console_resume() allows it later. */
    if (usb_receive_ready())
        receive();
    else
        out_held = true;
}

void usb_console_resume(void)
{
    int irq = disable_irq_save();
    if (out_held && configured && usb_receive_ready())
    {
        out_held = false;
        receive();
    }
    restore_irq(irq);
}

/* Handles the events of the USB controller: bus reset, sent and received
 * packets, and setup packets */
static void handle_events(void)
{
    uint32_t status = USB_INTS;

    if (status & USB_INT_BUS_RESET)
    {
        RP_CLR(USB_SIE_STATUS) = USB_SIE_STATUS_BUS_RESET;
        USB_ADDR_ENDP = 0;
        set_configuration(0);
        port_open = false;
        usb_receive_abort();
        ep0.address = 0;
        ep0.in_data = ep0.line_coding = false;
    }

    /* Handle the buffers before the setup packet. Both can be pending at the
     * same time. The buffer event then belongs to the previous request. */
    if (status & USB_INT_BUFF_STATUS)
    {
        uint32_t done = USB_BUFF_STATUS;
        USB_BUFF_STATUS = done;

        if (done & USB_BUFF_IN(0))
            ep0_in_done();
        if (done & USB_BUFF_OUT(0))
            ep0_out_done();
        if ((done & USB_BUFF_OUT(EP_DATA)) && configured)
            data_received();
        if (done & USB_BUFF_IN(EP_DATA))
        {
            in_busy = false;
            send_log();
        }
    }

    if (status & USB_INT_SETUP_REQ)
    {
        RP_CLR(USB_SIE_STATUS) = USB_SIE_STATUS_SETUP_REC;
        handle_setup();
    }
}

void usbctrl_irq_handler(void)
{
    handle_events();
}

void usb_console_poll(void)
{
    if (!initialized)
        return;
    handle_events();
    nvic_clear_pending_irq(NVIC_IRQN_USBCTRL);
}

bool usb_console_connected(void)
{
    /* The controller cannot detect that the cable was removed. But the bus is
     * then idle, and the controller reports this as "suspended". */
    return configured && !(USB_SIE_STATUS & USB_SIE_STATUS_SUSPENDED);
}

void usb_console_init(void)
{
    CLK_USB_CTRL = CLK_CTRL_AUXSRC(CLK_USB_AUX_PLL_USB);
    CLK_USB_DIV = CLK_DIV_INT(1u);
    RP_SET(CLK_USB_CTRL) = CLK_CTRL_ENABLE;

    rp2350_reset_block(RESET_USBCTRL);
    for (uint32_t i = 0; i < USB_DPRAM_SIZE; i += 4)
        RP_REG(USB_DPRAM_BASE + i) = 0;

    USB_MUXING = USB_MUXING_TO_PHY | USB_MUXING_SOFTCON;
    /* The controller only works if it detects the USB supply (VBUS). The board
     * has no connection for this signal, so override it. */
    USB_PWR = USB_PWR_VBUS_DETECT | USB_PWR_VBUS_DETECT_OVERRIDE;
    /* Enable the controller. This also ends the isolation of the USB pins. */
    USB_MAIN_CTRL = USB_MAIN_CTRL_ENABLE;
    USB_SIE_CTRL = USB_SIE_CTRL_EP0_INT_1BUF;
    USB_INTE = USB_INT_BUS_RESET | USB_INT_BUFF_STATUS | USB_INT_SETUP_REQ;

    initialized = true;
    nvic_enable_irq(NVIC_IRQN_USBCTRL);
    /* Enable the pull-up resistor. The computer now detects the device. */
    RP_SET(USB_SIE_CTRL) = USB_SIE_CTRL_PULLUP;

    usb_console_printf("Rockbox %s on %s", rbversion, MODEL_NAME);
    show_record();
}

#endif /* HAVE_USB_CONSOLE */
