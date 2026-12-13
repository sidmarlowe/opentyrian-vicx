/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_MENU ($014000 -> runtime $4000): Authentic Title Screen, New Game
 * (Story / Arcade 1P / Arcade 2P / Super Arcade), Episode 1-4 select,
 * Difficulty select, Load Game, High Scores, and Options.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

SEC_OVL_MENU static uint8_t run_list_menu(const char *header,
                                          const char *const *items,
                                          uint8_t count,
                                          uint8_t start_sel)
{
    uint8_t sel = (start_sel < count) ? start_sel : 0u;
    uint8_t prev_sel = sel;
    bool full_draw = true;

    sid_play_song(SONG_HIGH_SCORE);
    vicx_menu_load_pic(2u, true, true); /* pic #2: red planet + grid */

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            tyr_draw_text_center(160, 14, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, header);
            for (uint8_t i = 0; i < count; ++i)
            {
                uint8_t style = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                tyr_draw_text_center(160, (int16_t)(56 + i * 20), TYR_FONT_SMALL, style, true, items[i]);
            }
            tyr_draw_text_center(160, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true,
                                 "UP/DOWN: SELECT   FIRE/SPACE: OK   STOP: BACK");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            /* In-place 2-row update: zero backdrop copy, zero flash */
            blit_begin_frame();
            tyr_draw_text_center(160, (int16_t)(56 + prev_sel * 20), TYR_FONT_SMALL, TYR_STYLE_SILVER, false, items[prev_sel]);
            tyr_draw_text_center(160, (int16_t)(56 + sel * 20),      TYR_FONT_SMALL, TYR_STYLE_GOLD,   false, items[sel]);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)
        {
            sel = (sel == 0u) ? (uint8_t)(count - 1u) : (uint8_t)(sel - 1u);
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_DOWN)
        {
            sel = (uint8_t)((sel + 1u) % count);
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_OK)
        {
            sid_play_sfx(SFX_CLICK);
            return sel;
        }
        else if (nav & UI_CANCEL)
        {
            sid_play_sfx(SFX_SPRING);
            return 0xFFu;
        }
    }
}

SEC_OVL_MENU static void run_high_scores(void)
{
    static const char *const ep_names[4] = {
        "Episode 1: Escape",
        "Episode 2: Treachery",
        "Episode 3: Mission Suicide",
        "Episode 4: An End to Fate"
    };

    sid_play_song(SONG_HIGH_SCORE);
    vicx_menu_load_pic(2u, true, true);
    vicx_menu_copy_backdrop_to_screen();
    blit_begin_frame();
    tyr_draw_text_center(160, 14, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "High Scores");

    for (uint8_t i = 0; i < 4u; ++i)
    {
        int16_t y = (int16_t)(54 + i * 28);
        tyr_draw_text(28, y, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, ep_names[i]);
        tyr_draw_u32(230, y, TYR_FONT_SMALL, TYR_STYLE_GOLD, g_save.high_scores[i]);
    }
    tyr_draw_text_center(160, 182, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "PRESS FIRE OR SPACE TO RETURN");
    blit_end_frame_flip();

    for (;;)
    {
        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & (UI_OK | UI_CANCEL))
        {
            sid_play_sfx(SFX_CLICK);
            sid_play_song(SONG_TITLE);
            return;
        }
    }
}

