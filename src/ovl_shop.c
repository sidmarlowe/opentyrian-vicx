/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_SHOP ($015000 -> runtime $4B00): Inter-mission Ship Upgrade Shop
 * (pic #1) with Left/Right Sidekicks, Rear Power upgrades, full equipment
 * preview (shield halo + weapon/sidekick icons), Data Cube reader, Save Game,
 * Mission Debrief (Destruction % + Bonus), and Branching Level Select.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

#define TYR_BANK_SHOP_ICONS (TYR_BANK_NEWSH_BASE + 1u) /* newsh1.shp */

#define cur_mission (*(tyr_mission_t *)g_enemies)
#define cur_cube    (*(tyr_cube_t *)((uint8_t *)g_enemies + sizeof(tyr_mission_t)))

SEC_OVL_SHOP static void draw_shop_left_panel(void)
{
    const tyr_player_t *p = &g_player[0];
    spr2_bank_info_t icons;

    asset_get_spr2_bank(TYR_BANK_SHIPS, &g_state.bank_ships);
    asset_get_spr2_bank(TYR_BANK_SHOP_ICONS, &icons);

    /* Glowing Shield Halo around the ship preview bay (game_menu.c:1724) */
    if (p->shield_id > 0u)
        blit_spr1(28, 23, TYR_SPR1_OPTIONS, 26u);

    /* Equipped Front & Rear Weapon icons */
    if (p->front_port > 0u)
    {
        tyr_weapon_port_t wp;
        tyr_get_weapon_port(p->front_port, &wp);
        if (wp.itemgraphic > 0u)
            blit_sprite2x2_bank(60, 34, &icons, wp.itemgraphic);
    }
    if (p->rear_port > 0u)
    {
        tyr_weapon_port_t wp;
        tyr_get_weapon_port(p->rear_port, &wp);
        if (wp.itemgraphic > 0u)
            blit_sprite2x2_bank(60, 102, &icons, wp.itemgraphic);
    }

    /* Equipped Left & Right Sidekick icons (game_menu.c:1720-1721) */
    if (p->opt_left > 0u)
    {
        tyr_option_t opt;
        tyr_get_option(p->opt_left, &opt);
        if (opt.itemgraphic > 0u)
            blit_sprite2x2_bank(3, 84, &icons, opt.itemgraphic);
    }
    if (p->opt_right > 0u)
    {
        tyr_option_t opt;
        tyr_get_option(p->opt_right, &opt);
        if (opt.itemgraphic > 0u)
            blit_sprite2x2_bank(129, 84, &icons, opt.itemgraphic);
    }

    /* Player's equipped ship centered in preview bay */
    uint16_t sgr = p->ship_gr ? p->ship_gr : 233u;
    blit_sprite2x2_bank(60, 68, &g_state.bank_ships, sgr);

    /* Mission label inside bottom of preview bay (clear of top Shield Halo) */
    tyr_draw_text_center(72, 138, TYR_FONT_TINY, TYR_STYLE_GOLD, true, cur_mission.name);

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

/* Mission Debrief screen (Destruction % + Bonus + Branching Level Select) */
SEC_OVL_SHOP static void run_mission_debrief(void)
{
    tyr_mission_t alt_m;
    bool has_branch = false;
    if (cur_mission.alt_idx != 0xFFu)
    {
        tyr_get_mission(g_state.episode, cur_mission.alt_idx, &alt_m);
        has_branch = (alt_m.valid != 0u);
    }

    uint16_t tot = g_state.total_enemies;
    uint16_t kil = g_state.enemies_killed;
    if (kil > tot) tot = kil;
    uint8_t pct = 100u;
    if (tot > 0u)
    {
        uint32_t num = ((uint32_t)kil << 6) + ((uint32_t)kil << 5) + ((uint32_t)kil << 2);
        pct = 0u;
        while (num >= tot && pct < 100u)
        {
            num -= tot;
            pct++;
        }
    }
    uint32_t bonus = ((uint32_t)pct << 3) + ((uint32_t)pct << 1);
    g_player[0].cash  += bonus;
    g_player[0].score += bonus;

    vicx_menu_load_pic(2u, true, true);
    uint8_t sel = 0u;
    uint8_t prev_sel = 0u;
    bool full_draw = true;

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            tyr_draw_text_center(160, 14, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "Mission Complete");

            tyr_draw_text(44, 54, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "Destruction:");
            tyr_draw_u32(188, 54, TYR_FONT_SMALL, TYR_STYLE_GOLD, pct);
            tyr_draw_text(224, 54, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "%");

            tyr_draw_text(44, 74, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "Bonus Credits:");
            tyr_draw_u32(188, 74, TYR_FONT_SMALL, TYR_STYLE_GOLD, bonus);

            tyr_draw_text(44, 94, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "Total Score:");
            tyr_draw_u32(188, 94, TYR_FONT_SMALL, TYR_STYLE_GOLD, g_player[0].score);

            if (has_branch)
            {
                tyr_draw_text_center(160, 122, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "Select Next Mission:");
                tyr_draw_text_center(160, 142, TYR_FONT_SMALL, (sel == 0u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, true, cur_mission.name);
                tyr_draw_text_center(160, 158, TYR_FONT_SMALL, (sel == 1u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, true, alt_m.name);
            }
            else
            {
                tyr_draw_text_center(160, 134, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "Next Destination:");
                tyr_draw_text_center(160, 152, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, cur_mission.name);
            }

            tyr_draw_text_center(160, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true,
                                 has_branch ? "UP/DOWN: CHOOSE   FIRE/SPACE: CONTINUE"
                                            : "PRESS FIRE OR SPACE TO CONTINUE");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (has_branch && prev_sel != sel)
        {
            blit_begin_frame();
            tyr_draw_text_center(160, 142, TYR_FONT_SMALL, (sel == 0u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, false, cur_mission.name);
            tyr_draw_text_center(160, 158, TYR_FONT_SMALL, (sel == 1u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, false, alt_m.name);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (has_branch && (nav & (UI_UP | UI_DOWN)))
        {
            sel ^= 1u;
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & (UI_OK | UI_CANCEL))
        {
            sid_play_sfx(SFX_CLICK);
            if (has_branch && sel == 1u)
            {
                g_state.mission_idx = cur_mission.alt_idx;
                cur_mission = alt_m;
            }
            return;
        }
    }
}

SEC_OVL_SHOP static void run_datacubes(void)
{
    static const uint8_t face_pal[12] = {
        1u, 2u, 3u, 4u, 6u, 9u, 11u, 12u, 16u, 13u, 14u, 15u
    };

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
            uint8_t fp = (cur_cube.face_id >= 1u && cur_cube.face_id <= 12u)
                       ? face_pal[cur_cube.face_id - 1u] : 0u;
            vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint16_t)fp << 10));
            blit_begin_frame();

            if (cur_cube.face_id >= 1u && cur_cube.face_id <= 12u)
                blit_spr1(34, 42, TYR_SPR1_FACES, (uint8_t)(cur_cube.face_id - 1u));
            tyr_draw_text_center(72, 24, TYR_FONT_TINY, TYR_STYLE_GOLD, true, "DATA CUBE");
            char pg[8] = { (char)('1' + idx), '/', (char)('0' + cur_mission.cube_count), '\0' };
            tyr_draw_text_center(72, 128, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, pg);

            tyr_draw_text(164, 12, TYR_FONT_TINY, TYR_STYLE_GOLD, true, cur_cube.title);

            const char *src = cur_cube.body;
            int16_t y = 32;
            char line[28];
            while (*src && y <= 176)
            {
                uint8_t len = 0u;
                while (*src == ' ') src++;
                while (src[len] && src[len] != '\n' && len < 26u)
                    len++;
                if (len == 26u && src[len] && src[len] != ' ')
                {
                    uint8_t back = len;
                    while (back > 8u && src[back - 1u] != ' ') back--;
                    if (back > 8u) len = back;
                }
                memcpy(line, src, len);
                line[len] = '\0';
                tyr_draw_text(164, y, TYR_FONT_TINY, TYR_STYLE_SILVER, true, line);
                src += len;
                if (*src == '\n') src++;
                y += 10;
            }
            tyr_draw_text(164, 188, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "L/R: NEXT   STOP: BACK");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_LEFT)
        {
            idx = (idx == 0u) ? (uint8_t)(cur_mission.cube_count - 1u) : (uint8_t)(idx - 1u);
            sid_play_sfx(SFX_CURSOR);
            dirty = true;
        }
        else if (nav & (UI_RIGHT | UI_OK))
        {
            if (idx + 1u < cur_mission.cube_count) { idx++; sid_play_sfx(SFX_CURSOR); dirty = true; }
            else if (nav & UI_OK) break;
        }
        else if (nav & UI_CANCEL)
        {
            sid_play_sfx(SFX_SPRING);
            break;
        }
    }

    vicx_menu_copy_backdrop_to_screen();
    vicx_load_palette_xram(TYR_PAL_BASE_XRAM);
}

SEC_OVL_SHOP static void draw_save_slot_row(uint8_t i, uint8_t st, bool shadow)
{
    int16_t y = (int16_t)(38 + i * 20);
    if (i >= TYR_SAVE_SLOTS)
    {
        tyr_draw_text(164, y, TYR_FONT_TINY, st, shadow, "Done");
        return;
    }
    char num[4] = { '#', (char)('1' + i), ':', '\0' };
    tyr_draw_text(164, y, TYR_FONT_TINY, st, shadow, num);
    if (g_save.slots[i].used)
        tyr_draw_text(184, y, TYR_FONT_TINY, st, shadow, g_save.slots[i].label);
    else
        tyr_draw_text(184, y, TYR_FONT_TINY, TYR_STYLE_SILVER, shadow, "- Empty -");
}

SEC_OVL_SHOP static void run_save_slots(void)
{
    const uint8_t rows = (uint8_t)(TYR_SAVE_SLOTS + 1u);
    uint8_t sel = 0u;
    uint8_t prev_sel = 0u;
    bool full_draw = true;

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "Save Game");

            for (uint8_t i = 0; i < rows; ++i)
                draw_save_slot_row(i, (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, true);
            tyr_draw_text(164, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: SAVE   STOP: BACK");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            blit_begin_frame();
            draw_save_slot_row(prev_sel, TYR_STYLE_SILVER, false);
            draw_save_slot_row(sel, TYR_STYLE_GOLD, false);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? (uint8_t)(rows - 1u) : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % rows); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); break; }
        else if (nav & UI_OK)
        {
            if (sel >= TYR_SAVE_SLOTS)
            {
                sid_play_sfx(SFX_SPRING);
                break;
            }
            shop_save_to_slot(sel);
            sid_play_sfx(SFX_ITEM);
            full_draw = true;
        }
    }
}

