/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_SHOP ($025000 -> runtime $5000): Inter-mission Ship Upgrade Shop
 * (pic #1), Data Cube reader (cubetxt1..4.dat + FACE_SHAPES), Save Game,
 * and Episode 1-4 mission progression.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

static tyr_mission_t cur_mission;
static tyr_cube_t    cur_cube;

SEC_OVL_SHOP static void draw_shop_left_panel(void)
{
    const tyr_player_t *p = &g_player[0];

    /* Draw player's equipped ship floating in the left preview bay of pic #1 */
    asset_get_spr2_bank(TYR_BANK_SHIPS, &g_state.bank_ships);
    uint16_t sgr = p->ship_gr ? p->ship_gr : 233u;
    blit_sprite2x2_bank(60, 68, &g_state.bank_ships, sgr);

    /* Mission label inside top of preview bay */
    tyr_draw_text_center(72, 24, TYR_FONT_TINY, TYR_STYLE_GOLD, true, cur_mission.name);

    /* Credits readout in bottom-left recessed slot of pic #1 */
    tyr_draw_text(54, 176, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "$");
    tyr_draw_u32(62, 176, TYR_FONT_TINY, TYR_STYLE_GOLD, p->cash);

    /* Armor & Shield miniature bars inside the bottom-left gauges */
    uint16_t arm_w = (uint16_t)(p->armor_max * 2u);
    if (arm_w > 34u) arm_w = 34u;
    uint16_t shd_w = (uint16_t)(p->shield_max);
    if (shd_w > 34u) shd_w = 34u;
    blit_fill_clip(40, 157, arm_w, 6u, 234u);
    blit_fill_clip(102, 157, shd_w, 6u, 154u);
}

SEC_OVL_SHOP static void shop_get_cube(uint8_t episode, uint8_t cube_id_1based, tyr_cube_t *out)
{
    if (episode < 1u || episode > 4u || cube_id_1based < 1u || cube_id_1based > TYR_CUBES_PER_EP)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint16_t flat = (uint16_t)((uint16_t)(episode - 1u) * TYR_CUBES_PER_EP + (uint8_t)(cube_id_1based - 1u));
    reu_read(out, TYR_CUBES_XRAM + (uint32_t)flat * sizeof(*out), sizeof(*out));
}

SEC_OVL_SHOP static void shop_save_to_slot(uint8_t slot)
{
    if (slot >= TYR_SAVE_SLOTS)
        return;
    tyr_save_slot_t *s = &g_save.slots[slot];
    const tyr_player_t *p = &g_player[0];
    s->used        = 1u;
    s->episode     = g_state.episode;
    s->mission_idx = g_state.mission_idx;
    s->difficulty  = g_state.difficulty;
    s->ship_id     = p->ship_id;
    s->front_port  = p->front_port;
    s->front_power = p->front_power;
    s->rear_port   = p->rear_port;
    s->rear_power  = p->rear_power;
    s->shield_id   = p->shield_id;
    s->power_id    = p->power_id;
    s->opt_left    = p->opt_left;
    s->opt_right   = p->opt_right;
    s->cash        = p->cash;
    s->score       = p->score;

    memcpy(s->label, cur_mission.name, 15u);
    s->label[15] = '\0';
    (void)tyr_save_commit();
}

SEC_OVL_SHOP static void run_datacubes(void)
{
    if (cur_mission.cube_count == 0u)
        return;

    uint8_t idx = 0u;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            shop_get_cube(g_state.episode, cur_mission.cubes[idx], &cur_cube);
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();

            /* Left panel: face portrait + cube counter */
            if (cur_cube.face_id > 0u)
                blit_spr1(34, 42, TYR_SPR1_FACES, (uint8_t)(cur_cube.face_id - 1u));
            tyr_draw_text_center(72, 24, TYR_FONT_TINY, TYR_STYLE_GOLD, true, "DATA CUBE");
            char pg[8] = { (char)('1' + idx), '/', (char)('0' + cur_mission.cube_count), '\0' };
            tyr_draw_text_center(72, 128, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, pg);

            /* Right panel: Cube title + word-wrapped body lines (26 chars/line) */
            tyr_draw_text(164, 12, TYR_FONT_TINY, TYR_STYLE_GOLD, true, cur_cube.title);

            const char *src = cur_cube.body;
            int16_t y = 32;
            char line[28];
            while (*src && y <= 176)
            {
                uint8_t len = 0u;
                uint8_t last_sp = 0u;
                while (src[len] && src[len] != '\n' && len < 26u)
                {
                    if (src[len] == ' ')
                        last_sp = len;
                    line[len] = src[len];
                    len++;
                }
                if (src[len] && src[len] != '\n' && last_sp > 8u)
                    len = last_sp;
                line[len] = '\0';
                tyr_draw_text(164, y, TYR_FONT_TINY, TYR_STYLE_SILVER, true, line);
                src += len;
                while (*src == ' ' || *src == '\n') src++;
                y += 10;
            }
            tyr_draw_text(164, 188, TYR_FONT_TINY, TYR_STYLE_GOLD, true,
                          "LEFT/RIGHT: CUBE   STOP: BACK");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_LEFT)
        {
            idx = (idx == 0u) ? (uint8_t)(cur_mission.cube_count - 1u) : (uint8_t)(idx - 1u);
            dirty = true;
        }
        else if (nav & (UI_RIGHT | UI_OK))
        {
            if (idx + 1u < cur_mission.cube_count) { idx++; dirty = true; }
            else if (nav & UI_OK) break;
        }
        else if (nav & UI_CANCEL)
        {
            break;
        }
    }
}

