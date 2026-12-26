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
#ifndef __RP2350_H__
#define __RP2350_H__

/*
 * Registers of the RP2350. This file only contains the registers that the port
 * uses. The names are similar to the names in the RP2350 data sheet, which
 * describes each register.
 */

/*
 * Alignment for buffers. The CPU and the DMA use the same cache, so the port
 * needs no alignment to real cache lines. 8 bytes (1 << 3) are enough to align
 * a buffer to words.
 */
#define CACHEALIGN_BITS     3
#define CACHEALIGN_SIZE     8

/*
 * Memory map
 */
#define RP2350_FLASH_BASE   0x10000000
#define RP2350_PSRAM_BASE   0x11000000
#define RP2350_SRAM_BASE    0x20000000
#define RP2350_SRAM_SIZE    0x00082000

/* The upper part of the SRAM is for the codec, see plugin.lds. The lower part
 * is for the rest of the firmware, see app.lds. */
#define RP2350_CODEC_RAM_SIZE   (236 * 1024)
#define RP2350_CORE_RAM_SIZE    (RP2350_SRAM_SIZE - RP2350_CODEC_RAM_SIZE)
#define RP2350_CODEC_RAM_BASE   (RP2350_SRAM_BASE + RP2350_CORE_RAM_SIZE)

#ifndef __ASSEMBLER__
#include <stdint.h>

#define RP_REG(addr)        (*(volatile uint32_t *)(addr))

/*
 * A write to RP_SET(reg) sets the bits that are 1 in the value. A write to
 * RP_CLR(reg) clears these bits. The other bits do not change.
 *
 * This does not work for SIO, for the USB memory and for the registers of the
 * Cortex-M33.
 */
#define RP_SET(reg)         RP_REG((uintptr_t)&(reg) + 0x2000)
#define RP_CLR(reg)         RP_REG((uintptr_t)&(reg) + 0x3000)

/*
 * Resets
 */
#define RESETS_RESET        RP_REG(0x40020000)
#define RESETS_DONE         RP_REG(0x40020008)
#define RESET_ADC           (1u << 0)
#define RESET_DMA           (1u << 2)
#define RESET_I2C0          (1u << 4)
#define RESET_IO_BANK0      (1u << 6)
#define RESET_IO_QSPI       (1u << 7)
#define RESET_PADS_BANK0    (1u << 9)
#define RESET_PADS_QSPI     (1u << 10)
#define RESET_PIO0          (1u << 11)
#define RESET_PIO1          (1u << 12)
#define RESET_PIO2          (1u << 13)
#define RESET_PLL_SYS       (1u << 14)
#define RESET_PLL_USB       (1u << 15)
#define RESET_SPI0          (1u << 18)
#define RESET_SPI1          (1u << 19)
#define RESET_SYSCFG        (1u << 20)
#define RESET_TIMER0        (1u << 23)
#define RESET_TIMER1        (1u << 24)
#define RESET_USBCTRL       (1u << 28)
#define RESET_ALL           0x1fffffffu

/*
 * Clocks, oscillator, PLLs, ticks
 */
#define CLK_REF_CTRL        RP_REG(0x40010030)
#define CLK_REF_DIV         RP_REG(0x40010034)
#define CLK_REF_SELECTED    RP_REG(0x40010038)
#define CLK_SYS_CTRL        RP_REG(0x4001003c)
#define CLK_SYS_DIV         RP_REG(0x40010040)
#define CLK_SYS_SELECTED    RP_REG(0x40010044)
#define CLK_PERI_CTRL       RP_REG(0x40010048)
#define CLK_PERI_DIV        RP_REG(0x4001004c)
#define CLK_USB_CTRL        RP_REG(0x40010060)
#define CLK_USB_DIV         RP_REG(0x40010064)
#define CLK_ADC_CTRL        RP_REG(0x4001006c)
#define CLK_ADC_DIV         RP_REG(0x40010070)
#define CLK_SYS_RESUS_CTRL  RP_REG(0x40010084)
#define CLK_WAKE_EN0        RP_REG(0x400100ac)
#define CLK_WAKE_EN1        RP_REG(0x400100b0)
#define CLK_EN0_SHA256      (1u << 30)
#define CLK_EN0_PWM         (1u << 25)
#define CLK_EN0_PIO2        (1u << 20)
#define CLK_EN0_PIO0        (1u << 18)
#define CLK_EN0_PADS        (1u << 17)
#define CLK_EN0_IO          (1u << 13)
#define CLK_EN0_I2C1        (1u << 12)
#define CLK_EN0_I2C0        (1u << 11)
#define CLK_EN0_HSTX        (3u << 9)
#define CLK_EN0_GLITCH      (1u << 8)
#define CLK_EN0_ADC         (3u << 2)
#define CLK_EN1_XIP         (1u << 29)
#define CLK_EN1_UART        (15u << 22)
#define CLK_EN1_TRNG        (1u << 21)
#define CLK_EN1_TBMAN       (1u << 16)
#define CLK_EN1_SPI         (15u << 0)
#define CLK_REF_SRC_XOSC    2
#define CLK_SYS_SRC_REF     0
#define CLK_SYS_SRC_AUX     1       /* with AUXSRC 0 = PLL_SYS */
#define CLK_CTRL_ENABLE     (1u << 11)
#define CLK_CTRL_AUXSRC(x)  ((x) << 5)
#define CLK_PERI_AUX_SYS    0
#define CLK_USB_AUX_PLL_USB 0
#define CLK_ADC_AUX_PLL_USB 0
#define CLK_DIV_INT(x)      ((x) << 16)