/* Categories: 0=Ship, 1=Front, 2=Rear, 3=Shield, 4=Generator, 5=Left Opt, 6=Right Opt */
SEC_OVL_SHOP static uint16_t get_cat_item_info(uint8_t cat, uint8_t id, char *name_out)
{
    uint16_t cost = 0u;
    if (cat == 0u)
    {
        tyr_ship_t s; tyr_get_ship(id, &s);
        memcpy(name_out, s.name, 16u); cost = s.cost;
    }
    else if (cat == 1u || cat == 2u)
    {
        tyr_weapon_port_t wp; tyr_get_weapon_port(id, &wp);
        memcpy(name_out, wp.name, 16u); cost = wp.cost;
    }
    else if (cat == 3u)
    {
        tyr_shield_t sh; tyr_get_shield(id, &sh);
        memcpy(name_out, sh.name, 16u); cost = sh.cost;
    }
    else if (cat == 4u)
    {
        tyr_power_t pw; tyr_get_power(id, &pw);
        memcpy(name_out, pw.name, 16u); cost = pw.cost;
    }
    else
    {
        tyr_option_t opt; tyr_get_option(id, &opt);
        memcpy(name_out, opt.name, 16u); cost = opt.cost;
    }
    name_out[16] = '\0';
    if (id == 0u && name_out[0] == '\0')
        strcpy(name_out, "None");
    return cost;
}

