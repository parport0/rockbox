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
#ifndef __CYW43_CONFIGPORT_H__
#define __CYW43_CONFIGPORT_H__

/* Configuration of cyw43-driver, the driver for the radio chip. The functions
 * are in cyw43-rp2350.c. */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gpio-target.h"
#include "bt-port.h"

#define CYW43_USE_SPI                   1
#define CYW43_LWIP                      0
#define CYW43_ENABLE_BLUETOOTH          1
#define CYW43_USE_OTP_MAC               1
#define CYW43_GPIO                      1
#define CYW43_NUM_GPIOS                 3
#define CYW43_NO_NETUTILS               1
#define CYW43_USE_STATS                 0
#define CYW43_HAL_MAC_WLAN0             0
#define CYW43_IOCTL_TIMEOUT_US          1000000
#define CYW43_HOST_NAME                 "player"
#define CYW43_CHIPSET_FIRMWARE_INCLUDE_FILE "wb43439A0_7_95_49_00_combined.h"
#define CYW43_WIFI_NVRAM_INCLUDE_FILE   "wifi_nvram_43439.h"
#define STATIC                          static

#define CYW43_PRINTF                    bt_printf
#define panic                           panicf
void panicf(const char *fmt, ...);

#ifndef MIN
#define MIN(a, b)                       ((a) < (b) ? (a) : (b))
#endif

#define CYW43_EPERM                     1
#define CYW43_EIO                       5
#define CYW43_EINVAL                    22
#define CYW43_ETIMEDOUT                 110

#define CYW43_ARRAY_SIZE(a)             (sizeof(a) / sizeof((a)[0]))

#define CYW43_PIN_WL_REG_ON             GPIO_RADIO_ON
#define CYW43_PIN_WL_HOST_WAKE          GPIO_RADIO_DATA

/* The SPI functions set up all pins */
#define cyw43_hal_pin_config(pin, mode, pull, alt)  do { } while (0)
#define cyw43_hal_pin_low(pin)          cyw43_hal_pin_set(pin, false)
#define cyw43_hal_pin_high(pin)         cyw43_hal_pin_set(pin, true)

/* No locks are necessary, because only the Bluetooth thread uses the driver */
#define CYW43_THREAD_ENTER
#define CYW43_THREAD_EXIT
#define CYW43_THREAD_LOCK_CHECK

/* The driver calls this while it waits for the chip. Let other threads run. */
#define CYW43_SDPCM_SEND_COMMON_WAIT    cyw43_port_wait();
#define CYW43_DO_IOCTL_WAIT             cyw43_port_wait();
#define CYW43_EVENT_POLL_HOOK           cyw43_port_wait()

uint32_t cyw43_hal_ticks_us(void);
uint32_t cyw43_hal_ticks_ms(void);
int cyw43_hal_pin_read(int pin);
void cyw43_hal_pin_set(int pin, bool level);
void cyw43_hal_get_mac(int idx, uint8_t buf[6]);
void cyw43_hal_generate_laa_mac(int idx, uint8_t buf[6]);
void cyw43_delay_ms(uint32_t ms);
void cyw43_delay_us(uint32_t us);
void cyw43_port_wait(void);
void *cyw43_malloc(size_t size);
void cyw43_free(void *p);
void cyw43_schedule_internal_poll_dispatch(void (*func)(void));

#endif
