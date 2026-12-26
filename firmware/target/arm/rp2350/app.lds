#define __ASSEMBLER__
#include "config.h"
#include "cpu.h"

ENTRY(crt0_start)
OUTPUT_FORMAT(elf32-littlearm)
OUTPUT_ARCH(arm)
STARTUP(target/arm/rp2350/crt0-rp2350.o)

#define PSRAM_SIZE (MEMORYSIZE * 0x100000)

/*
 * Memory layout of the firmware.
 *
 * The firmware runs from flash. crt0 copies some code and data to SRAM:
 * - code that must be fast
 * - code that must not wait for the flash, for example interrupt handlers
 *
 * Rockbox loads codecs and plugins from the SD card, see plugin.lds.
 */
MEMORY
{
    FLASH (rx)  : ORIGIN = RP2350_FLASH_BASE, LENGTH = 16M
    SRAM  (rwx) : ORIGIN = RP2350_SRAM_BASE,  LENGTH = RP2350_CORE_RAM_SIZE
    PSRAM (rwx) : ORIGIN = RP2350_PSRAM_BASE, LENGTH = PSRAM_SIZE
}

SECTIONS
{
    /* The vector table and the block for the bootrom, see crt0-rp2350.S. The
     * bootrom searches the first 4 KiB of the flash for the block. */
    .boot :
    {
        KEEP(*(.boot.vectors));
        KEEP(*(.boot.block));
    } > FLASH

    /* Code that runs from SRAM. Code in flash is slow when it is not in the
     * cache. */
    .itext : ALIGN(512)
    {
        _itextbegin = .;
        KEEP(*(.vectors.arm));
        KEEP(*(.vectors.platform));
        *(.icode*);

        /* Kernel, audio path and SD card path */
        *system-arm-micro.o(.text*);
        *system-rp2350.o(.text*);
        *dma-rp2350.o(.text*);
        *timer-rp2350.o(.text*);
        *thread.o(.text* .rodata*);
        *thread-queue.o(.text*);
        *tick.o(.text*);
        *timeout.o(.text*);
        *queue.o(.text*);
        *mutex.o(.text*);
        *semaphore.o(.text*);
        *pcm.o(.text* .rodata*);
        *pcm_mixer.o(.text* .rodata*);
        *pcm_sw_volume.o(.text* .rodata*);
        *pcm-rb2350.o(.text* .rodata*);
        *sd-rb2350.o(.text* .rodata*);
        *sd-spi-rb2350.o(.text* .rodata*);
        *sd-4bit-rb2350.o(.text* .rodata*);
        *button-rb2350.o(.text*);
        *pcmbuf.o(.text*);
        *buffering.o(.text*);
        *codec_thread.o(.text*);
        *librbcodec.a:(.text* .rodata*);
        *memcpy*.o(.text*);
        *memmove*.o(.text*);
        *memset*.o(.text*);
        *libgcc.a:(.text*);

        . = ALIGN(8);
        _itextend = .;
    } > SRAM AT> FLASH
    _itextcopy = LOADADDR(.itext);

    .data : ALIGN(8)
    {
        _databegin = .;
        *(.irodata*);
        *(.idata*);
        *(.data*);
        . = ALIGN(8);
        _dataend = .;
    } > SRAM AT> FLASH
    _datacopy = LOADADDR(.data);

    .text : ALIGN(8)
    {
        _textbegin = .;
        *(.init.text);
        *(.text*);
        _textend = .;
    } > FLASH

    .rodata : ALIGN(8)
    {
        *(.rodata*);
        . = ALIGN(8);
    } > FLASH

    .stack (NOLOAD) : ALIGN(8)
    {
        irqstackbegin = .;
        . += 0x800;
        irqstackend = .;

        stackbegin = .;
        . += 0x2000;
        stackend = .;
    } > SRAM

    /* Large buffers that are not used during decoding and mixing. PSRAM is too
     * slow for the other buffers. */
    .psrambss (NOLOAD) : ALIGN(8)
    {
        _psrambssbegin = .;
        *(.psrambss*);
        *unicode.o(.bss*);
        *tagtree.o(.bss*);
        *tagcache.o(.bss*);
        *disk_cache.o(.bss*);
        *dircache.o(.bss*);
        *language.o(.bss*);
        *lang_core.o(.bss*);
        *scroll_engine.o(.bss*);
        *dir.o(.bss*);
        *bidi.o(.bss*);
        *shortcuts.o(.bss*);
        *filetypes.o(.bss*);
        *playlist_viewer.o(.bss*);
        . = ALIGN(8);
        _psrambssend = .;
    } > PSRAM

    .bss (NOLOAD) : ALIGN(8)
    {
        _bssbegin = .;
        *(.ibss*);
        *(.bss*);
        *(COMMON);
        . = ALIGN(8);
        _bssend = .;
    } > SRAM

    /* crt0 does not load or clear this section, so its contents survive a
     * reset. The boot guard stores its record here. */
    .noinit (NOLOAD) : ALIGN(8)
    {
        *(.noinit*);
    } > SRAM

    .framebuffer (NOLOAD) : ALIGN(8)
    {
        *(.framebuffer);
    } > SRAM

    /* The rest of the PSRAM: audio buffer, codec buffer, plugin buffer */
    audiobuffer = ALIGN(_psrambssend, 32);
    audiobufend = RP2350_PSRAM_BASE + PSRAM_SIZE - CODEC_SIZE - PLUGIN_BUFFER_SIZE;
    codecbuf = audiobufend;
    pluginbuf = codecbuf + CODEC_SIZE;

    /DISCARD/ :
    {
        *(.eh_frame);
        *(.ARM.exidx*);
    }
}

EXTERN(__vectors_arm);
EXTERN(__vectors_platform);
EXTERN(__boot_vectors);
EXTERN(__boot_block);
ASSERT(DEFINED(__vectors_arm), "ARM exception vectors are not defined.");
ASSERT(DEFINED(__vectors_platform), "Platform exception vectors are not defined.");
ASSERT(SIZEOF(.boot) <= 4096, "Boot block outside of the first 4 KiB of flash.");
