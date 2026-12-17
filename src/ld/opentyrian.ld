/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Custom llvm-mos linker script:
 *   $0002-$0021  imaginary registers (__rc0..__rc31)
 *   $0022-$008F  compiler zero page
 *   $0801-$3FFF  resident core (PRG payload, ~14 KB)
 *   $4000-$9FFF  active code overlay window (24 KB, swapped from XRAM via REU)
 *   $A000-$CFFF  resident BSS & soft stack (12 KB, BASIC unmapped)
 *   $E000-$FFF9  DMA staging buffers & lookup tables (8 KB, NOLOAD)
 */

__basic_zp_start = 0x0002;
__basic_zp_end   = 0x0090;

__rc0 = __basic_zp_start;
INCLUDE imag-regs.ld

__basic_zp_size = __basic_zp_end - __basic_zp_start;

MEMORY {
    zp           (rw)  : ORIGIN = __rc31 + 1, LENGTH = __basic_zp_end - (__rc31 + 1)
    ram          (rwx) : ORIGIN = 0x0801,     LENGTH = 0x3CFF
    bssram       (rw)  : ORIGIN = 0xA400,     LENGTH = 0x2C00
    staging      (rw)  : ORIGIN = 0xE000,     LENGTH = 0x1FF0

    /* Overlay banks: upper 16 bits encode bank ID, lower 16 bits are runtime VMA $4500. */
    ovl_menu     (rwx) : ORIGIN = 0x014500,   LENGTH = 0x5F00
    ovl_shop     (rwx) : ORIGIN = 0x024500,   LENGTH = 0x5F00
    ovl_play     (rwx) : ORIGIN = 0x034500,   LENGTH = 0x5F00
    ovl_loader   (rwx) : ORIGIN = 0x044500,   LENGTH = 0x5F00
    ovl_destruct (rwx) : ORIGIN = 0x054500,   LENGTH = 0x5F00
    ovl_extras   (rwx) : ORIGIN = 0x064500,   LENGTH = 0x5F00
}

INPUT(basic-header.o)
INPUT(unmap-basic.o)

REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .basic_header : { *(.basic_header) } >ram

    INCLUDE zp.ld

    /* Swappable overlays MUST appear before resident .text/.rodata so each
     * overlay's code, switch tables, and string literals stay inside its own bank! */
    .ovl_menu 0x014500 : {
        *(.ovl_menu.entry)
        *(.ovl_menu .ovl_menu.*)
        *ovl_menu.o(.text .text.* .rodata .rodata.*)
    } >ovl_menu

    .ovl_shop 0x024500 : {
        *(.ovl_shop.entry)
        *(.ovl_shop .ovl_shop.*)
        *ovl_shop.o(.text .text.* .rodata .rodata.*)
    } >ovl_shop

    .ovl_play 0x034500 : {
        *(.ovl_play.entry)
        *(.ovl_play .ovl_play.*)
        *ovl_play.o(.text .text.* .rodata .rodata.*)
    } >ovl_play

    .ovl_loader 0x044500 : {
        *(.ovl_loader.entry)
        *(.ovl_loader .ovl_loader.*)
        *ovl_loader.o(.text .text.* .rodata .rodata.*)
    } >ovl_loader

    .ovl_destruct 0x054500 : {
        *(.ovl_destruct.entry)
        *(.ovl_destruct .ovl_destruct.*)
        *ovl_destruct.o(.text .text.* .rodata .rodata.*)
    } >ovl_destruct

    .ovl_extras 0x064500 : {
        *(.ovl_extras.entry)
        *(.ovl_extras .ovl_extras.*)
        *ovl_extras.o(.text .text.* .rodata .rodata.*)
    } >ovl_extras

    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld

    /* Resident BSS in $A000-$CFFF (above the $4000-$9FFF overlay window). */
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        __bss_end = .;
    } >bssram
    __bss_size = __bss_end - __bss_start;

    .noinit (NOLOAD) : {
        *(.noinit .noinit.*)
    } >bssram

    .staging (NOLOAD) : {
        *(.staging .staging.*)
    } >staging
}

NOCROSSREFS(.ovl_menu .ovl_shop .ovl_play .ovl_loader .ovl_destruct .ovl_extras)

/* Soft stack grows down from $D000 inside bssram ($A000-$CFFF). */
__stack = 0xD000;

OUTPUT_FORMAT {
    SHORT(ORIGIN(ram))
    TRIM(ram)
}
