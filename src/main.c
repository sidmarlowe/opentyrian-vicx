/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident entry point: hardware checks, UCI REU auto-loader, IRQ setup,
 * and Episode 1 Mission 1 ("TYRIAN") launcher via OVL_LOADER + OVL_PLAY.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/vicx.h"

#include <stdint.h>

static const char REU_SIG[17] = "OPENTYRIAN-VX01!";

extern uint8_t ovl_menu_boot_test(void);
extern bool    ovl_loader_load_level(uint8_t episode, uint8_t lvl_num, bool reset_player);
extern uint8_t ovl_play_mission(void);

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

    if (!reu_check_sig(REU_SIG))
    {
        c64_print(2, 3, "LOADING OPENTYRIAN.REU VIA UCI...");
        if (!uci_load_reu("opentyrian.reu", REU_SIG))
            halt_msg("OPENTYRIAN.REU NOT LOADED", "ENABLE UCI OR PRELOAD 16 MB REU");
    }

    sys_init();
    tyr_srand(0x1995u);

    /* Phase 3: Load Episode 1, Mission 1 ("TYRIAN", lvlFileNum = 5) via OVL_LOADER */
    bool first = true;
    for (;;)
    {
        if (!ovl_load(OVL_ID_LOADER))
            halt_msg("OVL_LOADER LOAD FAILED", "CHECK OPENTYRIAN.REU");

        if (!ovl_loader_load_level(1u, 5u, first))
            halt_msg("LEVEL LOAD FAILED", "CHECK TYRIAN1.LVL DATA");
        first = false;

        if (!ovl_load(OVL_ID_PLAY))
            halt_msg("OVL_PLAY LOAD FAILED", "CHECK OPENTYRIAN.REU");

        (void)ovl_play_mission();
    }
}