#define XOSC_CTRL           RP_REG(0x40048000)
#define XOSC_STATUS         RP_REG(0x40048004)
#define XOSC_STARTUP        RP_REG(0x4004800c)
#define XOSC_CTRL_1_15MHZ   0xaa0
#define XOSC_CTRL_ENABLE    (0xfabu << 12)
#define XOSC_STATUS_STABLE  (1u << 31)

#define PLL_SYS_BASE        0x40050000
#define PLL_USB_BASE        0x40058000
#define PLL_CS(b)           RP_REG((b) + 0x00)
#define PLL_PWR(b)          RP_REG((b) + 0x04)
#define PLL_FBDIV(b)        RP_REG((b) + 0x08)
#define PLL_PRIM(b)         RP_REG((b) + 0x0c)
#define PLL_CS_LOCK         (1u << 31)
#define PLL_PWR_PD          (1u << 0)
#define PLL_PWR_POSTDIVPD   (1u << 3)
#define PLL_PWR_VCOPD       (1u << 5)
#define PLL_PRIM_DIV(a, b)  (((a) << 16) | ((b) << 12))

#define TICK_PROC0          0
#define TICK_TIMER0         2
#define TICK_TIMER1         3
#define TICK_WATCHDOG       4
#define TICKS_CTRL(n)       RP_REG(0x40108000 + (n) * 12)
#define TICKS_CYCLES(n)     RP_REG(0x40108004 + (n) * 12)
#define TICKS_CTRL_ENABLE   (1u << 0)

/*
 * Watchdog and power-on state machine
 */
#define WATCHDOG_CTRL       RP_REG(0x400d8000)
#define WATCHDOG_LOAD       RP_REG(0x400d8004)
#define WATCHDOG_REASON     RP_REG(0x400d8008)
#define WATCHDOG_SCRATCH(n) RP_REG(0x400d800c + (n) * 4)
#define WATCHDOG_CTRL_TRIGGER   (1u << 31)
#define WATCHDOG_CTRL_ENABLE    (1u << 30)
#define WATCHDOG_CTRL_PAUSE     (7u << 24)
#define WATCHDOG_REASON_MASK    3u

#define PSM_WDSEL           RP_REG(0x40018008)
#define PSM_WDSEL_ALL       0x01ffffffu
#define PSM_WDSEL_ROSC      (1u << 2)
#define PSM_WDSEL_XOSC      (1u << 3)

/*
 * GPIO
 */
#define IO_BANK0_CTRL(n)    RP_REG(0x40028004 + (n) * 8)
#define PADS_BANK0(n)       RP_REG(0x40038004 + (n) * 4)
#define PAD_SLEWFAST        (1u << 0)
#define PAD_SCHMITT         (1u << 1)
#define PAD_PDE             (1u << 2)
#define PAD_PUE             (1u << 3)
#define PAD_DRIVE_4MA       (1u << 4)
#define PAD_DRIVE_8MA       (2u << 4)
#define PAD_DRIVE_12MA      (3u << 4)
#define PAD_IE              (1u << 6)
#define PAD_OD              (1u << 7)

/* bank: 0 for GPIO 0 to 31, 1 for GPIO 32 to 47 */
#define SIO_GPIO_IN(bank)       RP_REG(0xd0000004 + (bank) * 4)
#define SIO_GPIO_OUT_SET(bank)  RP_REG(0xd0000018 + (bank) * 4)
#define SIO_GPIO_OUT_CLR(bank)  RP_REG(0xd0000020 + (bank) * 4)
#define SIO_GPIO_OE_SET(bank)   RP_REG(0xd0000038 + (bank) * 4)
#define SIO_GPIO_OE_CLR(bank)   RP_REG(0xd0000040 + (bank) * 4)

