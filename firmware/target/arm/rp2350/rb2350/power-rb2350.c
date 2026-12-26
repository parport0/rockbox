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
#include "power.h"
#include "powermgmt.h"
#include "adc.h"
#include "backlight-target.h"
#include "button.h"
#include "gpio-rp2350.h"
#include "gpio-target.h"
#include "regs/cortex-m/cm_scb.h"
#include "boot-guard-rp2350.h"
#include "usb-console-rp2350.h"
#ifdef HAVE_BLUETOOTH
#include "bluetooth/bluetooth-rp2350.h"
#endif
#include "usb-receive-rp2350.h"

/* Standby reads the buttons every STANDBY_POLL_MS. A button must be pressed in
 * STANDBY_WAKE_POLLS consecutive reads to end standby. */
#define STANDBY_POLL_MS     25
#define STANDBY_WAKE_POLLS  2

/* Battery voltages in mV. These values are typical for a lithium polymer
 * battery with a small load. They do not come from a measurement of one battery,
 * because each player can have a different one. */
unsigned short battery_level_disksafe = 3450;
unsigned short battery_level_shutoff = 3350;

/* Voltage in mV at 0%, 10%, ... 100% */
unsigned short percent_to_volt_discharge[11] =
{
    3350, 3600, 3680, 3720, 3760, 3800, 3850, 3920, 4000, 4080, 4170
};

/*
 * Returns the battery voltage in mV.
 *
 * The board has a voltage divider with 1.5 MOhm and 750 kOhm, so the ADC
 * measures 1/3 of the battery voltage. 4095 at the ADC is 3.3 V.
 */
int _battery_voltage(void)
{
    return adc_read(ADC_CHANNEL_BATTERY) * (3300 * 3) / 4096;
}

void power_init(void)
{
#ifdef HAVE_USB_CONSOLE
    usb_receive_init();
#endif
}

/* Stops everything that standby does not need: the ADC, USB and the two PLLs.
 * After this the system clock is the 12 MHz crystal. */
static void stop_clocks(void)
{
    RP_SET(RESETS_RESET) = RESET_ADC | RESET_USBCTRL;
    RP_CLR(CLK_ADC_CTRL) = CLK_CTRL_ENABLE;
    CLK_SYS_CTRL = CLK_SYS_SRC_REF;
    while (!(CLK_SYS_SELECTED & (1u << CLK_SYS_SRC_REF)));
    RP_SET(PLL_PWR(PLL_SYS_BASE)) =
        PLL_PWR_PD | PLL_PWR_VCOPD | PLL_PWR_POSTDIVPD;
    RP_SET(PLL_PWR(PLL_USB_BASE)) =
        PLL_PWR_PD | PLL_PWR_VCOPD | PLL_PWR_POSTDIVPD;
}

/*
 * Standby. This is the "off" state of the player, because the firmware cannot
 * switch off the supply.
 *
 * 1. Switch the display off. Hold the peripherals in reset.
 * 2. Run from the crystal. Stop the PLLs.
 * 3. Read the buttons every 25 ms. Sleep between the reads.
 * 4. When a button is pressed, reset the chip. Rockbox then starts again.
 *
 * The boot guard still works: the watchdog runs and the escape buttons enter
 * the bootloader.
 *
 * If a computer uses the USB console, step 2 waits until the computer is
 * disconnected.
 */
void power_off(void)
{
    bool console = usb_console_connected();

    usb_console_printf("off, battery %d mV, average %d mV", _battery_voltage(),
                       battery_voltage());
    backlight_hw_off();

    gpio_put(GPIO_LCD_RESET, 0);

    /* From here the kernel tick only wakes the processor, every
     * STANDBY_POLL_MS. The USB console can also wake it. */
    disable_irq();
    boot_guard_clean_reset();
#ifdef HAVE_BLUETOOTH
    bluetooth_power_off();
#endif
    tick_start(STANDBY_POLL_MS);

    RP_SET(RESETS_RESET) = RESET_DMA | RESET_I2C0 | RESET_PIO1 | RESET_PIO2 |
                           RESET_SPI0 | RESET_SPI1 | RESET_TIMER1;

    if (!console)
        stop_clocks();

    /* Number of consecutive reads with a pressed button. The value is -1 until
     * all buttons were released once. This ignores the button press that
     * started standby. */
    int held = -1;
    while (held < STANDBY_WAKE_POLLS)
    {
        /* Interrupts are masked. An interrupt ends the WFI instruction, but
         * its handler does not run. The code below clears the tick. */
        asm volatile ("wfi");
        if (console)
            usb_console_poll();
        if (!(reg_var(CM_SCB_ICSR) & BM_CM_SCB_ICSR_PENDSTSET))
            continue;
        reg_var(CM_SCB_ICSR) = BM_CM_SCB_ICSR_PENDSTCLR;

        boot_guard_poll();

        if (console && !usb_console_connected())
        {
            console = false;
            stop_clocks();
        }

        if (button_read_device() == BUTTON_NONE)
            held = 0;
        else if (held >= 0)
            held++;
    }

    rp2350_chip_reset();
}