SEC_OVL_SHOP static void draw_cat_row(uint8_t cat, uint8_t row, uint8_t id, bool is_done, uint8_t st, bool shadow)
{
    int16_t y = (int16_t)(34 + row * 14);
    if (is_done)
    {
        tyr_draw_text(164, y, TYR_FONT_TINY, st, shadow, "Done");
        return;
    }
    char name[18];
    uint16_t cost = get_cat_item_info(cat, id, name);
    tyr_draw_text(164, y, TYR_FONT_TINY, st, shadow, name);
    tyr_draw_u32(274, y, TYR_FONT_TINY, st, cost);
}

/* Authentic Tyrian weapon upgrade progression (tri[p] = p*(p+1)/2):
 * Upgrade Lv p (1..10) -> p+1 costs base * tri[p]; total value at Lv p is base * cum[p]. */
SEC_OVL_SHOP static uint32_t wpn_upgrade_cost(uint8_t port_id, uint8_t cur_pwr)
{
    static const uint8_t tri[11] = { 0u, 1u, 3u, 6u, 10u, 15u, 21u, 28u, 36u, 45u, 55u };
    if (port_id == 0u || cur_pwr < 1u || cur_pwr > 10u)
        return 0UL;
    tyr_weapon_port_t wp;
    tyr_get_weapon_port(port_id, &wp);
    return (uint32_t)wp.cost * (uint32_t)tri[cur_pwr];
}