/*
 * SPI (PL022)
 */
#define SPI0_BASE           0x40080000
#define SPI1_BASE           0x40088000
#define SPI_CR0(b)          RP_REG((b) + 0x00)
#define SPI_CR1(b)          RP_REG((b) + 0x04)
#define SPI_DR(b)           RP_REG((b) + 0x08)
#define SPI_SR(b)           RP_REG((b) + 0x0c)
#define SPI_CPSR(b)         RP_REG((b) + 0x10)
#define SPI_ICR(b)          RP_REG((b) + 0x20)
#define SPI_DMACR(b)        RP_REG((b) + 0x24)
#define SPI_CR0_SCR(x)      ((x) << 8)
#define SPI_CR0_DSS(bits)   ((bits) - 1)
#define SPI_CR1_SSE         (1u << 1)
#define SPI_SR_RNE          (1u << 2)
#define SPI_SR_BSY          (1u << 4)
#define SPI_ICR_RORIC       (1u << 0)
#define SPI_DMACR_RX        (1u << 0)
#define SPI_DMACR_TX        (1u << 1)

/*
 * I2C (DW_apb_i2c)
 */
#define I2C0_BASE           0x40090000
#define I2C_CON(b)          RP_REG((b) + 0x00)
#define I2C_TAR(b)          RP_REG((b) + 0x04)
#define I2C_DATA_CMD(b)     RP_REG((b) + 0x10)
#define I2C_FS_SCL_HCNT(b)  RP_REG((b) + 0x1c)
#define I2C_FS_SCL_LCNT(b)  RP_REG((b) + 0x20)
#define I2C_RAW_INTR(b)     RP_REG((b) + 0x34)
#define I2C_TX_TL(b)        RP_REG((b) + 0x3c)
#define I2C_CLR_STOP_DET(b) RP_REG((b) + 0x60)
#define I2C_ENABLE(b)       RP_REG((b) + 0x6c)
#define I2C_STATUS(b)       RP_REG((b) + 0x70)
#define I2C_SDA_HOLD(b)     RP_REG((b) + 0x7c)
#define I2C_FS_SPKLEN(b)    RP_REG((b) + 0xa0)
#define I2C_CON_MASTER      (1u << 0)
#define I2C_CON_SPEED_FAST  (2u << 1)
#define I2C_CON_RESTART_EN  (1u << 5)
#define I2C_CON_SLAVE_DIS   (1u << 6)
#define I2C_CON_TX_EMPTY    (1u << 8)
#define I2C_CMD_STOP        (1u << 9)
#define I2C_INTR_TX_ABRT    (1u << 6)
#define I2C_INTR_STOP_DET   (1u << 9)
#define I2C_STATUS_TFNF     (1u << 1)

/*
 * ADC
 */
#define ADC_CS              RP_REG(0x400a0000)
#define ADC_RESULT          RP_REG(0x400a0004)
#define ADC_CS_EN           (1u << 0)
#define ADC_CS_START_ONCE   (1u << 2)
#define ADC_CS_READY        (1u << 8)
#define ADC_CS_AINSEL(n)    ((n) << 12)

/*
 * Timers
 */
#define TIMER0_BASE         0x400b0000
#define TIMER1_BASE         0x400b8000
#define TIMER_ALARM0(b)     RP_REG((b) + 0x10)
#define TIMER_ARMED(b)      RP_REG((b) + 0x20)
#define TIMER_RAWL(b)       RP_REG((b) + 0x28)
#define TIMER_INTR(b)       RP_REG((b) + 0x3c)
#define TIMER_INTE(b)       RP_REG((b) + 0x40)

/* XIP (execute in place): maps the flash and the PSRAM into memory. QMI is its
 * serial interface. M0 is the flash, M1 is the PSRAM. */
#define XIP_CTRL            RP_REG(0x400c8000)
#define XIP_CTRL_WRITABLE_M1 (1u << 11)