SEC_OVL_MENU static void run_options_menu(void)
{
    uint8_t sel = 0u;
    bool dirty = true;
    sid_play_song(SONG_HIGH_SCORE);
    vicx_menu_load_pic(2u, true, true);

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            tyr_draw_text_center(160, 14, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "Options");

            static const char *const labels[5] = {
                "Music", "Sound Effects", "Audio Chip", "Detail Level", "Done"
            };
            static const char *const det_names[3] = { "Low", "Medium", "High" };

            for (uint8_t i = 0; i < 5u; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                int16_t y = (int16_t)(56 + i * 22);
                tyr_draw_text(44, y, TYR_FONT_SMALL, st, true, labels[i]);
                const char *val = NULL;
                if (i == 0u) val = g_save.music_on ? "On" : "Off";
                else if (i == 1u) val = g_save.sfx_on ? "On" : "Off";
                else if (i == 2u) val = g_save.dual_sid ? "Dual SID" : "Single SID";
                else if (i == 3u) val = det_names[g_save.detail_level % 3u];
                if (val)
                    tyr_draw_text(200, y, TYR_FONT_SMALL, st, true, val);
            }
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? 4u : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % 5u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); break; }
        else if (nav & (UI_OK | UI_LEFT | UI_RIGHT))
        {
            if (sel == 0u)      g_save.music_on ^= 1u;
            else if (sel == 1u) g_save.sfx_on ^= 1u;
            else if (sel == 2u) g_save.dual_sid ^= 1u;
            else if (sel == 3u) g_save.detail_level = (uint8_t)((g_save.detail_level + 1u) % 3u);
            else if (sel == 4u && (nav & UI_OK)) { sid_play_sfx(SFX_CLICK); break; }
            sid_apply_settings();
            sid_play_sfx(SFX_CLICK);
            dirty = true;
        }
    }
    (void)tyr_save_commit();
}

SEC_OVL_MENU static bool load_from_slot(uint8_t slot)
{
    if (slot >= TYR_SAVE_SLOTS || !g_save.slots[slot].used)
        return false;
    const tyr_save_slot_t *s = &g_save.slots[slot];
    tyr_player_t *p = &g_player[0];
    memset(p, 0, sizeof(*p));

    g_state.episode     = s->episode;
    g_state.mission_idx = s->mission_idx;
    g_state.difficulty  = s->difficulty;
    g_state.game_mode   = GMODE_STORY;
    g_state.two_player  = 0u;

    p->ship_id     = s->ship_id;
    p->front_port  = s->front_port;
    p->front_power = s->front_power;
    p->rear_port   = s->rear_port;
    p->rear_power  = s->rear_power;
    p->shield_id   = s->shield_id;
    p->power_id    = s->power_id;
    p->opt_left    = s->opt_left;
    p->opt_right   = s->opt_right;
    p->cash        = s->cash;
    p->score       = s->score;
    p->is_alive    = 1u;
    p->lives       = 1u;
    tyr_apply_player_loadout(p);
    return true;
}

SEC_OVL_MENU static bool run_load_menu(void)
{
    uint8_t sel = 0u;
    bool dirty = true;
    sid_play_song(SONG_HIGH_SCORE);
    vicx_menu_load_pic(2u, true, true);

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            tyr_draw_text_center(160, 14, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "Load Game");

            for (uint8_t i = 0; i < TYR_SAVE_SLOTS; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                int16_t y = (int16_t)(52 + i * 20);
                char num[4] = { '#', (char)('1' + i), ':', '\0' };
                tyr_draw_text(24, y, TYR_FONT_SMALL, st, true, num);
                if (g_save.slots[i].used)
                {
                    tyr_draw_text(58, y, TYR_FONT_SMALL, st, true, g_save.slots[i].label);
                    tyr_draw_u32(220, y, TYR_FONT_SMALL, st, g_save.slots[i].score);
                }
                else
                {
                    tyr_draw_text(58, y, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "- EMPTY -");
                }
            }
            tyr_draw_text_center(160, 182, TYR_FONT_TINY, TYR_STYLE_SILVER, true,
                                 "FIRE/SPACE: LOAD   STOP: BACK");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? (uint8_t)(TYR_SAVE_SLOTS - 1u) : (uint8_t)(sel - 1u); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % TYR_SAVE_SLOTS); dirty = true; }
        else if (nav & UI_CANCEL) return false;
        else if (nav & UI_OK)
        {
            if (load_from_slot(sel))
                return true;
        }
    }
}

