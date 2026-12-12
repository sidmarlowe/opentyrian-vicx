/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident entry point: hardware checks, UCI REU auto-loader, IRQ setup,
 * and overlay dispatch.
 */
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/vicx.h"

#include <stdint.h>

static const char REU_SIG[17] = "OPENTYRIAN-VX01!";

extern uint8_t ovl_menu_boot_test(void);
extern void    ovl_play_e1l1_bench(void);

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
    c64_print(2, 1, "OPENTYRIAN VIC-X");

    if (!vicx_detect())
        halt_msg("VIC-X HARDWARE NOT DETECTED", "RUN ON VIC-X CORE OR VICE -VICX");

    if ((VICX_CAP_FEAT & (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES)) !=
        (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES))
        halt_msg("VIC-X MISSING REQUIRED FEATURES", "NEEDS BITMAP + TILES + BLITTER");

    if (VICX_CAP_XRAM < 16)
        halt_msg("16 MB REU (XRAM) REQUIRED", "ENABLE 16 MB REU AND RESTART");

    c64u_turbo_enable();

    /* If REU image is not already loaded, attempt automatic UCI load on C64 Ultimate */
    if (!reu_check_sig(REU_SIG))
    {
        c64_print(2, 3, "LOADING OPENTYRIAN.REU VIA UCI...");
        if (!uci_load_reu("opentyrian.reu", REU_SIG))
            halt_msg("OPENTYRIAN.REU NOT LOADED", "ENABLE UCI OR PRELOAD 16 MB REU");
    }

    /* Unmap KERNAL ($01 = $35), start CIA cycle probes & VIC-X frame IRQ */
    sys_init();

    /* Launch Phase 2 live E1L1 3-layer parallax + sprite + HUD showcase via OVL_PLAY */
    if (!ovl_load(OVL_ID_PLAY))
        halt_msg("OVL_PLAY LOAD FAILED", "CHECK OPENTYRIAN.REU");

    ovl_play_e1l1_bench();
    return 0;
}