SEC_OVL_SHOP static uint32_t wpn_total_value(uint8_t port_id, uint8_t cur_pwr)
{
    static const uint8_t cum[12] = { 0u, 1u, 2u, 5u, 11u, 21u, 36u, 57u, 85u, 121u, 166u, 221u };
    if (port_id == 0u)
        return 0UL;
    if (cur_pwr < 1u) cur_pwr = 1u;
    if (cur_pwr > 11u) cur_pwr = 11u;
    tyr_weapon_port_t wp;
    tyr_get_weapon_port(port_id, &wp);
    return (uint32_t)wp.cost * (uint32_t)cum[cur_pwr];
}

SEC_OVL_SHOP static void run_upgrade_category(uint8_t cat)
{
    tyr_player_t *p = &g_player[0];
    uint8_t items[8];
    uint8_t count = 0u;
    uint8_t equipped = 0u;
    const char *title = "Upgrade";

    if (cat == 0u)      { title = "Ship Type";      memcpy(items, cur_mission.ships, 4u);     count = 4u; equipped = p->ship_id; }
    else if (cat == 1u) { title = "Front Weapon";   memcpy(items, cur_mission.front, 8u);     count = 8u; equipped = p->front_port; }
    else if (cat == 2u) { title = "Rear Weapon";    memcpy(items, cur_mission.rear, 6u);      count = 6u; equipped = p->rear_port; }
    else if (cat == 3u) { title = "Shields";        memcpy(items, cur_mission.shield, 4u);    count = 4u; equipped = p->shield_id; }
    else if (cat == 4u) { title = "Generators";     memcpy(items, cur_mission.power, 4u);     count = 4u; equipped = p->power_id; }
    else if (cat == 5u) { title = "Left Sidekick";  memcpy(items, cur_mission.opt_left, 6u);  count = 6u; equipped = p->opt_left; }
    else                { title = "Right Sidekick"; memcpy(items, cur_mission.opt_right, 6u); count = 6u; equipped = p->opt_right; }

    /* Compact unique entries, always allowing None (0) for Rear & Sidekicks,
     * and always keeping the currently equipped item visible in the list. */
    uint8_t list[9];
    uint8_t n = 0u;
    bool has_eq = false;
    bool allow_zero = (cat == 2u || cat >= 5u);

    for (uint8_t i = 0; i < count; ++i)
    {
        uint8_t id = items[i];
        if (id == 0u && !(allow_zero && i == 0u))
            continue;
        bool dup = false;
        for (uint8_t j = 0; j < n; ++j)
            if (list[j] == id) dup = true;
        if (!dup && n < 8u)
        {
            list[n++] = id;
            if (id == equipped) has_eq = true;
        }
    }
    if (!has_eq && (equipped != 0u || allow_zero) && n < 9u)
        list[n++] = equipped;
    if (n == 0u)
        return;

    uint8_t rows = (uint8_t)(n + 1u);
    uint8_t sel = 0u;
    for (uint8_t i = 0; i < n; ++i)
        if (list[i] == equipped) { sel = i; break; }
    uint8_t prev_sel = sel;
    bool full_draw = true;

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, title);

            for (uint8_t i = 0; i < rows; ++i)
                draw_cat_row(cat, i, (i < n) ? list[i] : 0u, (i >= n),
                             (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, true);
            tyr_draw_text(164, 184, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: BUY   STOP: BACK");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            blit_begin_frame();
            draw_cat_row(cat, prev_sel, (prev_sel < n) ? list[prev_sel] : 0u, (prev_sel >= n), TYR_STYLE_SILVER, false);
            draw_cat_row(cat, sel,      (sel < n)      ? list[sel]      : 0u, (sel >= n),      TYR_STYLE_GOLD,   false);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? (uint8_t)(rows - 1u) : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % rows); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); break; }
        else if (nav & UI_OK)
        {
            if (sel >= n)
            {
                sid_play_sfx(SFX_SPRING);
                break;
            }
            uint8_t id = list[sel];
            uint8_t cur_id = 0u;
            if (cat == 0u)      cur_id = p->ship_id;
            else if (cat == 1u) cur_id = p->front_port;
            else if (cat == 2u) cur_id = p->rear_port;
            else if (cat == 3u) cur_id = p->shield_id;
            else if (cat == 4u) cur_id = p->power_id;
            else if (cat == 5u) cur_id = p->opt_left;
            else                cur_id = p->opt_right;

            if (id == cur_id)
                continue;

            char tmp[18];
            uint32_t cost   = get_cat_item_info(cat, id, tmp);
            uint32_t refund = (cat == 1u) ? wpn_total_value(cur_id, p->front_power)
                            : (cat == 2u) ? wpn_total_value(cur_id, p->rear_power)
                                          : (uint32_t)get_cat_item_info(cat, cur_id, tmp);
            if (p->cash + refund >= cost)
            {
                p->cash = p->cash + refund - cost;
                if (cat == 0u)      p->ship_id = id;
                else if (cat == 1u) { p->front_port = id; p->front_power = 1u; }
                else if (cat == 2u) { p->rear_port  = id; p->rear_power  = (id > 0u) ? 1u : 0u; }
                else if (cat == 3u) p->shield_id = id;
                else if (cat == 4u) p->power_id  = id;
                else if (cat == 5u) p->opt_left  = id;
                else                p->opt_right = id;
                tyr_apply_player_loadout(p);
                sid_play_sfx(SFX_ITEM);
                full_draw = true;
            }
            else
            {
                sid_play_sfx(SFX_CLINK);
            }
        }
    }
}