SEC_OVL_MENU static void setup_new_game(uint8_t mode, uint8_t ep, uint8_t diff)
{
    memset(&g_player[0], 0, sizeof(g_player[0]));
    memset(&g_player[1], 0, sizeof(g_player[1]));

    g_state.episode     = (uint8_t)(ep + 1u);
    g_state.mission_idx = 0u;
    g_state.difficulty  = (uint8_t)(diff + 1u);
    g_state.game_mode   = mode;
    g_state.two_player  = (mode == GMODE_ARCADE_2P) ? 1u : 0u;

    /* Authentic OpenTyrian starter ships per mode (tyrian2.c:3532):
     *   Story: USP Talon (1), 1P Arcade: Stalker (8), 2P Arcade: Silver Ship (11),
     *   Super Arcade: The Stalker 21.126 (13). */
    uint8_t starter_ship = 1u;
    if (mode == GMODE_ARCADE_1P)      starter_ship = 8u;
    else if (mode == GMODE_ARCADE_2P) starter_ship = 11u;
    else if (mode == GMODE_SUPER_ARC) starter_ship = 13u;

    g_player[0].ship_id     = starter_ship;
    g_player[0].shield_id   = 1u;
    g_player[0].power_id    = 1u;
    g_player[0].front_port  = (mode == GMODE_SUPER_ARC) ? 15u : 1u;
    g_player[0].front_power = (mode == GMODE_SUPER_ARC) ? 4u : 1u;
    g_player[0].rear_port   = (mode == GMODE_SUPER_ARC) ? 11u : 0u;
    g_player[0].rear_power  = 1u;
    g_player[0].cash        = (mode == GMODE_STORY) ? (10000UL + (uint32_t)ep * 5000UL) : 0UL;
    g_player[0].score       = 0UL;
    g_player[0].is_alive    = 1u;
    g_player[0].lives       = (mode == GMODE_STORY) ? 1u : 3u;
    tyr_apply_player_loadout(&g_player[0]);

    if (g_state.two_player)
    {
        g_player[1].ship_id     = 12u; /* Nort Ship / Dragonwing for P2 */
        g_player[1].shield_id   = 1u;
        g_player[1].power_id    = 1u;
        g_player[1].front_port  = 15u; /* Vulcan Cannon for P2 */
        g_player[1].front_power = 2u;
        g_player[1].is_alive    = 1u;
        g_player[1].lives       = 3u;
        tyr_apply_player_loadout(&g_player[1]);
    }
}