#define QMI_DIRECT_CSR      RP_REG(0x400d0000)
#define QMI_DIRECT_TX       RP_REG(0x400d0004)
#define QMI_M0_TIMING       RP_REG(0x400d000c)
#define QMI_M1_TIMING       RP_REG(0x400d0020)
#define QMI_M1_RFMT         RP_REG(0x400d0024)
#define QMI_M1_RCMD         RP_REG(0x400d0028)
#define QMI_M1_WFMT         RP_REG(0x400d002c)
#define QMI_M1_WCMD         RP_REG(0x400d0030)
#define QMI_CSR_EN          (1u << 0)
#define QMI_CSR_BUSY        (1u << 1)
#define QMI_CSR_AUTO_CS1N   (1u << 7)
#define QMI_CSR_CLKDIV(x)   ((x) << 22)
#define QMI_TIMING_CLKDIV(x)        ((x) << 0)
#define QMI_TIMING_RXDELAY(x)       ((x) << 8)
#define QMI_TIMING_MIN_DESELECT(x)  ((x) << 12)
#define QMI_TIMING_MAX_SELECT(x)    ((x) << 17)
#define QMI_TIMING_PAGEBREAK_1024   (2u << 28)
#define QMI_TIMING_COOLDOWN(x)      ((x) << 30)
/* Use four data lines for all parts of a transfer: command (8 bits), address,
 * dummy clocks and data */
#define QMI_FMT_ALL_QUAD    0x000012aa
#define QMI_FMT_DUMMY_24    (6u << 16)

/* USB controller in device mode. n is the endpoint number. */
#define USB_DPRAM_BASE      0x50100000
#define USB_DPRAM_SIZE      4096
#define USB_EP_CTRL_IN(n)   RP_REG(USB_DPRAM_BASE + (n) * 8)        /* n > 0 */
#define USB_EP_CTRL_OUT(n)  RP_REG(USB_DPRAM_BASE + (n) * 8 + 4)
#define USB_EP_ENABLE       (1u << 31)
#define USB_EP_IRQ          (1u << 29)      /* for each buffer */
#define USB_EP_TYPE_BULK    (2u << 26)
#define USB_EP_TYPE_INTERRUPT (3u << 26)
#define USB_BUF_CTRL_IN(n)  RP_REG(USB_DPRAM_BASE + 0x80 + (n) * 8)
#define USB_BUF_CTRL_OUT(n) RP_REG(USB_DPRAM_BASE + 0x84 + (n) * 8)
#define USB_BUF_FULL        (1u << 15)
#define USB_BUF_DATA1       (1u << 13)
#define USB_BUF_STALL       (1u << 11)
#define USB_BUF_AVAILABLE   (1u << 10)
#define USB_BUF_LENGTH      0x3ff

#define USB_ADDR_ENDP       RP_REG(0x50110000)
#define USB_MAIN_CTRL       RP_REG(0x50110040)
#define USB_MAIN_CTRL_ENABLE (1u << 0)
#define USB_SIE_CTRL        RP_REG(0x5011004c)
#define USB_SIE_CTRL_EP0_INT_1BUF (1u << 29)
#define USB_SIE_CTRL_PULLUP (1u << 16)
#define USB_SIE_STATUS      RP_REG(0x50110050)
#define USB_SIE_STATUS_BUS_RESET (1u << 19)
#define USB_SIE_STATUS_SETUP_REC (1u << 17)
#define USB_SIE_STATUS_SUSPENDED (1u << 4)
#define USB_BUFF_STATUS     RP_REG(0x50110058)
#define USB_BUFF_IN(n)      (1u << ((n) * 2))
#define USB_BUFF_OUT(n)     (2u << ((n) * 2))
#define USB_EP_STALL_ARM    RP_REG(0x50110068)
#define USB_MUXING          RP_REG(0x50110074)
#define USB_MUXING_TO_PHY   (1u << 0)
#define USB_MUXING_SOFTCON  (1u << 3)
#define USB_PWR             RP_REG(0x50110078)
#define USB_PWR_VBUS_DETECT (1u << 2)
#define USB_PWR_VBUS_DETECT_OVERRIDE (1u << 3)
#define USB_INTE            RP_REG(0x50110090)
#define USB_INTS            RP_REG(0x50110098)
#define USB_INT_BUFF_STATUS (1u << 4)
#define USB_INT_BUS_RESET   (1u << 12)
#define USB_INT_SETUP_REQ   (1u << 16)

