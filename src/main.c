/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident entry point and top-level overlay state machine:
 *   APP_MENU -> OVL_MENU   (Title, Mode/Episode/Difficulty, Load, Scores, Options)
 *   APP_SHOP -> OVL_SHOP   (Ship Upgrade Shop, Data Cubes, Save Game)
 *   APP_PLAY -> OVL_LOADER + OVL_PLAY (Full 4-Episode Mission Gameplay)
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"

#include <stdint.h>
#include <string.h>

static const char REU_SIG[17] = "OPENTYRIAN-VX01!";

extern uint8_t ovl_menu_run(void);
extern uint8_t ovl_shop_run(void);
extern bool    ovl_loader_load_level(uint8_t episode, uint8_t lvl_num, bool reset_player);
extern uint8_t ovl_play_mission(void);
extern uint8_t ovl_destruct_run(void);
extern uint8_t ovl_extras_run(uint8_t mode);

__attribute__((noinline))
static void halt_msg(const char *msg)
{
    sid_stop_song();
    VICX_CTRL = 0;
    VIC_CTRL1 = 0x1Bu; /* re-enable VIC-II screen so diagnostic text is visible */
    c64_cls(0, 1);
    c64_print(2, 10, msg);
    for (;;)
        ;
}

__attribute__((noinline))
static void must_ovl(ovl_id_t id)
{
    if (!ovl_load(id))
        halt_msg("OVERLAY LOAD ERROR");
}

#if defined(TYR_BOOT_SHOP) || defined(TYR_BOOT_PLAY)
#ifndef TYR_BOOT_EP
#define TYR_BOOT_EP 1u
#endif
#ifndef TYR_BOOT_MISSION
#define TYR_BOOT_MISSION 0u
#endif
static void init_quick_start(void)
{
    memset(&g_player[0], 0, sizeof(g_player[0]));
    g_state.episode     = TYR_BOOT_EP;
    g_state.mission_idx = TYR_BOOT_MISSION;
    g_state.difficulty  = 2u;
    g_state.game_mode   = GMODE_STORY;
    g_state.two_player  = 0u;
    g_player[0].ship_id     = 1u;
    g_player[0].shield_id   = 1u;
    g_player[0].power_id    = 1u;
    g_player[0].front_port  = 1u;
    g_player[0].front_power = 1u;
    g_player[0].cash        = 10000UL;
    g_player[0].is_alive    = 1u;
    tyr_apply_player_loadout(&g_player[0]);
}
#endif

int main(void)
{
    c64_cls(0, 1);
    c64_print(2, 1, "OPENTYRIAN VIC-X");

    if (!vicx_detect() ||
        (VICX_CAP_FEAT & (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES)) !=
        (VICX_FEAT_BITMAP | VICX_FEAT_BLITTER | VICX_FEAT_TILES))
        halt_msg("VIC-X HARDWARE REQUIRED");

    if (VICX_CAP_XRAM < 16)
        halt_msg("16 MB REU REQUIRED");

    c64u_turbo_enable();

    if (!reu_check_sig(REU_SIG))
    {
        c64_print(2, 3, "LOADING OPENTYRIAN.REU...");
        if (!uci_load_reu("opentyrian.reu", REU_SIG))
            halt_msg("OPENTYRIAN.REU NOT LOADED");
    }

    sys_init();
    tyr_srand(0x1995u);
    must_ovl(OVL_ID_LOADER);
    (void)ovl_loader_load_level(0xFFu, 0u, false); /* Initialize g_save via UCI / XRAM */
    c64_cls(0, 1); /* clear boot banner so VIC-II text never peeks through color 0 */
    VIC_CTRL1 = 0x0Bu; /* blank VIC-II (DEN=0) to eliminate all 25 badlines/frame under VIC-X */
    sid_init();

#if defined(TYR_BOOT_SHOP)
    init_quick_start();
    app_state_t state = APP_SHOP;
#elif defined(TYR_BOOT_PLAY)
    init_quick_start();
    app_state_t state = APP_PLAY;
#elif defined(TYR_BOOT_JUKEBOX)
    app_state_t state = APP_JUKEBOX;
#elif defined(TYR_BOOT_DESTRUCT)
    app_state_t state = APP_DESTRUCT;
#elif defined(TYR_BOOT_CREDITS)
    app_state_t state = APP_CREDITS;
#elif defined(TYR_BOOT_ENDING)
    app_state_t state = APP_ENDING;
#elif defined(TYR_BOOT_DEMO)
    g_state.demo_num = TYR_BOOT_DEMO;
    app_state_t state = APP_DEMO;
#else
    app_state_t state = APP_MENU;
#endif

    for (;;)
    {
        if (state == APP_MENU)
        {
            must_ovl(OVL_ID_MENU);
            state = (app_state_t)ovl_menu_run();
        }
        else if (state == APP_SHOP)
        {
            must_ovl(OVL_ID_SHOP);
            state = (app_state_t)ovl_shop_run();
        }
        else if (state == APP_PLAY)
        {
            tyr_mission_t m;
            tyr_get_mission(g_state.episode, g_state.mission_idx, &m);
            if (!m.valid)
            {
                g_state.mission_idx = 0u;
                tyr_get_mission(g_state.episode, 0u, &m);
            }

            must_ovl(OVL_ID_LOADER);
            if (!ovl_loader_load_level(g_state.episode, m.lvl_file_num, false))
                halt_msg("LEVEL LOAD ERROR");

            must_ovl(OVL_ID_PLAY);
            sid_play_song(m.song_id);
            uint8_t cleared = ovl_play_mission();

            /* Record high score */
            uint8_t epi = (uint8_t)((g_state.episode - 1u) & 3u);
            if (g_player[0].score > g_save.high_scores[epi])
            {
                g_save.high_scores[epi] = g_player[0].score;
                g_state.new_highscore = (uint8_t)(epi + 1u);
                (void)tyr_save_commit();
            }

            if (cleared)
            {
                if (m.next_idx == 0xFFu)
                {
                    /* Episode completed! Play Ep 3 ending FMV or scrolling Credits */
                    state = (g_state.episode == 3u) ? APP_ENDING : APP_CREDITS;
                }
                else
                {
                    g_state.mission_idx  = m.next_idx;
                    g_state.just_cleared = 1u;
                    state = APP_SHOP; /* Runs Mission Debrief + branch picker (returns APP_PLAY for Arcade) */
                }
            }
            else
            {
                state = (g_state.game_mode == GMODE_STORY) ? APP_SHOP : APP_MENU;
            }
        }
        else if (state == APP_DEMO)
        {
            must_ovl(OVL_ID_LOADER);
            if (!ovl_loader_load_level(0u, g_state.demo_num, false))
            {
                state = APP_MENU;
                continue;
            }
            must_ovl(OVL_ID_PLAY);
            sid_play_song(g_state.demo_song);
            (void)ovl_play_mission();
            g_state.demo_mode = 0u;
            state = APP_MENU;
        }
        else if (state == APP_DESTRUCT)
        {
            must_ovl(OVL_ID_DESTRUCT);
            state = (app_state_t)ovl_destruct_run();
        }
        else if (state == APP_JUKEBOX || state == APP_CREDITS || state == APP_ENDING)
        {
            must_ovl(OVL_ID_EXTRAS);
            uint8_t em = (state == APP_CREDITS) ? 1u : ((state == APP_ENDING) ? 2u : 0u);
            state = (app_state_t)ovl_extras_run(em);
        }
        else
        {
            state = APP_MENU;
        }
    }
}
