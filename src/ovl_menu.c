/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_MENU ($4000-$9FFF): Displays Tyrian 2.1 title screen (pic #4) from
 * 16 MB XRAM onto VIC-X Layer 0 (320x200 BITMAP8, 256-color palette).
 */
#include "hal/overlay.h"
#include "hal/vicx.h"
#include "tyr_assets.h"

SEC_OVL_MENU_ENTRY uint8_t ovl_menu_boot_test(void)
{
    /* Load Tyrian 2.1 title palette (256 x RGB0 = 1024 B) from XRAM */
    vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint32_t)TYR_PIC_04_PAL * 1024UL));

    /* Copy full 320x200 (64,000 B) Tyrian title backdrop from XRAM -> VRAM $00000 */
    vicx_dma_copy_xram_to_vram(TYR_PIC_04_XRAM, 0x00000UL, 64000u);

    /* Configure Layer 0 as 320x200 BITMAP8 at VRAM $00000 */
    vicx_set_layer0_bitmap8(0x00000UL, 320u);

    /* Layer order: VIC-II text on top (transparent bg) over Layer 0 */
    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((1u << 0) | (0u << 2) | (3u << 4) | (2u << 6));

    /* Enable Layer 0 + transparent VIC-II background */
    VICX_CTRL = VICX_CTRL_L0 | VICX_CTRL_BGTRANS;

    return 0x42;
}
