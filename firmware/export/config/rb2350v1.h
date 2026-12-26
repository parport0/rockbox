/*
 * Configuration for the RB2350 v1, a self-built player with these parts:
 * - Pimoroni Pico LiPo 2 XL W: RP2350B, 16 MB flash, 8 MB PSRAM
 * - SSD1351 OLED display
 * - TAD5212 DAC
 * - SD card slot
 * - six buttons
 */

#define MODEL_NAME      "RB2350 v1"
#define MODEL_NUMBER    134

/* CPU defines */
#define CONFIG_CPU      RP2350
#define CPU_FREQ        153600000
#define TIMER_FREQ      1000000

/* Kernel defines */
#define INCLUDE_TIMEOUT_API
#define HAVE_SEMAPHORE_OBJECTS

/* Size of the plugin buffer and the codec buffer */
#define PLUGIN_BUFFER_SIZE  0x100000 /* 1 MiB */
#define CODEC_SIZE          0x80000 /* 512 KiB */

/* LCD defines */
#define CONFIG_LCD          LCD_RB2350V1
#define LCD_WIDTH           128
#define LCD_HEIGHT          128
/* 128 pixels, 1.5 inch diagonal */
#define LCD_DPI             121
#define LCD_DEPTH           16
#define LCD_PIXELFORMAT     RGB565
#define HAVE_LCD_COLOR
#define HAVE_LCD_ENABLE
#define HAVE_LCD_SHUTDOWN
#define IRAM_LCDFRAMEBUFFER __attribute__((section(".framebuffer")))

/* Backlight defines */
#define HAVE_BACKLIGHT
#define HAVE_BACKLIGHT_BRIGHTNESS
#define MIN_BRIGHTNESS_SETTING      1
#define BRIGHTNESS_STEP             1
#define MAX_BRIGHTNESS_SETTING      16
#define DEFAULT_BRIGHTNESS_SETTING  10
#define CONFIG_BACKLIGHT_FADING     BACKLIGHT_FADING_SW_SETTING

/* Codec / audio hardware defines */
#define HW_SAMPR_CAPS   (SAMPR_CAP_48 | SAMPR_CAP_44)
#define HAVE_TAD5212
#define HAVE_SW_TONE_CONTROLS
#define HAVE_SW_VOLUME_CONTROL
#define PCM_NATIVE_BITDEPTH 32

/* Button defines */
#define CONFIG_KEYPAD   HM60X_PAD

/* Storage defines */
#define CONFIG_STORAGE  STORAGE(0, SD)
#define HAVE_HOTSWAP
#define HAVE_HOTSWAP_STORAGE_AS_MAIN
#define HAVE_MULTIVOLUME

/* Power management */
#define CONFIG_BATTERY_MEASURE VOLTAGE_MEASURE
#define BATTERY_CAPACITY_DEFAULT 400
#define BATTERY_CAPACITY_MIN     200
#define BATTERY_CAPACITY_MAX     1000
#define BATTERY_CAPACITY_INC     50

/* The power switch cuts the supply. The firmware gets no warning. */
#define HAVE_HARD_POWEROFF

/* See boot-guard-rp2350.h */
#define HAVE_BOOT_GUARD

/*
 * The USB stack of Rockbox has no driver for this chip, so the player is not a
 * USB drive. Copy music with a card reader. Install firmware with the USB
 * bootloader in the bootrom.
 */
#define USB_NONE

/* The configure option --usb-console sets HAVE_USB_CONSOLE. The console has
 * one thread, which receives files. See usb-receive-rp2350.h. */
#ifdef HAVE_USB_CONSOLE
#define USB_CONSOLE_THREADS 1
#else
#define USB_CONSOLE_THREADS 0
#endif

/* The configure option --bluetooth sets HAVE_BLUETOOTH. The buttons of the
 * headphones arrive as multimedia keys. */
#ifdef HAVE_BLUETOOTH
#define HAVE_MULTIMEDIA_KEYS
#define BLUETOOTH_THREADS 1
#else
#define BLUETOOTH_THREADS 0
#endif

/* One thread puts the DAC to sleep, see pcm-rb2350.c */
#define TARGET_EXTRA_THREADS (1 + USB_CONSOLE_THREADS + BLUETOOTH_THREADS)

/* Rockbox capabilities */
#define HAVE_FAT16SUPPORT
#define HAVE_ALBUMART
#define HAVE_BMP_SCALING
#define HAVE_JPEG
#define HAVE_TAGCACHE
#define HAVE_VOLUME_IN_LIST
#define HAVE_QUICKSCREEN
#define HAVE_HOTKEY