SEC_OVL_SHOP static void draw_upgrade_row(uint8_t i, uint8_t st, bool shadow)
{
    static const char *const cats[10] = {
        "Ship Type",
        "Front Weapon",
        "Rear Weapon",
        "Left Sidekick",
        "Right Sidekick",
        "Upgrade Front",
        "Upgrade Rear",
        "Shield",
        "Generator",
        "Done"
    };
    int16_t y = (int16_t)(34 + i * 15);
    tyr_draw_text(166, y, TYR_FONT_TINY, st, shadow, cats[i]);

    const tyr_player_t *p = &g_player[0];
    if (i == 5u || i == 6u)
    {
        uint8_t port = (i == 5u) ? p->front_port  : p->rear_port;
        uint8_t pwr  = (i == 5u) ? p->front_power : (port ? p->rear_power : 0u);
        tyr_draw_text(244, y, TYR_FONT_TINY, st, shadow, "L");
        tyr_draw_u32(250, y, TYR_FONT_TINY, st, pwr);
        if (port > 0u)
        {
            if (pwr < 11u)
                tyr_draw_u32(274, y, TYR_FONT_TINY, st, wpn_upgrade_cost(port, pwr));
            else
                tyr_draw_text(274, y, TYR_FONT_TINY, st, shadow, "MAX");
        }
    }
}

SEC_OVL_SHOP static void run_upgrade_menu(void)
{
    uint8_t sel = 0u;
    uint8_t prev_sel = 0u;
    bool full_draw = true;

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();
            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "Upgrade Ship");

            for (uint8_t i = 0; i < 10u; ++i)
                draw_upgrade_row(i, (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER, true);
            tyr_draw_text(164, 186, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: SELECT   STOP: BACK");
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            blit_begin_frame();
            draw_upgrade_row(prev_sel, TYR_STYLE_SILVER, false);
            draw_upgrade_row(sel,      TYR_STYLE_GOLD,   false);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? 9u : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % 10u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); break; }
        else if (nav & UI_OK)
        {
            tyr_player_t *p = &g_player[0];
            if (sel <= 2u)      { sid_play_sfx(SFX_CLICK); run_upgrade_category(sel); full_draw = true; }
            else if (sel == 3u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(5u);  full_draw = true; }
            else if (sel == 4u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(6u);  full_draw = true; }
            else if (sel == 5u)
            {
                uint32_t pcost = wpn_upgrade_cost(p->front_port, p->front_power);
                if (p->front_port > 0u && p->front_power < 11u && p->cash >= pcost)
                {
                    p->cash -= pcost;
                    p->front_power++;
                    sid_play_sfx(SFX_POWERUP);
                    full_draw = true;
                }
                else sid_play_sfx(SFX_CLINK);
            }
            else if (sel == 6u)
            {
                uint32_t pcost = wpn_upgrade_cost(p->rear_port, p->rear_power);
                if (p->rear_port > 0u && p->rear_power < 11u && p->cash >= pcost)
                {
                    p->cash -= pcost;
                    p->rear_power++;
                    sid_play_sfx(SFX_POWERUP);
                    full_draw = true;
                }
                else sid_play_sfx(SFX_CLINK);
            }
            else if (sel == 7u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(3u); full_draw = true; }
            else if (sel == 8u) { sid_play_sfx(SFX_CLICK); run_upgrade_category(4u); full_draw = true; }
            else { sid_play_sfx(SFX_CLICK); break; }
        }
    }
}