SEC_OVL_SHOP static void run_save_slots(void)
{
    uint8_t sel = 0u;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "SAVE GAME");

            for (uint8_t i = 0; i < TYR_SAVE_SLOTS; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                int16_t y = (int16_t)(42 + i * 20);
                char num[4] = { '#', (char)('1' + i), ' ', '\0' };
                tyr_draw_text(166, y, TYR_FONT_TINY, st, true, num);
                tyr_draw_text(184, y, TYR_FONT_TINY, st, true,
                              g_save.slots[i].used ? g_save.slots[i].label : "- EMPTY -");
            }
            tyr_draw_text(166, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: SAVE   STOP: BACK");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? (uint8_t)(TYR_SAVE_SLOTS - 1u) : (uint8_t)(sel - 1u); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % TYR_SAVE_SLOTS); dirty = true; }
        else if (nav & UI_CANCEL) break;
        else if (nav & UI_OK)
        {
            shop_save_to_slot(sel);
            dirty = true;
            break;
        }
    }
}

SEC_OVL_SHOP static void run_upgrade_category(uint8_t cat)
{
    tyr_player_t *p = &g_player[0];
    uint8_t items[8];
    uint8_t count = 0u;
    const char *title = "UPGRADE";

    if (cat == 0u)      { title = "SHIPS";      memcpy(items, cur_mission.ships, 4u);  count = 4u; }
    else if (cat == 1u) { title = "FRONT GUN";  memcpy(items, cur_mission.front, 8u);  count = 8u; }
    else if (cat == 2u) { title = "REAR GUN";   memcpy(items, cur_mission.rear, 6u);   count = 6u; }
    else if (cat == 3u) { title = "SHIELDS";    memcpy(items, cur_mission.shield, 4u); count = 4u; }
    else                { title = "GENERATORS"; memcpy(items, cur_mission.power, 4u);  count = 4u; }

    /* Compact non-zero entries (keep 0 only for Rear Gun "None") */
    uint8_t list[8];
    uint8_t n = 0u;
    for (uint8_t i = 0; i < count; ++i)
    {
        if (items[i] != 0u || (cat == 2u && i == 0u))
            list[n++] = items[i];
    }
    if (n == 0u)
        return;

    uint8_t sel = 0u;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, title);

            for (uint8_t i = 0; i < n; ++i)
            {
                uint8_t id = list[i];
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                int16_t y = (int16_t)(40 + i * 16);
                char name[20];
                uint16_t cost = 0u;

                if (cat == 0u)
                {
                    tyr_ship_t s; tyr_get_ship(id, &s);
                    memcpy(name, s.name, 16u); name[16] = '\0'; cost = s.cost;
                }
                else if (cat == 1u || cat == 2u)
                {
                    tyr_weapon_port_t wp; tyr_get_weapon_port(id, &wp);
                    memcpy(name, wp.name, 16u); name[16] = '\0'; cost = wp.cost;
                }
                else if (cat == 3u)
                {
                    tyr_shield_t sh; tyr_get_shield(id, &sh);
                    memcpy(name, sh.name, 16u); name[16] = '\0'; cost = sh.cost;
                }
                else
                {
                    tyr_power_t pw; tyr_get_power(id, &pw);
                    memcpy(name, pw.name, 16u); name[16] = '\0'; cost = pw.cost;
                }

                tyr_draw_text(164, y, TYR_FONT_TINY, st, true, name);
                tyr_draw_u32(276, y, TYR_FONT_TINY, st, cost);
            }
            tyr_draw_text(164, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: BUY   STOP: BACK");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? (uint8_t)(n - 1u) : (uint8_t)(sel - 1u); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % n); dirty = true; }
        else if (nav & UI_CANCEL) break;
        else if (nav & UI_OK)
        {
            uint8_t id = list[sel];
            uint16_t cost = 0u, refund = 0u;
            if (cat == 0u)
            {
                tyr_ship_t s1, s0; tyr_get_ship(id, &s1); tyr_get_ship(p->ship_id, &s0);
                cost = s1.cost; refund = s0.cost;
                if (p->cash + refund >= cost) { p->cash = p->cash + refund - cost; p->ship_id = id; }
            }
            else if (cat == 1u)
            {
                tyr_weapon_port_t w1, w0; tyr_get_weapon_port(id, &w1); tyr_get_weapon_port(p->front_port, &w0);
                cost = w1.cost; refund = w0.cost;
                if (p->cash + refund >= cost) { p->cash = p->cash + refund - cost; p->front_port = id; p->front_power = 1u; }
            }
            else if (cat == 2u)
            {
                tyr_weapon_port_t w1, w0; tyr_get_weapon_port(id, &w1); tyr_get_weapon_port(p->rear_port, &w0);
                cost = w1.cost; refund = w0.cost;
                if (p->cash + refund >= cost) { p->cash = p->cash + refund - cost; p->rear_port = id; p->rear_power = 1u; }
            }
            else if (cat == 3u)
            {
                tyr_shield_t s1, s0; tyr_get_shield(id, &s1); tyr_get_shield(p->shield_id, &s0);
                cost = s1.cost; refund = s0.cost;
                if (p->cash + refund >= cost) { p->cash = p->cash + refund - cost; p->shield_id = id; }
            }
            else
            {
                tyr_power_t pw1, pw0; tyr_get_power(id, &pw1); tyr_get_power(p->power_id, &pw0);
                cost = pw1.cost; refund = pw0.cost;
                if (p->cash + refund >= cost) { p->cash = p->cash + refund - cost; p->power_id = id; }
            }
            tyr_apply_player_loadout(p);
            sid_play_sfx(SFX_ITEM);
            dirty = true;
        }
    }
}

