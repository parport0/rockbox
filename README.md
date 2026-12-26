# Rockbox for a hand-made player based on RP2350

This is [Rockbox](https://www.rockbox.org) with added support for a music player that
can be built at home from a board with RP2350, 8 MB PSRAM,
and optionally -- Raspberry Pi Radio Module 2, like the Pimoroni Pico LiPo 2 XL W.

**This port was completely coded by an AI assistant**, and tested only on my
player. I don't intend to submit it to Rockbox.

Though this README is human-written.

This port can output audio:

* to wired headphones, where [my TAD5212 DAC breakout board](https://github.com/parport0/tad5212_breakout)
  is assumed;
* via Bluetooth (Classic, A2DP, with SBC codec) using the Radio Module 2.
  [Licenses](#licenses) lists the restrictions on building with Bluetooth and on
  distributing such a build. Non-bluetooth builds are not affected.

<img src="docs/rb2350/player.jpg" width="400" alt="The player in its case, with the playing screen on the display">

The player is called RB2350, and its target name in Rockbox is `rb2350v1`.

## Hardware

Here is what I used:

* **Mainboard**: Pimoroni Pico LiPo 2 XL W (RP2350B, 16 MB flash, 8 MB PSRAM, RM2 radio module)
  * If considering another board: *PSRAM* is a requirement. The code is written for 8 MB PSRAM right now,
    and that's the optimal size; the more PSRAM the board has, the bigger the audio buffer, and that
    affects how frequently the SD card is read, and that affects power consumption. But *SPI flash* size
    plays little role, and even 4 MB is quite enough (but you'll have to fix up `RECORD_OFFSET`
    in `boot-guard-rp2350.c`). Of course, no *radio module* = no Bluetooth, but boards without
    a radio module will also work just fine. The Pimoroni board also has *battery management*
    and charge level readout, so either ensure your board got that onboard,
    or you have a module offboard. Changes will likely have to be made to the battery level readout
    in your port.
* **Display**: Waveshare 1.5" RGB OLED (SSD1351, 128x128, color)
  * If considering another display: check if Rockbox has some players supported with the display size
    you are thinking of, it will be easier if the layout doesn't have to be fixed up from scratch.
* **DAC**: TI TAD5212 or TAD5112, I2S for audio and I2C for configuration,
  on [my breakout board](https://github.com/parport0/tad5212_breakout)
  * If considering another DAC: the driver here is written for I2S + required I2C configuration.
    If you have another DAC breakout like PCM5102 lying around, you will have to patch the code here
    to skip the I2C setup. Volume control is done in Rockbox, not via some TAD5212-specific command,
    so the code should be portable otherwise.
* **Storage**: microSD card, on [this breakout board](https://www.adafruit.com/product/4682)
  * If considering another or no breakout board: Rockbox will work fine with SD card in SPI mode,
    the speed will be sufficient. The breakout I used is only necessary for SDIO,
    because SDIO mode requires extra pullups. The code already supports both with build-time flags.
    You can even try soldering directly to one of the cheap microSD-to-SD adapters, and use SPI mode.
    Internal pull-ups of the RP2350 will then be used, but it might work less reliably.
* **Buttons**: Six, connected to a GPIO with one leg and to ground with another
  (+ separate power button included on the Pimoroni)
  * If considering another button count: check what other players supported by Rockbox got.
    My player's six buttons is enough, but seven or eight would be better, for dedicated
    volume up / volume down buttons. My player is reusing the same Up/Dn for volume and menus.
* **Battery**: LiPo, 400 mAh; charging handled by the Pimoroni board
  * If considering different capacity: 400 mAh is enough for almost nine hours when playing
    over Bluetooth.

## Wiring

| What | GPIO |
| --- | --- |
| Buttons | 2, 3, 6, 7, 8, 9 |
| SD CLK, CMD, D0, D1, D2, D3 | 10, 11, 12, 13, 14, 15 |
| SD card detect | 16 |
| DAC I2S: BCLK, LRCLK, data | 20, 21, 22 |
| DAC I2C: SDA, SCL | 4, 5 |
| Display DC, CS, clock, data | 32, 33, 34, 35 |
| Display reset | 36 |

![Wiring of the board, the display, the DAC, the SD card, the buttons and the battery](docs/rb2350/wiring.svg)

The dashed lines are optional, D1 and D2 are only needed in SDIO
mode, not in [SPI mode](#with-the-sd-card-in-spi-mode). Without DET the player
thinks that a card is always inserted.

The pins are defined in `firmware/target/arm/rp2350/rb2350/gpio-target.h`, and can be
changed there. The other properties of the player are in `firmware/export/config/rb2350v1.h`
(like screen size, default battery capacity, etc)

The buttons in my player are mounted in two rows below the display:

| | | |
| --- | --- | --- |
| 6: Power, Back, Menu | 4: Up | 2: Select |
| 5: Left | 3: Down | 1: Right |

## Bluetooth

Upstream Rockbox does not support Bluetooth. This fork adds the functionality
and the menu in Settings > Bluetooth.

Bluetooth is off by default on every boot. When Bluetooth is switched on,
the player connects to the last used headphones.

To forget a device in the paired devices list, hold Select.

The only supported codec is SBC.

Bluetooth builds do not consume any more power when Bluetooth is switched off.

## Tricky places

The power switch on the Pimoroni board cuts power directly, so Rockbox
saves settings and the playing position periodically during runtime. If
the player is switched off while it is writing to the card, for example while it builds
the database, the last changes can be lost, and the database may have to be built again.

My DAC pops. The DAC is sent to sleep after 15 seconds of silence, so it pops.
It also pops when starting playback first time, or when waking the DAC up after sleep.
The sleep/wakeup pops are compensated in software as much as they could be.
If the player is shut down during playback, the software does not compensate the pops,
so it pops louder.

When the player is idle for several minutes, or when button 6 is held for a few seconds,
the player goes into standby. The Pimoroni board can not shutdown itself, so it goes
into minimal power consumption mode. It then boots up again when any button is pressed.

There is no "lock" slider or dedicated button on my device, but the code is patched so:
on the playing screen, pressing Left and Right together locks the buttons, and pressing
them together again unlocks them.

The USB port only works for charging; to copy music over, the SD card has to be taken out.

## Theme

The build contains ThinBasicOled, a black theme with large text for the OLED display.
It is available in Settings > Theme Settings > Browse Theme Files. The default is
cabbiev2, the usual theme of Rockbox. The option `--no-extra-themes` of
`tools/configure` leaves ThinBasicOled out of `rockbox.zip`.

ThinBasicOled is a changed version of
[Thin Basic](https://themes.rockbox.org/download.php?themeid=1270) by Drew
Vosburg. See [Licenses](#licenses) below.

## Building

You need the usual tools for building Rockbox (see `docs/README`) and
`arm-none-eabi-gcc`. Version 14.2 is known to work.

For Debian or Ubuntu this is enough:

```sh
sudo apt install git build-essential perl zip gcc-arm-none-eabi
```

### Without Bluetooth

```sh
mkdir build && cd build
../tools/configure --target=rb2350v1 --type=n --compiler-prefix=arm-none-eabi-
make -j8 && make zip
```

### With Bluetooth

The Bluetooth software is not in this repository. It comes from the
[pico-sdk](https://github.com/raspberrypi/pico-sdk). Version 2.3.1 is known to work.

```sh
git clone --branch 2.3.1 https://github.com/raspberrypi/pico-sdk.git
git -C pico-sdk submodule update --init lib/btstack lib/cyw43-driver

mkdir build-bt && cd build-bt
../tools/configure --target=rb2350v1 --type=n --compiler-prefix=arm-none-eabi- \
                   --bluetooth=../pico-sdk
make -j8 && make zip
```

### With the SD card in SPI mode

Pass `--sd-spi` to `tools/configure` to build with SD card in SPI mode.

Otherwise, SDIO mode will be built in.

### With the debug USB console

Pass `--usb-console` to `tools/configure` to build in a driver that turns the USB port
into a serial port supporting several debug commands. This gives all debugging power
to the computer the player is connected to. It is very useful for agents,
but this is obviously an insecure build.

The baud rate does not matter. The serial console does not echo. Backspace does not
work either.

The console shows logs, and takes in commands. Use `help` to list the supported commands.

Some of the supported commands:

| Command | What it does |
| --- | --- |
| `status` | Shows the version, the battery, audio dropouts and the processor load |
| `record` | Shows where Rockbox was when it crashed or failed to start |
| `screen` | Sends the contents of the display as raw pixels, for programs |
| `key <1-6> [ms]` | Presses a button |
| `put <size> <crc32> </path>` | Stores a file on the card |
| `bootloader` | Starts the bootloader |

`utils/rb2350/put.py` uses the `put` command; it can copy files to the card,
at about 370 KB/s. It uses Python 3 and `pyserial`.

```sh
utils/rb2350/put.py song.mp3 /Music/song.mp3
```

## Installing

1. `rockbox.zip` should be unpacked to the top of the SD card. It creates a directory
   `.rockbox`. Rockbox won't boot without the SD card properly formatted and populated.
2. The bootloader starts if BOOT on the board is held while the board gets power. Once
   the Rockbox uf2 is installed, holding buttons 1 and 6 also goes to the bootloader,
   either on player bootup or holding them for three seconds after bootup.
3. The bootloader appears on the computer as a drive with the name `RP2350`. Copying
   `rockbox.uf2` to this drive installs the firmware.

The 1+6 buttons fallback is there because on my device, the BOOT button is unreachable
when the player is assembled. There is also a fallback mechanism that falls back
to the bootloader if Rockbox fails to boot up three times in a row.

## Licenses

Rockbox is free software under the GNU General Public License, version 2 or later
(`docs/COPYING`). The code added in this fork is under the same license.

There is one file, `firmware/target/arm/rp2350/bluetooth/cyw43-rp2350.c`, based on
similar code in pico-sdk by Raspberry Pi. It is licensed under BSD 3-Clause.

The theme in `wps/ThinBasicOled` has the
[Creative Commons Attribution-ShareAlike 4.0](https://creativecommons.org/licenses/by-sa/4.0/)
license. Its original author is Drew Vosburg.
The changes done here are listed in `wps/ThinBasicOled/ThinBasicOled.cfg`.

A build **with Bluetooth** also contains software that is not free software:

| Component | License |
| --- | --- |
| [BTstack](https://github.com/bluekitchen/btstack), the Bluetooth protocols | [BlueKitchen](https://github.com/bluekitchen/btstack/blob/master/LICENSE) |
| | or [Raspberry Pi's license for BTstack](https://github.com/raspberrypi/pico-sdk/blob/master/src/rp2_common/pico_btstack/LICENSE.RP) |
| [cyw43-driver](https://github.com/georgerobotics/cyw43-driver) 1.1.1, the driver of the radio | [George Robotics](https://github.com/georgerobotics/cyw43-driver/blob/v1.1.1/LICENSE) (later versions of cyw43-driver have the MIT license, but pico-sdk 2.3.1 contains version 1.1.1) |
| | or [the license for Raspberry Pi devices](https://github.com/georgerobotics/cyw43-driver/blob/v1.1.1/LICENSE.RP) |
| Firmware of the radio chip, by Infineon, in cyw43-driver | Infineon publishes firmware for this chip under [its own license](https://github.com/Infineon/combo-bluetooth-firmware/blob/HEAD/LICENSE.txt) |

The above licenses are not free software and are not compatible with GPL-v2-or-later.

A build with Bluetooth also contains parts of the pico-sdk (BSD 3-Clause) and the SBC
encoder from Bluedroid (Apache 2.0). Both are free software.

This repository contains only free software. The non-free parts can be fetched separately
if building with Bluetooth, using the `git` commands in the ["With Bluetooth"](#with-bluetooth)
section.

Since the non-free parts are not compatible with GPL, builds with Bluetooth
*must not be published or passed on*.

A build without Bluetooth has none of these restrictions. It can be freely shared under
the GPL, together with its source code.

Bluetooth is off by default in `tools/configure`. It is opt-in.