/* Authentic OpenTyrian "Play Next Level" Planet Navigation Map (game_menu.c:1980-2185) */
static const uint16_t nav_px[21] = {
    200, 150, 240, 300, 270, 280, 320, 260, 220, 150, 160,
    210,  80, 240, 220, 180, 310, 330, 150, 240, 200
};
static const uint8_t nav_py[21] = {
     40,  90,  90,  80, 170,  30,  50, 130, 120, 150, 220,
    200,  80,  50, 160,  10,  55,  55,  90,  90,  40
};
static const uint8_t nav_pgr[21] = {
      4,   1,   2,   3,  20,  36,  52,  68,  84, 100, 116,
    132, 151, 151, 151, 151,  52,  52,   1,   2,   4
};
static const uint8_t nav_pani[21] = {
    1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1
};
static const uint8_t nav_hw[21] = {
    14, 26, 18, 45,  6, 24,  3, 11, 14, 18, 25,
     9, 18, 18, 18, 18,  3,  3, 26, 18, 14
};
static const uint8_t nav_hh[21] = {
    11,  8,  5, 15,  5, 20,  3, 10, 11, 16, 22,
     8, 16, 16, 16, 16,  3,  3,  8,  5, 11
};
static const char *const nav_pname[21] = {
    "Tyrian", "Asteroid 1", "Asteroid 2", "Asteroid 3", "Soh Jin",
    "Camanis", "Gryphon", "Savara", "Gyges", "Deliani", "Ixmucane",
    "Torm", "Unknown", "Unknown", "Bonus", "Fleet", "Botany A",
    "Botany B", "AstCity", "Gauntlet", "Skip It"
};

SEC_OVL_SHOP static void nav_draw_planet(uint8_t p_idx, int16_t nav_x, int16_t nav_y, uint8_t ani)
{
    int16_t tx = (int16_t)((int16_t)nav_px[p_idx] + 66 - nav_x - (int16_t)nav_hw[p_idx]);
    int16_t ty = (int16_t)((int16_t)nav_py[p_idx] + 85 - nav_y - (int16_t)nav_hh[p_idx]);
    if (tx > -7 && (tx + (int16_t)(nav_hw[p_idx] << 1)) < 170 && ty > 0 && ty < 160)
    {
        uint8_t spr = (uint8_t)(nav_pgr[p_idx] - 1u + (nav_pani[p_idx] ? ani : 0u));
        blit_spr1(tx, ty, TYR_SPR1_PLANETS, spr);
    }
}