SEC_OVL_SHOP static void run_upgrade_menu(void)
{
    static const char *const cats[7] = {
        "SHIP TYPE",
        "FRONT WEAPON",
        "REAR WEAPON",
        "UPGRADE FRONT PWR",
        "SHIELD",
        "GENERATOR",
        "DONE"
    };

    uint8_t sel = 0u;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "UPGRADE SHIP");

            for (uint8_t i = 0; i < 7u; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                tyr_draw_text(168, (int16_t)(42 + i * 19), TYR_FONT_SMALL, st, true, cats[i]);
            }
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? 6u : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % 7u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); break; }
        else if (nav & UI_OK)
        {
            if (sel == 0u)      { sid_play_sfx(SFX_CLICK); run_upgrade_category(0u); }
            else if (sel == 1u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(1u); }
            else if (sel == 2u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(2u); }
            else if (sel == 3u)
            {
                /* Upgrade Front Gun Power Level 1..11 */
                tyr_player_t *p = &g_player[0];
                uint16_t pcost = (uint16_t)(p->front_power * 1500u);
                if (p->front_power < 11u && p->cash >= pcost)
                {
                    p->cash -= pcost;
                    p->front_power++;
                    sid_play_sfx(SFX_POWERUP);
                }
                else
                {
                    sid_play_sfx(SFX_CLINK);
                }
            }
            else if (sel == 4u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(3u); }
            else if (sel == 5u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(4u); }
            else { sid_play_sfx(SFX_CLICK); break; }
            dirty = true;
        }
    }
}

SEC_OVL_SHOP_ENTRY uint8_t ovl_shop_run(void)
{
    tyr_get_mission(g_state.episode, g_state.mission_idx, &cur_mission);
    if (!cur_mission.valid)
    {
        g_state.mission_idx = 0u;
        tyr_get_mission(g_state.episode, 0u, &cur_mission);
    }

    vicx_mode_menu();
    sid_play_song(SONG_BUY_SELL);
    vicx_menu_load_pic(1u, true, true); /* pic #1: Ship Upgrade Shop frame + pal 0 */

    static const char *const shop_items[5] = {
        "PLAY NEXT LEVEL",
        "UPGRADE SHIP",
        "DATA CUBES",
        "SAVE GAME",
        "MAIN MENU"
    };

    uint8_t sel = 0u;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();

            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "TYRIAN COMMAND");

            /* Draw Data Cube icons in top-right if cubes are available */
            for (uint8_t c = 0; c < cur_mission.cube_count; ++c)
                blit_spr1((int16_t)(190 + c * 18), 34, TYR_SPR1_OPTIONS, 34u);

            for (uint8_t i = 0; i < 5u; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                tyr_draw_text(168, (int16_t)(60 + i * 22), TYR_FONT_SMALL, st, true, shop_items[i]);
            }
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? 4u : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % 5u); sid_play_sfx(SFX_CURSOR); dirty = true; }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); return APP_MENU; }
        else if (nav & UI_OK)
        {
            sid_play_sfx(SFX_CLICK);
            if (sel == 0u)      return APP_PLAY;
            else if (sel == 1u) { run_upgrade_menu(); dirty = true; }
            else if (sel == 2u) { run_datacubes(); dirty = true; }
            else if (sel == 3u) { run_save_slots(); dirty = true; }
            else if (sel == 4u) return APP_MENU;
        }
    }
}
