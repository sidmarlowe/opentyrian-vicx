/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident entry point (Phase 0 boot, hardware check, and overlay test).
 */
#include "hal/overlay.h"
#include "hal/vicx.h"

#include <stdint.h>

static const char REU_SIG[17] = "OPENTYRIAN-VX01!";

/* Overlay entry symbol (linked at $014000, executed at $4000 after ovl_load) */
extern uint8_t ovl_menu_boot_test(void);

static void halt_msg(const char *line1, const char *line2)
{
    VICX_CTRL = 0;
    c64_cls(0, 1);
    c64_print(2, 10, line1);
    if (line2)
        c64_print(2, 12, line2);
    for (;;)
        ;
}

int main(void)
{
    c64_cls(0, 1);
    c64_print(2, 1, "OPENTYRIAN VIC-X BOOT");

    if (!vicx_detect())
        halt_msg("VIC-X HARDWARE NOT DETECTED", "RUN ON VIC-X CORE OR VICE -VICX");

    if ((VICX_CAP_FEAT & (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES)) !=
        (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES))
        halt_msg("VIC-X MISSING REQUIRED FEATURES", "NEEDS BITMAP + TILES + BLITTER");

    if (VICX_CAP_XRAM < 16)
        halt_msg("16 MB REU (XRAM) REQUIRED", "ENABLE 16 MB REU AND RESTART");

    c64u_turbo_enable();

    if (!reu_check_sig(REU_SIG))
        halt_msg("OPENTYRIAN.REU NOT LOADED", "LOAD 16 MB REU IMAGE AND RESTART");

    /* Swap OVL_MENU from XRAM into $4000 via REU DMA and run it */
    if (!ovl_load(OVL_ID_MENU))
        halt_msg("OVERLAY LOAD FAILED", "CHECK OPENTYRIAN.REU DIRECTORY");

    uint8_t ok = ovl_menu_boot_test();
    if (ok != 0x42)
        halt_msg("OVERLAY RETURN MISMATCH", "CHECK LINKER OVERLAY ADDRESS");

    /* Clear boot banner so the 320x200 BITMAP8 picture shines cleanly */
    c64_cls(0, 1);
    c64_print(1, 24, "VIC-X + REU + OVL OK");

    for (;;)
        vicx_wait_vblank();
}