SEC_OVL_SHOP static bool run_play_next_level(void)
{
    tyr_mission_t alt_m;
    bool has_branch = false;
    if (cur_mission.alt_idx != 0xFFu)
    {
        tyr_get_mission(g_state.episode, cur_mission.alt_idx, &alt_m);
        has_branch = (alt_m.valid != 0u);
    }

    uint8_t org = (cur_mission.origin_planet >= 1u && cur_mission.origin_planet <= 21u)
                ? (uint8_t)(cur_mission.origin_planet - 1u) : 0u;
    uint8_t dest[2];
    dest[0] = (cur_mission.dest_planet >= 1u && cur_mission.dest_planet <= 21u)
            ? (uint8_t)(cur_mission.dest_planet - 1u) : org;
    dest[1] = (cur_mission.alt_planet >= 1u && cur_mission.alt_planet <= 21u)
            ? (uint8_t)(cur_mission.alt_planet - 1u) : dest[0];

    uint8_t dest_cnt = has_branch ? 2u : 1u;
    uint8_t rows     = (uint8_t)(dest_cnt + 1u); /* destinations + "Done" */
    uint8_t sel      = 0u;

    int16_t nav_x = (int16_t)nav_px[org];
    int16_t nav_y = (int16_t)nav_py[org];
    uint8_t p_ani = 0u, p_wait = 0u;
    uint8_t cur_dot = 0u, dot_wait = 0u;

    /* True menu double-buffer ($00000 <-> $10000) so the animated radar map,
     * rotating planets, and bezel never flicker or tear on the live front buffer. */
    vicx_menu_double_buf(true);
    bool pal_loaded = false;

    bool launch = false;
    for (;;)
    {
        uint8_t active_d = (sel < dest_cnt) ? dest[sel] : dest[0];
        int16_t target_x = (int16_t)((int16_t)nav_px[org] - (int16_t)nav_hw[org]
                                   + (int16_t)nav_px[active_d] - (int16_t)nav_hw[active_d]) >> 1;
        int16_t target_y = (int16_t)((int16_t)nav_py[org] - (int16_t)nav_hh[org]
                                   + (int16_t)nav_py[active_d] - (int16_t)nav_hh[active_d]) >> 1;
        int16_t dx_nav = (int16_t)(target_x - nav_x);
        int16_t dy_nav = (int16_t)(target_y - nav_y);
        nav_x += (dx_nav > 1 || dx_nav < -1) ? (dx_nav >> 1) : dx_nav;
        nav_y += (dy_nav > 1 || dy_nav < -1) ? (dy_nav >> 1) : dy_nav;

        /* Draw entire frame onto the OFF-SCREEN VRAM buffer, then flip atomically at VBlank */
        vicx_menu_load_pic(1u, vicx_cur_back_buf() != 0u, false);
        blit_begin_frame();

        /* Radar viewport background (19..135, 16..169) */
        blit_fill_clip(19, 16, 117u, 154u, 2u);

        /* Parallax green radar grid lines & bright intersections (game_menu.c:2103-2152) */
        int16_t gx0 = (int16_t)(nav_x >> 1);
        int16_t gy0 = (int16_t)(nav_y >> 1);
        for (int16_t gx = 15; gx <= 300; gx += 15)
        {
            int16_t sx = (int16_t)(gx - gx0);
            if (sx > 18 && sx < 135)
            {
                blit_fill_clip((int16_t)(sx + 1), 16, 1u, 154u, 1u);
                blit_fill_clip(sx, 16, 1u, 154u, 5u);
            }
        }
        for (int16_t gy = 15; gy <= 300; gy += 15)
        {
            int16_t sy = (int16_t)(gy - gy0);
            if (sy > 15 && sy < 169)
            {
                blit_fill_clip(19, (int16_t)(sy + 1), 117u, 1u, 1u);
                blit_fill_clip(19, sy, 117u, 1u, 5u);
                for (int16_t gx = 15; gx <= 300; gx += 15)
                {
                    int16_t sx = (int16_t)(gx - gx0);
                    if (sx > 18 && sx < 135)
                        blit_fill_clip(sx, sy, 1u, 1u, 7u);
                }
            }
        }

        /* Dotted flight path(s) from origin to destination(s) (8 evenly-spaced nav dots) */
        for (uint8_t d = 0; d < dest_cnt; ++d)
        {
            uint8_t dp = dest[d];
            if (dp == org)
                continue;
            int16_t ox = (int16_t)nav_px[org];
            int16_t oy = (int16_t)nav_py[org];
            int16_t ddx = (int16_t)nav_px[dp] - ox;
            int16_t ddy = (int16_t)nav_py[dp] - oy;
            for (uint8_t k = 1u; k < 8u; ++k)
            {
                int16_t px = (int16_t)(ox + ((ddx * (int16_t)k) >> 3) - nav_x + 64);
                int16_t py = (int16_t)(oy + ((ddy * (int16_t)k) >> 3) - nav_y + 83);
                if (px > 18 && px < 134 && py > 16 && py < 166)
                {
                    uint8_t spr = (d == sel && k <= cur_dot) ? 30u : 29u;
                    blit_spr1(px, py, TYR_SPR1_OPTIONS, spr);
                }
            }
        }

        /* Base planets 0..10 plus origin/destinations if > 10 */
        for (uint8_t p = 0; p < 11u; ++p)
            nav_draw_planet(p, nav_x, nav_y, p_ani);
        for (uint8_t d = 0; d < dest_cnt; ++d)
            if (dest[d] >= 11u) nav_draw_planet(dest[d], nav_x, nav_y, p_ani);
        if (org >= 11u)
            nav_draw_planet(org, nav_x, nav_y, p_ani);

        /* Authentic navigation bezel overlay (OPTION_SHAPES[28], 191x201) */
        blit_spr1(0, 0, TYR_SPR1_OPTIONS, 28u);

        /* Right-side destination menu (clear of OPTION_SHAPES[28] curved bezel) */
        tyr_draw_text(174, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "Next Level");
        for (uint8_t r = 0; r < rows; ++r)
        {
            uint8_t st = (r == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
            const char *lbl = (r < dest_cnt) ? nav_pname[dest[r]] : "Done";
            tyr_draw_text(174, (int16_t)(52 + r * 22), TYR_FONT_SMALL, st, true, lbl);
        }
        if (sel < dest_cnt)
        {
            const char *mname = (sel == 0u) ? cur_mission.name : alt_m.name;
            tyr_draw_text(174, 146, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "MISSION:");
            tyr_draw_text(174, 158, TYR_FONT_TINY, TYR_STYLE_GOLD, true, mname);
        }
        tyr_draw_text(174, 186, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "FIRE: GO   STOP: BACK");
        blit_end_frame_finish();
        sys_wait_frame();
        blit_flip_front();
        if (!pal_loaded)
        {
            /* Switch to authentic Palette 17 right at the first VBlank flip */
            pal_loaded = true;
            vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint16_t)17u << 10));
        }

        if (++p_wait >= 4u)
        {
            p_wait = 0u;
            if (++p_ani >= 15u) p_ani = 0u;
        }
        if (++dot_wait >= 5u)
        {
            dot_wait = 0u;
            if (cur_dot < 8u) cur_dot++;
            else              cur_dot = 0u;
        }

        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)
        {
            sel = (sel == 0u) ? (uint8_t)(rows - 1u) : (uint8_t)(sel - 1u);
            cur_dot = 0u;
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_DOWN)
        {
            sel = (uint8_t)((sel + 1u) % rows);
            cur_dot = 0u;
            sid_play_sfx(SFX_CURSOR);
        }
        else if (nav & UI_CANCEL)
        {
            sid_play_sfx(SFX_SPRING);
            break;
        }
        else if (nav & UI_OK)
        {
            if (sel >= dest_cnt)
            {
                sid_play_sfx(SFX_SPRING);
                break;
            }
            sid_play_sfx(SFX_CLICK);
            if (has_branch && sel == 1u)
            {
                g_state.mission_idx = cur_mission.alt_idx;
                cur_mission = alt_m;
            }
            launch = true;
            break;
        }
    }

    if (!launch)
    {
        /* Restore clean shop Pic #1 into both VRAM buffers, Layer 0 -> $00000, and Palette 0 */
        bool back_is_1 = (vicx_cur_back_buf() != 0u);
        vicx_menu_load_pic(1u, back_is_1, false);
        sys_wait_frame();
        vicx_set_layer0_bitmap8(back_is_1 ? VRAM_MENU_BACKDROP : VRAM_MENU_SCREEN, 320u);
        vicx_load_palette_xram(TYR_PAL_BASE_XRAM);
        vicx_menu_load_pic(1u, !back_is_1, false);
        if (back_is_1)
        {
            sys_wait_frame();
            vicx_set_layer0_bitmap8(VRAM_MENU_SCREEN, 320u);
        }
    }
    vicx_menu_double_buf(false);
    return launch;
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

    /* If we just cleared a level, show Mission Debrief (+ branch picker) first */
    if (g_state.just_cleared)
    {
        g_state.just_cleared = 0u;
        run_mission_debrief();
        if (g_state.game_mode != GMODE_STORY)
            return APP_PLAY;
    }

    sid_play_song(SONG_BUY_SELL);
    vicx_menu_load_pic(1u, true, true); /* pic #1: Ship Upgrade Shop frame + pal 0 */

    static const char *const shop_items[5] = {
        "Play Next Level",
        "Upgrade Ship",
        "Data Cubes",
        "Save Game",
        "Main Menu"
    };

    uint8_t sel = 0u;
    uint8_t prev_sel = 0u;
    bool full_draw = true;

    for (;;)
    {
        if (full_draw)
        {
            full_draw = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            draw_shop_left_panel();

            tyr_draw_text(168, 12, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "Tyrian Command");

            for (uint8_t c = 0; c < cur_mission.cube_count; ++c)
                blit_spr1((int16_t)(190 + c * 18), 34, TYR_SPR1_OPTIONS, 34u);

            for (uint8_t i = 0; i < 5u; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                tyr_draw_text(168, (int16_t)(60 + i * 22), TYR_FONT_SMALL, st, true, shop_items[i]);
            }
            blit_end_frame_flip();
            prev_sel = sel;
        }
        else if (prev_sel != sel)
        {
            blit_begin_frame();
            tyr_draw_text(168, (int16_t)(60 + prev_sel * 22), TYR_FONT_SMALL, TYR_STYLE_SILVER, false, shop_items[prev_sel]);
            tyr_draw_text(168, (int16_t)(60 + sel * 22),      TYR_FONT_SMALL, TYR_STYLE_GOLD,   false, shop_items[sel]);
            blit_end_frame_flip();
            prev_sel = sel;
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)        { sel = (sel == 0u) ? 4u : (uint8_t)(sel - 1u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_DOWN) { sel = (uint8_t)((sel + 1u) % 5u); sid_play_sfx(SFX_CURSOR); }
        else if (nav & UI_CANCEL) { sid_play_sfx(SFX_SPRING); return APP_MENU; }
        else if (nav & UI_OK)
        {
            sid_play_sfx(SFX_CLICK);
            if (sel == 0u)      { if (run_play_next_level()) return APP_PLAY; full_draw = true; }
            else if (sel == 1u) { run_upgrade_menu(); full_draw = true; }
            else if (sel == 2u) { run_datacubes();    full_draw = true; }
            else if (sel == 3u) { run_save_slots();   full_draw = true; }
            else if (sel == 4u) return APP_MENU;
        }
    }
}