/* DMA. n is the channel number, irq is the interrupt line. */
#define DMA_READ_ADDR(n)    RP_REG(0x50000000 + (n) * 0x40)
#define DMA_WRITE_ADDR(n)   RP_REG(0x50000004 + (n) * 0x40)
#define DMA_TRANS_COUNT(n)  RP_REG(0x50000008 + (n) * 0x40)
#define DMA_CTRL_TRIG(n)    RP_REG(0x5000000c + (n) * 0x40)
#define DMA_AL1_CTRL(n)     RP_REG(0x50000010 + (n) * 0x40)
#define DMA_INTR            RP_REG(0x50000400)
#define DMA_INTE(irq)       RP_REG(0x50000404 + (irq) * 0x10)
#define DMA_INTS(irq)       RP_REG(0x5000040c + (irq) * 0x10)
#define DMA_CHAN_ABORT      RP_REG(0x50000464)
#define DMA_MULTI_TRIGGER   RP_REG(0x50000450)
#define DMA_CTRL_EN         (1u << 0)
#define DMA_CTRL_HIGH_PRIO  (1u << 1)
#define DMA_CTRL_SIZE_8     (0u << 2)
#define DMA_CTRL_SIZE_16    (1u << 2)
#define DMA_CTRL_SIZE_32    (2u << 2)
#define DMA_CTRL_INCR_READ  (1u << 4)
#define DMA_CTRL_INCR_WRITE (1u << 6)
#define DMA_CTRL_RING(bits) ((bits) << 8)   /* wraps the read address */
#define DMA_CTRL_CHAIN(n)   ((n) << 13)     /* own channel: no chaining */
#define DMA_CTRL_TREQ(n)    ((n) << 17)
#define DMA_CTRL_BSWAP      (1u << 24)
#define DMA_CTRL_BUSY       (1u << 26)
#define DREQ_PIO0_TX0       0
#define DREQ_PIO0_RX0       4
#define DREQ_PIO1_TX0       8
#define DREQ_PIO2_TX0       16
#define DREQ_PIO2_RX0       20
#define DREQ_SPI0_TX        24
#define DREQ_SPI1_TX        26
#define DREQ_SPI1_RX        27

/* PIO. The chip has three PIO blocks with four state machines each. The port
 * only uses state machine 0 of each block. */

#define PIO0_BASE           0x50200000
#define PIO1_BASE           0x50300000
#define PIO2_BASE           0x50400000
#define PIO_CTRL(b)         RP_REG((b) + 0x00)
#define PIO_FSTAT(b)        RP_REG((b) + 0x04)
#define PIO_FDEBUG(b)       RP_REG((b) + 0x08)
#define PIO_TXF(b, sm)      RP_REG((b) + 0x10 + (sm) * 4)
#define PIO_RXF(b, sm)      RP_REG((b) + 0x20 + (sm) * 4)
#define PIO_SYNC_BYPASS(b)  RP_REG((b) + 0x38)
#define PIO_INSTR_MEM(b, n) RP_REG((b) + 0x48 + (n) * 4)
#define PIO_SM_CLKDIV(b)    RP_REG((b) + 0xc8)  /* state machine 0 */
#define PIO_SM_EXECCTRL(b)  RP_REG((b) + 0xcc)
#define PIO_SM_SHIFTCTRL(b) RP_REG((b) + 0xd0)
#define PIO_SM_INSTR(b)     RP_REG((b) + 0xd8)
#define PIO_SM_PINCTRL(b)   RP_REG((b) + 0xdc)
#define PIO_CTRL_SM0_EN         (1u << 0)
#define PIO_CTRL_SM0_RESTART    (1u << 4)
#define PIO_CTRL_SM0_CLKDIV_RST (1u << 8)
#define PIO_FSTAT_RXEMPTY0      (1u << 8)
#define PIO_FSTAT_TXFULL0       (1u << 16)
#define PIO_FDEBUG_TXSTALL0     (1u << 24)
#define PIO_EXECCTRL_STALLED    (1u << 31)
#define PIO_EXECCTRL_WRAP(bottom, top)  (((bottom) << 7) | ((top) << 12))
#define PIO_EXECCTRL_JMP_PIN(pin)       ((uint32_t)(pin) << 24)
#define PIO_SHIFTCTRL_PUSH_THRESH(n)    ((n) << 20)     /* 0 means 32 */
#define PIO_SHIFTCTRL_PULL_THRESH(n)    ((n) << 25)
#define PIO_SHIFTCTRL_FJOIN_TX  (1u << 30)
#define PIO_SHIFTCTRL_FJOIN_RX  (1u << 31)
#define PIO_SHIFTCTRL_AUTOPULL  (1u << 17)
#define PIO_SHIFTCTRL_AUTOPUSH  (1u << 16)
#define PIO_PINCTRL_IN(base)            ((base) << 15)
#define PIO_PINCTRL_SIDESET(base, n)    (((base) << 10) | ((n) << 29))
#define PIO_PINCTRL_SET(base, n)        (((base) << 5) | ((n) << 26))
#define PIO_PINCTRL_OUT(base, n)        (((base) << 0) | ((n) << 20))

#endif /* __ASSEMBLER__ */
#endif /* __RP2350_H__ */