SEC_OVL_MENU_ENTRY uint8_t ovl_menu_run(void)
{
    static const char *const main_items[7] = {
        "Start New Game",
        "Load Game",
        "High Scores",
        "Options",
        "Jukebox",
        "Destruct!",
        "Extras / Demos"
    };
    static const char *const extras_items[7] = {
        "View Credits",
        "Episode 3 Ending",
        "Demo 1: Tyrian",
        "Demo 2: Savara",
        "Demo 3: Soh Jin",
        "Demo 4: Mines",
        "Demo 5: Deliani"
    };
    static const char *const mode_items[4] = {
        "1 Player Full Game",
        "1 Player Arcade",
        "2 Player Arcade",
        "Super Arcade"
    };
    static const char *const ep_items[4] = {
        "Episode 1: Escape",
        "Episode 2: Treachery",
        "Episode 3: Mission Suicide",
        "Episode 4: An End to Fate"
    };
    static const char *const diff_items[4] = {
        "Easy", "Normal", "Hard", "Impossible"
    };

    vicx_mode_menu();
    sid_play_song(SONG_TITLE);

    uint8_t  sel = 0u;
    uint8_t  prev_sel = 0u;
    uint16_t idle_frames = 0u;
    bool reload_title = true;
    int16_t  item_x[7];

    for (;;)
    {
        if (reload_title)
        {
            reload_title = false;
            vicx_menu_load_pic(4u, true, true); /* pic #4: Tyrian planet + pal 8 */
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();

            /* Original metallic TYRIAN title logo (PLANET_SHAPES, index 146) */
            blit_spr1(11, 4, TYR_SPR1_PLANETS, 146u);

            for (uint8_t i = 0; i < 7u; ++i)
            {
                int16_t mx = (int16_t)(160 - (int16_t)(tyr_text_width(TYR_FONT_SMALL, main_items[i]) >> 1));
                int16_t my = (int16_t)(102 + i * 13);
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                item_x[i] = mx;
                /* Authentic OpenTyrian 4-corner dark outline behind title menu text */
                tyr_draw_text((int16_t)(mx - 1), (int16_t)(my - 1), TYR_FONT_SMALL, TYR_STYLE_SHADOW, false, main_items[i]);
                tyr_draw_text((int16_t)(mx + 1), (int16_t)(my - 1), TYR_FONT_SMALL, TYR_STYLE_SHADOW, false, main_items[i]);
                tyr_draw_text((int16_t)(mx - 1), (int16_t)(my + 1), TYR_FONT_SMALL, TYR_STYLE_SHADOW, false, main_items[i]);
                tyr_draw_text((int16_t)(mx + 1), (int16_t)(my + 1), TYR_FONT_SMALL, TYR_STYLE_SHADOW, false, main_items[i]);
                tyr_draw_text(mx, my, TYR_FONT_SMALL, st, false, main_items[i]);
            }
            tyr_draw_text(4, 192, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "OpenTyrian VIC-X");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            /* In-place 2-row foreground repaint (keeps outline & backdrop intact: zero flash!) */
            blit_begin_frame();
            tyr_draw_text(item_x[prev_sel], (int16_t)(102 + prev_sel * 13), TYR_FONT_SMALL, TYR_STYLE_SILVER, false, main_items[prev_sel]);
            tyr_draw_text(item_x[sel],      (int16_t)(102 + sel * 13),      TYR_FONT_SMALL, TYR_STYLE_GOLD,   false, main_items[sel]);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav != 0u)
        {
            idle_frames = 0u;
        }
        else if (++idle_frames >= 600u)
        {
            /* Auto-launch next authentic Tyrian demo.1..5 attract playback after ~12s idle */
            g_state.demo_num = (uint8_t)((g_state.demo_num % 5u) + 1u);
            return APP_DEMO;
        }

        if (nav & UI_UP)
        {
            sel = (sel == 0u) ? 6u : (uint8_t)(sel - 1u);
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_DOWN)
        {
            sel = (uint8_t)((sel + 1u) % 7u);
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_OK)
        {
            sid_play_sfx(SFX_CLICK);
            if (sel == 0u)
            {
                uint8_t mode = run_list_menu("Select Game Mode", mode_items, 4u, 0u);
                if (mode != 0xFFu)
                {
                    uint8_t ep = run_list_menu("Select Episode", ep_items, 4u, 0u);
                    if (ep != 0xFFu)
                    {
                        uint8_t diff = run_list_menu("Select Difficulty", diff_items, 4u, 1u);
                        if (diff != 0xFFu)
                        {
                            setup_new_game(mode, ep, diff);
                            return (mode == GMODE_STORY) ? APP_SHOP : APP_PLAY;
                        }
                    }
                }
                reload_title = true;
            }
            else if (sel == 1u)
            {
                if (run_load_menu())
                    return APP_SHOP;
                reload_title = true;
            }
            else if (sel == 2u)
            {
                run_high_scores();
                reload_title = true;
            }
            else if (sel == 3u)
            {
                run_options_menu();
                reload_title = true;
            }
            else if (sel == 4u)
            {
                return APP_JUKEBOX;
            }
            else if (sel == 5u)
            {
                return APP_DESTRUCT;
            }
            else if (sel == 6u)
            {
                uint8_t ex = run_list_menu("Extras and Demos", extras_items, 7u, 0u);
                if (ex == 0u)
                    return APP_CREDITS;
                if (ex == 1u)
                    return APP_ENDING;
                if (ex >= 2u && ex <= 6u)
                {
                    g_state.demo_num = (uint8_t)(ex - 1u);
                    return APP_DEMO;
                }
                reload_title = true;
            }
        }
    }
}
