/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_PLAY ($034000 -> runtime $4000): Core OpenTyrian gameplay engine.
 * Runs authentic Tyrian level events, 3-layer parallax scrolling, enemies,
 * turrets, player weapons, collisions, explosions, pickups, and live HUD.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <stdlib.h>
#include <string.h>

/* Cached map strip row bases + bitmask flags (bit 0 = has tiles, bit 1 = has opaque) */
static uint16_t map_cached_row[3];
static uint8_t  strip_flags[3];

/* Cached HUD last-drawn values so Layer 1 tiles only update on change */
static struct {
    uint8_t  shield;
    uint8_t  armor;
    uint8_t  power;
    uint8_t  boss;
    uint8_t  fpwr;
    uint8_t  rpwr;
    uint8_t  rmode;
    uint8_t  lives;
    uint32_t score;
} hud_st;
static uint8_t  sk_angle;
static uint8_t  prev_f1;
static uint8_t  end_song_played;

/* Starfield (up to 32 stars in space levels) */
#define STAR_COUNT 32u
static uint8_t star_x[STAR_COUNT];
static uint8_t star_y[STAR_COUNT];
static uint8_t star_col[STAR_COUNT];

/* Per-layer horizontal parallax offsets (matching OpenTyrian mapXOfs / mapX2Ofs / mapX3Ofs) */
static int16_t map_x1_ofs;
static int16_t map_x2_ofs;
static int16_t map_x3_ofs;
static uint8_t top_enemy_over;
static uint8_t sky_enemy_over_all;

/* Repeating chain explosions for large enemies & bosses */
#define MAX_REP_EXPLOSIONS 8u
typedef struct {
    int16_t x, y;
    uint8_t ttl;
    uint8_t delay;
    uint8_t big;
} rep_explosion_t;
static rep_explosion_t rep_explosions[MAX_REP_EXPLOSIONS];

/* Static scratch structs (avoids soft-stack frame copies & indirect ptr loads on 6502) */
static union {
    tyr_enemy_def_t   edef;
    tyr_weapon_port_t port;
} tmp_u;
static tyr_weapon_t tmp_wpn;
static tyr_event_t  cur_ev;
static tyr_enemy_t  tmp_e;

/* --- Map Strip Streaming --- */

__attribute__((noinline))
SEC_OVL_PLAY static void fetch_strip(uint8_t layer)
{
    uint8_t *dst;
    uint32_t base_xram;
    uint16_t map_y, max_rows;
    uint8_t  row_bytes;
    if (layer == 0u)
    {
        dst = &g_map1_strip[0][0]; base_xram = g_state.lvl.map1_xram;
        map_y = g_state.map_y; max_rows = 300u; row_bytes = 14u;
    }
    else if (layer == 1u)
    {
        dst = &g_map2_strip[0][0]; base_xram = g_state.lvl.map2_xram;
        map_y = g_state.map_y2; max_rows = 600u; row_bytes = 14u;
    }
    else
    {
        dst = &g_map3_strip[0][0]; base_xram = g_state.lvl.map3_xram;
        map_y = g_state.map_y3; max_rows = 600u; row_bytes = 15u;
    }

    uint16_t r0 = (map_y > 0u) ? (uint16_t)(map_y - 1u) : (uint16_t)(max_rows - 1u);
    if (r0 == map_cached_row[layer])
        return;
    map_cached_row[layer] = r0;
    uint8_t *p = dst;
    uint16_t ofs = (uint16_t)(r0 * row_bytes);
    uint16_t wrap = (uint16_t)(max_rows * row_bytes);
    for (uint8_t r = 0; r < 9u; ++r)
    {
        reu_read(p, base_xram + ofs, row_bytes);
        p += row_bytes;
        ofs += row_bytes;
        if (ofs >= wrap) ofs -= wrap;
    }

    if (layer == 0u)
    {
        strip_flags[0] = 1u;
        return;
    }

    uint8_t mask = 0u;
    const uint8_t *fl = (layer == 1u) ? g_bg2_opaque : g_bg3_opaque;
    uint8_t total = (layer == 2u) ? 120u : 112u;
    for (uint8_t i = 0; i < total; ++i)
    {
        uint8_t s = dst[i];
        if (s < 72u)
            mask |= fl[s];
    }
    strip_flags[layer] = mask;
}

SEC_OVL_PLAY static void fetch_map_strips(void)
{
    for (uint8_t l = 0; l < 3u; ++l)
        fetch_strip(l);
}

/* Precomputed per-frame BG2 (idx 0) & BG3 (idx 1) occlusion parameters (zero division!) */
static int8_t         occ_c_ofs[2];
static uint8_t        occ_need_c[2];
static int8_t         occ_dy[2];
static const uint8_t *occ_r0[2];
static const uint8_t *occ_r1[2];

__attribute__((noinline))
SEC_OVL_PLAY static void setup_occ(uint8_t u, int8_t dx, int8_t dy)
{
    occ_c_ofs[u]  = (dx < 0) ? -1 : ((dx == 24) ? 1 : 0);
    occ_need_c[u] = (dx != 0 && dx != -24 && dx != 24) ? 1u : 0u;
    occ_dy[u]     = dy;
}

/* Precompute upper-layer row pointers once per row r (avoids 14x redundant row multiplies) */
__attribute__((noinline))
SEC_OVL_PLAY static void setup_occ_row(uint8_t u, uint8_t r)
{
    int8_t dy = occ_dy[u];
    int8_t ra = (dy < 0) ? (int8_t)(r - 1) : (int8_t)r;
    int8_t rb = (dy != 0) ? (int8_t)(ra + 1) : ra;
    if (ra < 0 || rb >= 8)
    {
        occ_r0[u] = NULL;
        return;
    }
    uint8_t ucols = u ? 15u : 14u;
    const uint8_t *r0 = u ? g_map3_strip[(uint8_t)ra] : g_map2_strip[(uint8_t)ra];
    occ_r0[u] = r0;
    occ_r1[u] = (rb == ra) ? r0 : (r0 + ucols);
}

/* Check if lower tile at column c is 100% covered by opaque tiles of u (0=BG2, 1=BG3) */
__attribute__((noinline))
SEC_OVL_PLAY static bool tile_occluded_by(uint8_t u, uint8_t c)
{
    const uint8_t *r0 = occ_r0[u];
    if (!r0)
        return false;
    int8_t cu = (int8_t)(c + occ_c_ofs[u]);
    uint8_t nc = occ_need_c[u];
    uint8_t ucols = u ? 15u : 14u;
    if (cu < 0 || (uint8_t)(cu + nc) >= ucols)
        return false;
    const uint8_t *r1  = occ_r1[u];
    const uint8_t *opq = u ? g_bg3_opaque : g_bg2_opaque;
    for (uint8_t dc = 0; dc <= nc; ++dc)
    {
        uint8_t cc = (uint8_t)(cu + dc);
        uint8_t s0 = r0[cc];
        if (s0 >= 72u || (opq[s0] & 2u) == 0u)
            return false;
        uint8_t s1 = r1[cc];
        if (s1 >= 72u || (opq[s1] & 2u) == 0u)
            return false;
    }
    return true;
}

__attribute__((noinline))
SEC_OVL_PLAY static void draw_bg_layer(uint8_t layer)
{
    if ((strip_flags[layer] & 1u) == 0u)
        return;

    uint8_t cols = (layer == 2u) ? 15u : 14u;
    int16_t x_ofs, y_ofs;
    bool check2 = false, check3 = false;
    if (layer == 0u)
    {
        x_ofs = (int16_t)(map_x1_ofs - 72);
        y_ofs = (int16_t)g_state.back_pos;
        if (g_state.bg2_over <= 3u && (strip_flags[1] & 2u) != 0u)
        {
            check2 = true;
            setup_occ(0u, (int8_t)(map_x1_ofs - map_x2_ofs),
                      (int8_t)g_state.back_pos - (int8_t)g_state.back_pos2);
        }
        if (g_state.bg3_over <= 2u && (strip_flags[2] & 2u) != 0u)
        {
            check3 = true;
            setup_occ(1u, (int8_t)(map_x1_ofs - map_x3_ofs + 24),
                      (int8_t)g_state.back_pos - (int8_t)g_state.back_pos3);
        }
    }
    else if (layer == 1u)
    {
        x_ofs = (int16_t)(map_x2_ofs - 72);
        y_ofs = (int16_t)g_state.back_pos2;
        if (g_state.bg2_over != 2u && g_state.bg3_over <= 2u && (strip_flags[2] & 2u) != 0u)
        {
            check3 = true;
            setup_occ(1u, (int8_t)(map_x2_ofs - map_x3_ofs + 24),
                      (int8_t)g_state.back_pos2 - (int8_t)g_state.back_pos3);
        }
    }
    else
    {
        x_ofs = (int16_t)(map_x3_ofs - 96);
        y_ofs = (int16_t)g_state.back_pos3;
    }

    const uint32_t *tiles = g_bg_tiles[layer];
    const uint8_t *row_ptr = (layer == 0u) ? &g_map1_strip[0][0]
                           : ((layer == 1u) ? &g_map2_strip[0][0] : &g_map3_strip[0][0]);
    int16_t py = (int16_t)(y_ofs - 28);
    for (uint8_t r = 0; r < 8u; ++r, py += 28, row_ptr += cols)
    {
        if (py >= PLAY_H)
            break;
        if (py + 28 <= 0)
            continue;

        if (check2) setup_occ_row(0u, r);
        if (check3) setup_occ_row(1u, r);

        int16_t px = x_ofs;
        for (uint8_t c = 0; c < cols; ++c, px += 24)
        {
            if (px >= PLAY_W)
                break;
            if (px + 24 <= 0)
                continue;

            if (check2 && tile_occluded_by(0u, c))
                continue;
            if (check3 && tile_occluded_by(1u, c))
                continue;

            uint8_t slot = row_ptr[c];
            if (slot >= 72u)
                continue;

            uint32_t addr = tiles[slot];
            if (addr == 0)
                continue;

            if (layer == 0u)
                blit_tile24x28_opaque(px, py, addr);
            else
                blit_tile24x28_masked(px, py, addr);
        }
    }
}

/* --- Explosions (authentic OpenTyrian varz.c explosion_data & 2x2 quadrants) --- */

typedef struct {
    uint16_t sprite;
    uint8_t  ttl;
} explo_def_t;

static const explo_def_t explosion_defs[14] = {
    { 144u,  7u }, /* 0: small hit spark */
    { 120u, 12u }, /* 1: medium 1x1 explosion */
    { 190u, 12u }, /* 2: large ground TL */
    { 209u, 12u }, /* 3: large ground BL */
    { 152u, 12u }, /* 4: large ground TR */
    { 171u, 12u }, /* 5: large ground BR */
    { 133u,  7u }, /* 6: white smoke */
    {   1u, 12u }, /* 7: large sky TL */
    {  20u, 12u }, /* 8: large sky BL */
    {  39u, 12u }, /* 9: large sky TR */
    {  58u, 12u }, /* 10: large sky BR */
    { 110u,  3u }, /* 11 */
    {  76u,  7u }, /* 12 */
    {  91u,  3u }, /* 13 */
};

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_explosion(int16_t x, int16_t y, uint8_t type)
{
    if (y <= -16 || y >= 190)
        return;
    tyr_explosion_t *ex = g_explosions;
    for (uint8_t i = 0; i < TYR_MAX_EXPLOSIONS; ++i, ++ex)
    {
        if (ex->ttl == 0u)
        {
            ex->x = x;
            ex->y = y;
            if (type == 6u) { ex->y += 12; ex->x += 2; }
            else if (type == 98u) { type = 6u; }
            if (type >= 14u) type = 1u;
            ex->sprite  = explosion_defs[type].sprite;
            ex->ttl     = explosion_defs[type].ttl;
            ex->delta_y = 0;
            ex->flags   = 0u;
            return;
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_explosion_large(bool ground, uint8_t explo_num, int16_t x, int16_t y)
{
    if (y < -14)
        return;
    /* All 4 aligned 12x14 quadrants of a Tyrian 24x28 explosion! */
    uint8_t b = ground ? 2u : 7u;
    spawn_explosion((int16_t)(x - 6), (int16_t)(y - 14), b);
    spawn_explosion((int16_t)(x + 6), (int16_t)(y - 14), (uint8_t)(b + 2u));
    spawn_explosion((int16_t)(x - 6), y,                 (uint8_t)(b + 1u));
    spawn_explosion((int16_t)(x + 6), y,                 (uint8_t)(b + 3u));

    uint8_t big = 0u;
    if (explo_num > 10u)
    {
        explo_num = (uint8_t)(explo_num - 10u);
        big = 1u;
    }
    if (explo_num > 0u)
    {
        rep_explosion_t *re = rep_explosions;
        for (uint8_t i = 0; i < MAX_REP_EXPLOSIONS; ++i, ++re)
        {
            if (re->ttl == 0u)
            {
                re->ttl   = explo_num;
                re->delay = 2u;
                re->x     = x;
                re->y     = y;
                re->big   = big;
                break;
            }
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static uint8_t div20_u8(uint8_t v)
{
    uint8_t q = 0u;
    while (v >= 20u) { v -= 20u; q++; }
    return q;
}

__attribute__((noinline))
SEC_OVL_PLAY static bool link_group_match(uint8_t lj, uint8_t link_id)
{
    return lj > 40u && lj <= link_id && div20_u8(lj) == div20_u8(link_id);
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_explosions(void)
{
    /* Repeating chain explosions */
    rep_explosion_t *re = rep_explosions;
    for (uint8_t i = 0; i < MAX_REP_EXPLOSIONS; ++i, ++re)
    {
        if (re->ttl == 0u)
            continue;
        if (re->delay > 0u)
        {
            re->delay--;
            continue;
        }
        re->y += (int16_t)(g_state.back_move2 + 1u);
        int16_t rx = (int16_t)(re->x + (int16_t)((tyr_rand16() & 31u) - 16));
        int16_t ry = (int16_t)(re->y + (int16_t)((tyr_rand16() & 31u) - 24));
        if (re->big)
        {
            spawn_explosion_large(false, 0u, rx, ry);
            re->delay = (uint8_t)(4u + (tyr_rand16() & 3u));
            sid_play_sfx(SFX_EXPLOSION_9);
        }
        else
        {
            spawn_explosion(rx, ry, 1u);
            re->delay = 3u;
            sid_play_sfx(SFX_EXPLOSION_4);
        }
        re->ttl--;
    }

    tyr_explosion_t *ex = g_explosions;
    for (uint8_t i = 0; i < TYR_MAX_EXPLOSIONS; ++i, ++ex)
    {
        if (ex->ttl == 0u)
            continue;

        ex->sprite++;
        ex->y += (int16_t)(ex->delta_y + (int8_t)g_state.back_move);
        if (ex->y > PLAY_H + 8)
        {
            ex->ttl = 0u;
            continue;
        }

        uint32_t addr = asset_get_spr2_addr(&g_state.bank_explosions, (uint16_t)(ex->sprite + 1u));
        if (addr)
            blit_sprite2(ex->x, ex->y, addr);

        ex->ttl--;
    }
}

/* --- Enemy Creation & Event System --- */

SEC_OVL_PLAY static uint8_t resolve_enemy_bank_slot(uint8_t shape_table_id)
{
    if (shape_table_id == 21u)
        return 7u; /* bank_coins (spriteSheet11) */
    if (shape_table_id == 26u)
        return 6u; /* bank_powerups (spriteSheet10) */
    for (uint8_t i = 0; i < 4u; ++i)
    {
        if (g_state.enemy_bank_ids[i] == shape_table_id)
            return i;
    }
    return 0u;
}

__attribute__((noinline))
SEC_OVL_PLAY static void draw_shot_sprite(int16_t x, int16_t y, uint16_t gr)
{
    while (gr > 1000u) gr -= 1000u;
    uint32_t addr = (gr > 500u)
        ? asset_get_spr2_addr(&g_state.bank_shots2, (uint16_t)(gr - 500u))
        : asset_get_spr2_addr(&g_state.bank_shots1, gr);
    if (addr)
        blit_sprite2(x, y, addr);
}

__attribute__((noinline))
SEC_OVL_PLAY static int16_t jitter_start(int16_t base, int8_t spread)
{
    if (spread == 0)
        return (int16_t)(base + 1);
    uint8_t s = (uint8_t)((spread < 0) ? -spread : spread);
    uint8_t j = (uint8_t)(((uint16_t)(tyr_rand16() & 0xFFu) * (uint16_t)(s << 1)) >> 8);
    return (int16_t)(base + (int16_t)j - (int16_t)s + 1);
}

__attribute__((noinline))
SEC_OVL_PLAY static void set_enemy_accel(int8_t v, int8_t *ax)
{
    int8_t av = (int8_t)((v < 0) ? -v : v);
    ax[0] = v;
    ax[1] = av;
    ax[2] = av;
    ax[3] = (v > 0) ? 1 : -1;
}

SEC_OVL_PLAY static uint8_t make_enemy(uint8_t slot_idx, uint16_t edat_id)
{
    tyr_get_enemy_def(edat_id, &tmp_u.edef);

    memset(&tmp_e, 0, sizeof(tmp_e));

    tmp_e.enemytype    = edat_id;
    tmp_e.bank_slot    = resolve_enemy_bank_slot(tmp_u.edef.shapebank);
    tmp_e.cur_gr       = tmp_u.edef.egraphic[0];
    tmp_e.cached_cycle = 1u;
    tmp_e.ex           = jitter_start(tmp_u.edef.startx, tmp_u.edef.startxc);
    tmp_e.ey           = jitter_start(tmp_u.edef.starty, tmp_u.edef.startyc);
    tmp_e.exc          = tmp_u.edef.xmove;
    tmp_e.eyc          = tmp_u.edef.ymove;
    tmp_e.exca         = tmp_u.edef.xmove;
    tmp_e.eyca         = tmp_u.edef.ymove;
    set_enemy_accel(tmp_u.edef.xcaccel, &tmp_e.excc);
    set_enemy_accel(tmp_u.edef.ycaccel, &tmp_e.eycc);
    tmp_e.xaccel       = (uint8_t)tmp_u.edef.xaccel;
    tmp_e.yaccel       = (uint8_t)tmp_u.edef.yaccel;
    tmp_e.exrev        = (tmp_u.edef.xrev == 0) ? 100 : ((tmp_u.edef.xrev == -99) ? 0 : tmp_u.edef.xrev);
    tmp_e.eyrev        = (tmp_u.edef.yrev == 0) ? 100 : ((tmp_u.edef.yrev == -99) ? 0 : tmp_u.edef.yrev);
    tmp_e.armorleft    = tmp_u.edef.armor;
    tmp_e.size         = tmp_u.edef.esize;
    tmp_e.ani          = tmp_u.edef.ani;
    tmp_e.animin       = 1u;
    if (tmp_u.edef.animate == 1u)
    {
        tmp_e.enemycycle = 0u;
        tmp_e.aniactive  = 1u;
    }
    else if (tmp_u.edef.animate == 2u)
    {
        tmp_e.enemycycle  = 1u;
        tmp_e.aniactive   = 2u;
        tmp_e.animax      = tmp_u.edef.ani;
        tmp_e.aniwhenfire = 2u;
    }
    else
    {
        tmp_e.enemycycle = 1u;
    }
    tmp_e.edgr       = tmp_u.edef.dgr;
    tmp_e.edlevel    = tmp_u.edef.dlevel;
    tmp_e.edani      = tmp_u.edef.dani;
    tmp_e.evalue     = tmp_u.edef.value;
    tmp_e.enemydie   = tmp_u.edef.eenemydie;
    tmp_e.launchfreq = tmp_u.edef.elaunchfreq;
    tmp_e.launchwait = tmp_u.edef.elaunchfreq;
    {
        uint16_t lt = tmp_u.edef.elaunchtype;
        while (lt >= 1000u) lt -= 1000u;
        tmp_e.launchtype = lt;
    }
    tmp_e.explonum   = (uint8_t)(tmp_u.edef.explosiontype >> 1);
    tmp_e.flags      = ((tmp_u.edef.explosiontype & 1u) == 0u) ? ENF_GROUND : 0u;
    if (tmp_u.edef.dani < 0)
        tmp_e.flags |= ENF_EDAMAGED;

    for (uint8_t t = 0; t < 3u; ++t)
    {
        tmp_e.tur[t]  = tmp_u.edef.tur[t];
        tmp_e.freq[t] = tmp_u.edef.freq[t];
        tmp_e.eshotwait[t] = (uint8_t)(tmp_u.edef.freq[t] ? (1u + (tyr_rand16() & 15u)) : 0u);
    }

    uint8_t ret;
    if (tmp_u.edef.armor > 0u)
    {
        if (tmp_u.edef.armor != 255u)
            g_state.total_enemies++;
        ret = 0u;
    }
    else
    {
        tmp_e.armorleft = 255u;
        if (tmp_e.evalue != 0)
            tmp_e.flags |= ENF_SCOREITEM;
        ret = 2u;
    }
    g_enemies[slot_idx] = tmp_e;
    return ret;
}

SEC_OVL_PLAY static int8_t spawn_event_enemy_ofs(uint8_t type_ofs, uint8_t range_start)
{
    uint8_t end = (uint8_t)(range_start + 25u);
    if (end > TYR_MAX_ENEMIES)
        end = TYR_MAX_ENEMIES;

    for (uint8_t i = range_start; i < end; ++i)
    {
        if (g_enemy_avail[i] == 1u)
        {
            uint16_t etype = (uint16_t)(cur_ev.eventdat + type_ofs);
            g_enemy_avail[i] = make_enemy(i, etype);
            tyr_enemy_t *e = &g_enemies[i];

            if (cur_ev.eventdat2 != -99)
            {
                int16_t ox = (range_start == 50u)
                    ? (int16_t)((int16_t)g_state.lvl.map_x3 * 24 + 42)
                    : (int16_t)((int16_t)(g_state.lvl.map_x - 1u) * 24 + ((range_start != 0u) ? 12 : 0));
                e->ex = (int16_t)(cur_ev.eventdat2 - ox);
                e->ey = -28;
            }

            if (g_state.small_enemy_adjust && e->size == 0u)
            {
                e->ex -= 10;
                e->ey -= 7;
            }

            e->ey        += cur_ev.eventdat5;
            e->eyc       += cur_ev.eventdat3;
            e->linknum    = cur_ev.eventdat4;
            e->fixedmovey = cur_ev.eventdat6;
            return (int8_t)i;
        }
    }
    return -1;
}

SEC_OVL_PLAY static int8_t spawn_event_enemy(uint8_t range_start)
{
    return spawn_event_enemy_ofs(0u, range_start);
}

__attribute__((noinline))
SEC_OVL_PLAY static void apply_enemy_event(void)
{
    uint8_t et = cur_ev.eventtype;
    uint8_t i0 = 0u, i1 = TYR_MAX_ENEMIES;
    bool all = false;
    uint8_t match_link = cur_ev.eventdat4;

    if (et == 19u)
    {
        if (cur_ev.eventdat3 == 2)      { i0 = 0u;  i1 = 25u; all = true; }
        else if (cur_ev.eventdat3 == 1) { i0 = 25u; i1 = 50u; all = true; }
        else if (cur_ev.eventdat3 == 3) { i0 = 50u; i1 = 75u; all = true; }
        else if (cur_ev.eventdat3 == 99){ all = true; }
    }
    else if (et == 31u)
    {
        all = (match_link == 99u);
    }
    else if (et == 20u || et == 25u || et == 27u || et == 55u)
    {
        all = (match_link == 0u);
    }
    else if (et == 79u)
    {
        match_link = (uint8_t)cur_ev.eventdat;
        g_state.boss_link = match_link;
        g_state.boss_max_hp = 0u;
        sid_play_sfx(SFX_WARNING);
    }

    tyr_enemy_t *e = &g_enemies[i0];
    for (uint8_t i = i0; i < i1; ++i, ++e)
    {
        if (g_enemy_avail[i] == 1u)
            continue;
        if (!all && e->linknum != match_link)
            continue;

        switch (et)
        {
        case 19:
            if (cur_ev.eventdat  != -99) e->exc = (int8_t)cur_ev.eventdat;
            if (cur_ev.eventdat2 != -99) e->eyc = (int8_t)cur_ev.eventdat2;
            if (cur_ev.eventdat6 == -99) e->fixedmovey = 0;
            else if (cur_ev.eventdat6 != 0) e->fixedmovey = cur_ev.eventdat6;
            if (cur_ev.eventdat5 > 0) e->enemycycle = (uint8_t)cur_ev.eventdat5;
            break;
        case 20:
            if (cur_ev.eventdat != -99)
                set_enemy_accel((int8_t)cur_ev.eventdat, &e->excc);
            if (cur_ev.eventdat2 != -99)
                set_enemy_accel((int8_t)cur_ev.eventdat2, &e->eycc);
            if (cur_ev.eventdat5 > 0) e->enemycycle = (uint8_t)cur_ev.eventdat5;
            if (cur_ev.eventdat6 > 0)
            {
                e->ani       = (uint8_t)cur_ev.eventdat6;
                e->animin    = (uint8_t)cur_ev.eventdat5;
                e->animax    = 0u;
                e->aniactive = 1u;
            }
            break;
        case 24:
            e->aniactive = 1u;
            e->aniwhenfire = 0u;
            if (cur_ev.eventdat2 > 0)
            {
                e->enemycycle = (uint8_t)cur_ev.eventdat2;
                e->animin     = (uint8_t)cur_ev.eventdat2;
            }
            if (cur_ev.eventdat > 0) e->ani = (uint8_t)cur_ev.eventdat;
            break;
        case 25:
            e->armorleft = (uint8_t)cur_ev.eventdat;
            break;
        case 27:
            if (cur_ev.eventdat  != -99) e->exrev = (int8_t)cur_ev.eventdat;
            if (cur_ev.eventdat2 != -99) e->eyrev = (int8_t)cur_ev.eventdat2;
            break;
        case 31:
            e->freq[0] = (uint8_t)cur_ev.eventdat;
            e->freq[1] = (uint8_t)cur_ev.eventdat2;
            e->freq[2] = (uint8_t)cur_ev.eventdat3;
            e->eshotwait[0] = 1u;
            e->eshotwait[1] = 1u;
            e->eshotwait[2] = 1u;
            break;
        case 33:
        case 45:
            e->enemydie = (uint16_t)cur_ev.eventdat;
            break;
        case 55:
            if (cur_ev.eventdat  != -99) e->xaccel = (uint8_t)cur_ev.eventdat;
            if (cur_ev.eventdat2 != -99) e->yaccel = (uint8_t)cur_ev.eventdat2;
            break;
        case 60:
            e->flags  |= ENF_SPECIAL;
            e->flagnum = (uint8_t)cur_ev.eventdat;
            if (cur_ev.eventdat2 == 1) e->flags |= ENF_SETTO;
            else                       e->flags &= (uint8_t)(~ENF_SETTO);
            break;
        case 79:
            if (g_enemy_avail[i] == 0u && e->armorleft > g_state.boss_max_hp)
                g_state.boss_max_hp = e->armorleft;
            break;
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void process_events(void)
{
    while (g_state.event_loc < g_state.lvl.max_event)
    {
        const tyr_event_t *ev = tyr_get_event(g_state.event_loc);
        if (ev->eventtime > g_state.cur_loc)
            break;

        cur_ev = *ev;
        g_state.event_loc++;

        switch (cur_ev.eventtype)
        {
        case 1: /* Star speed */
            g_state.star_speed = (int8_t)cur_ev.eventdat;
            break;

        case 2: /* Background scroll speeds */
        case 30:
            g_state.map1_delay = g_state.map1_delay_max = 1u;
            g_state.map2_delay = g_state.map2_delay_max = 1u;
            g_state.back_move  = (uint8_t)cur_ev.eventdat;
            g_state.back_move2 = (uint8_t)cur_ev.eventdat2;
            g_state.back_move3 = (uint8_t)cur_ev.eventdat3;
            if (g_state.back_move > 0u)
                g_state.stop_bg_num = 0u;
            break;

        case 3: /* Slow scroll */
            g_state.back_move = 1u;  g_state.map1_delay = g_state.map1_delay_max = 3u;
            g_state.back_move2 = 1u; g_state.map2_delay = g_state.map2_delay_max = 2u;
            g_state.back_move3 = 1u;
            break;

        case 4: /* Stop background until enemies cleared */
            g_state.stop_bg = 1u;
            g_state.stop_bg_num = (cur_ev.eventdat <= 1) ? 1u : (uint8_t)cur_ev.eventdat;
            break;

        case 5: /* Load enemy sprite shape banks */
            tyr_set_enemy_bank(0u, (cur_ev.eventdat  > 0) ? (uint8_t)cur_ev.eventdat  : 0u);
            tyr_set_enemy_bank(1u, (cur_ev.eventdat2 > 0) ? (uint8_t)cur_ev.eventdat2 : 0u);
            tyr_set_enemy_bank(2u, (cur_ev.eventdat3 > 0) ? (uint8_t)cur_ev.eventdat3 : 0u);
            tyr_set_enemy_bank(3u, (cur_ev.eventdat4 > 0) ? (uint8_t)cur_ev.eventdat4 : 0u);
            break;

        case 6:  (void)spawn_event_enemy(25u); break; /* Ground Enemy */
        case 7:  (void)spawn_event_enemy(50u); break; /* Top Enemy */
        case 8:  g_state.star_active = 0u; break;
        case 9:  g_state.star_active = 1u; break;
        case 10: (void)spawn_event_enemy(75u); break; /* Ground Enemy 2 */

        case 11: /* End Level */
            g_state.end_level = 1u;
            if (cur_ev.eventdat == 1)
                g_state.really_end_level = 1u;
            break;

        case 12: /* Custom 4x4 Multi-Part Enemy */
        {
            static const int8_t dx4[4] = { 0, 24,   0,  24 };
            static const int8_t dy4[4] = { 0,  0, -28, -28 };
            uint8_t rng = 25u;
            if (cur_ev.eventdat6 == 2)      rng = 0u;
            else if (cur_ev.eventdat6 == 3) rng = 50u;
            else if (cur_ev.eventdat6 == 4) rng = 75u;
            cur_ev.eventdat6 = 0;
            for (uint8_t q = 0; q < 4u; ++q)
            {
                int8_t b = spawn_event_enemy_ofs(q, rng);
                if (b >= 0)
                {
                    g_enemies[b].ex += dx4[q];
                    g_enemies[b].ey += dy4[q];
                }
            }
            break;
        }

        case 13: g_state.enemies_active = 0u; break;
        case 14: g_state.enemies_active = 1u; break;
        case 15: (void)spawn_event_enemy(0u); break; /* Sky Enemy */

        case 17: /* Ground Enemy on Bottom */
        case 18: /* Sky Enemy on Bottom */
        case 23:
        case 32: /* Top Enemy on Bottom */
        case 56: /* Ground2 Enemy on Bottom */
        {
            uint8_t rng = (cur_ev.eventtype == 17u) ? 25u :
                          ((cur_ev.eventtype == 32u) ? 50u :
                          ((cur_ev.eventtype == 56u) ? 75u : 0u));
            int8_t idx = spawn_event_enemy(rng);
            if (idx >= 0)
                g_enemies[idx].ey = (cur_ev.eventtype == 32u || cur_ev.eventtype == 56u)
                    ? 190 : (int16_t)(180 + cur_ev.eventdat5);
            break;
        }

        case 19: case 20: case 24: case 25: case 27:
        case 31: case 33: case 45: case 55: case 60: case 79:
            apply_enemy_event();
            break;

        case 21: g_state.bg3_over = 1u; break;
        case 22: g_state.bg3_over = 0u; break;
        case 26: g_state.small_enemy_adjust = (uint8_t)cur_ev.eventdat; break;
        case 28: top_enemy_over = 0u; break;
        case 29: top_enemy_over = 1u; break;

        case 35: /* Play new song (boss theme, etc.) */
            if (cur_ev.eventdat > 0)
                sid_play_song((uint8_t)(cur_ev.eventdat - 1));
            break;

        case 38: /* Jump to curLoc */
        case 54:
            g_state.cur_loc = (uint16_t)cur_ev.eventdat;
            g_state.event_loc = 0u;
            while (g_state.event_loc < g_state.lvl.max_event &&
                   tyr_get_event(g_state.event_loc)->eventtime < g_state.cur_loc)
                g_state.event_loc++;
            break;

        case 41: /* Clear enemies */
            memset(g_enemy_avail, 1, (cur_ev.eventdat == 0) ? sizeof(g_enemy_avail) : 25u);
            break;

        case 42: g_state.bg3_over = 2u; break;
        case 43: g_state.bg2_over = (uint8_t)cur_ev.eventdat; break;
        case 53: g_state.force_events = (cur_ev.eventdat != 99) ? 1u : 0u; break;

        case 61: /* Conditional Flag Event Skip */
            if (cur_ev.eventdat >= 1 && cur_ev.eventdat <= 10 &&
                g_state.global_flags[cur_ev.eventdat - 1] == (uint8_t)cur_ev.eventdat2)
                g_state.event_loc = (uint16_t)(g_state.event_loc + cur_ev.eventdat3);
            break;

        case 62: /* Play sound effect */
            if (cur_ev.eventdat > 0 && cur_ev.eventdat <= 29)
                sid_play_sfx((uint8_t)cur_ev.eventdat);
            break;

        case 63: /* Skip events if not 2P/Arcade */
            if (!g_state.two_player && g_state.game_mode == GMODE_STORY)
                g_state.event_loc = (uint16_t)(g_state.event_loc + cur_ev.eventdat);
            break;

        case 66: /* Skip events if difficulty <= eventdat */
            if (g_state.difficulty <= (uint8_t)cur_ev.eventdat)
                g_state.event_loc = (uint16_t)(g_state.event_loc + cur_ev.eventdat2);
            break;

        case 69: /* Grant invulnerability ticks */
            g_player[0].invuln = (uint8_t)cur_ev.eventdat;
            g_player[1].invuln = (uint8_t)cur_ev.eventdat;
            break;

        case 73: sky_enemy_over_all = (cur_ev.eventdat == 1) ? 1u : 0u; break;

        default:
            break;
        }
    }
}

/* --- Enemy Shots --- */

__attribute__((noinline))
SEC_OVL_PLAY static uint8_t find_zero_slot(const uint8_t *arr, uint8_t n)
{
    for (uint8_t i = 0; i < n; ++i)
    {
        if (arr[i] == 0u)
            return i;
    }
    return n;
}

SEC_OVL_PLAY static void spawn_enemy_shot(int16_t x, int16_t y, uint8_t weapon_id)
{
    if (weapon_id == 0u)
        return;

    tyr_get_weapon(weapon_id, &tmp_wpn);

    uint8_t count = tmp_wpn.max;
    if (count == 0u) count = 1u;
    if (count > 4u)  count = 4u; /* cap burst per turret tick */

    for (uint8_t k = 0; k < count; ++k)
    {
        uint8_t s = find_zero_slot(g_eshot_avail, TYR_MAX_ESHOTS);
        if (s >= TYR_MAX_ESHOTS)
            break;
        tyr_eshot_t *es = &g_eshots[s];
        g_eshot_avail[s] = 1u;
        es->sx = (int16_t)(x + tmp_wpn.bx[k]);
        es->sy = (int16_t)(y + tmp_wpn.by[k]);
        es->sxm = tmp_wpn.sx[k];
        es->sym = tmp_wpn.sy[k];
        es->sxc = tmp_wpn.accelerationx;
        es->syc = tmp_wpn.acceleration;

        /* Aimed enemy shot (tmp_wpn.aim > 0): halve until within speed (zero mul/div!) */
        if (tmp_wpn.aim > 0u && g_player[0].is_alive)
        {
            int16_t dx = g_player[0].x - es->sx;
            int16_t dy = g_player[0].y - es->sy;
            int16_t lim = (tmp_wpn.aim > 5u) ? 5 : (int16_t)tmp_wpn.aim;
            while (dx > lim || dx < -lim || dy > lim || dy < -lim)
            {
                dx >>= 1;
                dy >>= 1;
            }
            es->sxm = (int8_t)dx;
            es->sym = (int8_t)dy;
            if (es->sxm == 0 && es->sym == 0)
                es->sym = 3;
        }

        es->sgr = tmp_wpn.sg[k];
        es->sdmg = (tmp_wpn.attack[k] > 0u) ? tmp_wpn.attack[k] : 1u;
        es->duration = (tmp_wpn.del[k] > 0u) ? tmp_wpn.del[k] : 120u;
        es->animate = 0u;
        es->animax = (uint8_t)(tmp_wpn.weapani > 0u ? tmp_wpn.weapani : 1u);
    }
}

SEC_OVL_PLAY static void damage_player(tyr_player_t *p, uint8_t dmg)
{
    if (!p->is_alive || p->invuln > 0u)
        return;

    p->invuln = 12u;
    if (p->shield >= dmg)
    {
        p->shield = (uint8_t)(p->shield - dmg);
        sid_play_sfx(SFX_SHIELD_HIT);
    }
    else
    {
        uint8_t rem = (uint8_t)(dmg - p->shield);
        p->shield = 0u;
        if (p->armor > rem)
        {
            p->armor = (uint8_t)(p->armor - rem);
            sid_play_sfx(SFX_HULL_HIT);
        }
        else if (g_state.demo_mode)
        {
            p->armor = 1u; /* Keep attract demo running smoothly */
            sid_play_sfx(SFX_HULL_HIT);
        }
        else
        {
            p->armor           = 0u;
            p->is_alive        = 0u;
            p->exploding_ticks = 60u;
            spawn_explosion_large(false, 4u, p->x, p->y);
            sid_play_sfx(SFX_EXPLOSION_22);
            return;
        }
    }
    spawn_explosion(p->x + 6, p->y + 6, 0u);
}

__attribute__((noinline))
SEC_OVL_PLAY static uint8_t find_hit_player(int16_t cx, int16_t cy, int16_t hr, bool need_vuln)
{
    uint8_t pcount = g_state.two_player ? 2u : 1u;
    for (uint8_t pi = 0; pi < pcount; ++pi)
    {
        const tyr_player_t *pl = &g_player[pi];
        if (!pl->is_alive || (need_vuln && pl->invuln != 0u))
            continue;
        int16_t dx = cx - (pl->x + 12);
        int16_t dy = cy - (pl->y + 14);
        if (dx > -hr && dx < hr && dy > -hr && dy < hr)
            return pi;
    }
    return 0xFFu;
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_eshots(void)
{
    tyr_eshot_t *es = g_eshots;
    for (uint8_t s = 0; s < TYR_MAX_ESHOTS; ++s, ++es)
    {
        if (g_eshot_avail[s] == 0u)
            continue;
        es->sxm += es->sxc;
        es->sym += es->syc;
        es->sx  += es->sxm;
        es->sy  += es->sym;

        if ((uint16_t)(es->sx + 16) > (uint16_t)(PLAY_W + 32) ||
            (uint16_t)(es->sy + 16) > (uint16_t)(PLAY_H + 32) ||
            --es->duration == 0u)
        {
            g_eshot_avail[s] = 0u;
            continue;
        }

        /* Draw enemy shot from spriteSheet8 (<=500) or spriteSheet12 (>500) */
        uint16_t gr = (uint16_t)(es->sgr + es->animate);
        if (++es->animate >= es->animax)
            es->animate = 0u;
        draw_shot_sprite(es->sx, es->sy, gr);

        /* Player hitbox check (P1 + optional P2) */
        uint8_t hit = find_hit_player((int16_t)(es->sx + 6), (int16_t)(es->sy + 7), 10, true);
        if (hit != 0xFFu)
        {
            damage_player(&g_player[hit], es->sdmg);
            g_eshot_avail[s] = 0u;
        }
    }
}

/* --- Player Weapons & Shots --- */

static int16_t fire_sx, fire_sy;

__attribute__((noinline))
SEC_OVL_PLAY static void fire_weapon_id(tyr_player_t *p, uint16_t wpn_id,
                                        uint8_t *repeat_ctr, uint8_t *multi_pos)
{
    if (wpn_id == 0u || *repeat_ctr > 0u)
        return;

    tyr_get_weapon(wpn_id, &tmp_wpn);

    if (p != NULL)
    {
        uint8_t drain = (uint8_t)((tmp_wpn.drain > 20u) ? 20u : tmp_wpn.drain);
        if (p->power_level < drain)
            return;
        p->power_level = (uint8_t)(p->power_level - drain);
    }
    *repeat_ctr = tmp_wpn.shotrepeat;
    sid_play_sfx((tmp_wpn.sound > 0u && tmp_wpn.sound <= 29u) ? tmp_wpn.sound : SFX_WEAPON_1);

    uint8_t wmax = tmp_wpn.max;
    if (wmax == 0u) wmax = 1u;
    if (wmax > 8u)  wmax = 8u;
    uint8_t multi = (tmp_wpn.multi > 0u) ? tmp_wpn.multi : 1u;
    if (multi > 8u) multi = 8u;

    for (uint8_t mi = 0; mi < multi; ++mi)
    {
        uint8_t s = find_zero_slot(g_pshot_avail, TYR_MAX_PSHOTS);
        if (s >= TYR_MAX_PSHOTS)
            break;

        if (*multi_pos >= wmax)
            *multi_pos = 0u;
        uint8_t k = *multi_pos;
        (*multi_pos)++;

        if (tmp_wpn.sg[k] == 0u)
            continue;

        tyr_pshot_t *sh = &g_pshots[s];
        uint8_t del = tmp_wpn.del[k];
        if (del == 121u) del = 255u;
        g_pshot_avail[s] = (del > 0u) ? del : 40u;
        sh->x  = (int16_t)(fire_sx + tmp_wpn.bx[k]);
        sh->y  = (int16_t)(fire_sy + tmp_wpn.by[k]);
        sh->xm = tmp_wpn.sx[k];
        sh->ym = (tmp_wpn.sy[k] > 100) ? tmp_wpn.sy[k] : (int8_t)(-tmp_wpn.sy[k]);
        sh->xc = tmp_wpn.accelerationx;
        sh->yc = (int8_t)(-tmp_wpn.acceleration);
        sh->complicated = (tmp_wpn.circlesize != 0u) ? 1u : 0u;
        sh->cirx = tmp_wpn.circlesize;
        sh->ciry = tmp_wpn.circlesize;
        sh->devx = 0; sh->dirx = 1;
        sh->devy = 0; sh->diry = -1;
        sh->gr   = tmp_wpn.sg[k];
        sh->ani  = 0u;
        sh->animax = (uint8_t)(tmp_wpn.weapani + 1u);
        sh->dmg  = (tmp_wpn.attack[k] > 0u) ? tmp_wpn.attack[k] : 1u;
        sh->trail = tmp_wpn.trail;
        sh->player_num = 1u;
        sh->aim_enemy = 0u;
    }
}

SEC_OVL_PLAY static void fire_weapon_port(tyr_player_t *p, uint8_t port_id,
                                          uint8_t power_lvl, uint8_t mode,
                                          uint8_t *repeat_ctr, uint8_t *multi_pos)
{
    if (port_id == 0u || *repeat_ctr > 0u)
        return;

    tyr_get_weapon_port(port_id, &tmp_u.port);
    uint8_t lvl_idx = (power_lvl >= 1u && power_lvl <= 11u) ? (uint8_t)(power_lvl - 1u) : 0u;
    fire_sx = (int16_t)(p->x + 6);
    fire_sy = (int16_t)(p->y - 12);
    fire_weapon_id(p, tmp_u.port.op[mode & 1u][lvl_idx], repeat_ctr, multi_pos);
}

__attribute__((noinline))
SEC_OVL_PLAY static void handle_enemy_hit(uint8_t i, tyr_enemy_t *e,
                                          uint8_t dmg, int16_t hx, int16_t hy)
{
    uint8_t link_id = e->linknum;
    uint8_t prev_armor = e->armorleft;
    e->flags |= ENF_DAMAGED;

    if (prev_armor > dmg)
    {
        e->armorleft = (uint8_t)(prev_armor - dmg);
        spawn_explosion(hx, hy, 0u);
        sid_play_sfx(SFX_ENEMY_HIT);

        /* Check damage-stage threshold (edlevel -> switch to damaged edgr/edani!) */
        if ((int16_t)e->armorleft <= (int16_t)e->edlevel &&
            (((e->flags & ENF_EDAMAGED) == 0u) ^ (e->edani < 0)))
        {
            tyr_enemy_t *ej = g_enemies;
            for (uint8_t j = 0; j < TYR_MAX_ENEMIES; ++j, ++ej)
            {
                if (g_enemy_avail[j] == 1u)
                    continue;
                uint8_t lj = ej->linknum;
                bool match = (j == i) ||
                    (link_id != 255u && link_id != 0u &&
                     ((ej->edlevel > 0 && lj == link_id) ||
                      link_group_match(lj, link_id)));
                if (!match)
                    continue;

                ej->flags ^= ENF_EDAMAGED;
                if (ej->edani != 0)
                {
                    ej->ani        = (uint8_t)((ej->edani < 0) ? -ej->edani : ej->edani);
                    ej->aniactive  = 1u;
                    ej->animax     = 0u;
                    ej->animin     = (uint8_t)ej->edgr;
                    ej->enemycycle = (ej->animin > 0u) ? (uint8_t)(ej->animin - 1u) : 0u;
                }
                else if (ej->edgr > 0u)
                {
                    ej->ani        = 1u;
                    ej->aniactive  = 0u;
                    ej->animax     = 0u;
                    ej->animin     = 1u;
                    ej->enemycycle = 1u;
                }
                else
                {
                    g_enemy_avail[j] = 1u;
                    g_state.enemies_killed++;
                }
                ej->aniwhenfire = 0u;
                if (ej->edlevel > 0 && ej->armorleft > (uint8_t)ej->edlevel)
                    ej->armorleft = (uint8_t)ej->edlevel;

                int16_t jx = (int16_t)(ej->ex + ej->mapoffset - 24);
                if (ej->size == 1u)
                    spawn_explosion_large((ej->flags & ENF_GROUND) != 0u,
                                          (uint8_t)(ej->explonum >> 1), jx, ej->ey);
                else
                    spawn_explosion(jx, (int16_t)(ej->ey - 6), 1u);
            }
        }
        return;
    }

    /* Enemy destroyed — destroy ALL linked parts together (tyrian2.c:1484)! */
    bool played_big = false;
    tyr_enemy_t *ej = g_enemies;
    for (uint8_t j = 0; j < TYR_MAX_ENEMIES; ++j, ++ej)
    {
        if (g_enemy_avail[j] == 1u)
            continue;
        uint8_t lj = ej->linknum;
        bool match = (j == i) || (link_id == 254u) ||
            (link_id != 255u && link_id != 0u &&
             (lj == link_id ||
              (link_id >= 100u && (uint8_t)(link_id - 100u) == lj) ||
              link_group_match(lj, link_id)));
        if (!match)
            continue;

        int16_t jx = (int16_t)(ej->ex + ej->mapoffset - 24);
        int16_t jy = ej->ey;
        uint8_t jsize = ej->size;
        uint8_t jground = (ej->flags & ENF_GROUND) != 0u;
        uint8_t jexplo = ej->explonum;
        uint16_t jdie = ej->enemydie;
        int16_t drop_ex = ej->ex;
        int16_t drop_ey = jy;
        int8_t  drop_mo = ej->mapoffset;

        if (ej->evalue > 0 && ej->evalue < 30000)
        {
            g_player[0].score += (uint32_t)ej->evalue;
            g_player[0].cash  += (uint32_t)ej->evalue;
        }
        if ((ej->flags & ENF_SPECIAL) != 0u && ej->flagnum >= 1u && ej->flagnum <= 10u)
            g_state.global_flags[ej->flagnum - 1u] = (ej->flags & ENF_SETTO) ? 1u : 0u;

        g_enemy_avail[j] = 1u;
        g_state.enemies_killed++;

        if (jsize == 1u)
        {
            spawn_explosion_large(jground != 0u, jexplo, jx, jy);
            played_big = true;
        }
        else
        {
            spawn_explosion(jx, jy, 1u);
        }

        /* Death-spawn drop (powerup / coin / sub-enemy) */
        if (jdie > 0u)
        {
            g_enemy_avail[j] = make_enemy(j, jdie);
            ej->ex = drop_ex;
            ej->ey = drop_ey;
            ej->mapoffset = drop_mo;
            ej->exc = 0;
            ej->eyc = 1;
        }
    }
    sid_play_sfx(played_big ? SFX_EXPLOSION_9 : SFX_EXPLOSION_4);
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_pshots(void)
{
    tyr_pshot_t *sh = g_pshots;
    for (uint8_t s = 0; s < TYR_MAX_PSHOTS; ++s, ++sh)
    {
        if (g_pshot_avail[s] == 0u)
            continue;

        g_pshot_avail[s]--;

        sh->xm += sh->xc;
        if (sh->xm <= 100) sh->x += sh->xm;
        sh->ym += sh->yc;
        sh->y  += sh->ym;

        if (sh->complicated)
        {
            sh->devx += sh->dirx;
            sh->x    += sh->devx;
            if (sh->devx >= (int8_t)sh->cirx || sh->devx <= -(int8_t)sh->cirx)
                sh->dirx = (int8_t)(-sh->dirx);
            sh->devy += sh->diry;
            sh->y    += sh->devy;
            if (sh->devy >= (int8_t)sh->ciry || sh->devy <= -(int8_t)sh->ciry)
                sh->diry = (int8_t)(-sh->diry);
        }

        if ((uint16_t)(sh->x + 20) > (uint16_t)(PLAY_W + 40) ||
            (uint16_t)(sh->y + 20) > (uint16_t)(PLAY_H + 36))
        {
            g_pshot_avail[s] = 0u;
            continue;
        }

        /* Draw shot sprite */
        uint16_t gr = (uint16_t)(sh->gr + sh->ani);
        if (++sh->ani >= sh->animax)
            sh->ani = 0u;
        if (gr < 60000u)
            draw_shot_sprite(sh->x, sh->y, gr);

        /* Collide against active enemies */
        tyr_enemy_t *e = g_enemies;
        for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i, ++e)
        {
            if (g_enemy_avail[i] != 0u)
                continue;
            if (e->armorleft == 255u || (e->flags & ENF_SCOREITEM) != 0u)
                continue; /* pickup or invulnerable scenery */

            /* Fast vertical reject before horizontal offset math */
            int16_t hh = e->size ? 18 : 10;
            int16_t dy = sh->y - e->ey;
            if (dy <= -hh || dy >= hh)
                continue;

            /* Playfield screen X matching update_and_draw_enemies: ex + mapoffset - 24 */
            int16_t sx = (int16_t)(e->ex + e->mapoffset - 24);
            int16_t hw = e->size ? 16 : 9;
            int16_t dx = sh->x - sx;
            if (dx > -hw && dx < hw)
            {
                g_pshot_avail[s] = 0u;
                handle_enemy_hit(i, e, sh->dmg, sh->x, sh->y);
                break;
            }
        }
    }
}

/* --- Enemy Update & Drawing (by layer range matching Tyrian z-order) --- */

__attribute__((noinline))
SEC_OVL_PLAY static void step_enemy_accel(tyr_enemy_t *e)
{
    if (e->excc != 0 && --e->exccw <= 0)
    {
        if (e->exc != e->exrev)
        {
            e->exc += e->exccadd;
            e->exccw = (int8_t)e->exccwmax;
        }
        if (e->exc == e->exrev)
        {
            e->excc    = (int8_t)(-e->excc);
            e->exrev   = (int8_t)(-e->exrev);
            e->exccadd = (int8_t)(-e->exccadd);
        }
    }
    if (e->eycc != 0 && --e->eyccw <= 0)
    {
        if (e->eyc != e->eyrev)
        {
            e->eyc += e->eyccadd;
            e->eyccw = (int8_t)e->eyccwmax;
        }
        if (e->eyc == e->eyrev)
        {
            e->eycc    = (int8_t)(-e->eycc);
            e->eyrev   = (int8_t)(-e->eyrev);
            e->eyccadd = (int8_t)(-e->eyccadd);
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_enemies(uint8_t range_start,
                                                 int16_t layer_x_ofs, int8_t bg_dy)
{
    uint8_t range_end = (uint8_t)(range_start + 25u);

    tyr_enemy_t *e = &g_enemies[range_start];
    for (uint8_t i = range_start; i < range_end; ++i, ++e)
    {
        if (g_enemy_avail[i] == 1u)
            continue;

        e->mapoffset = (int8_t)layer_x_ofs;

        /* Animation cycle */
        if (e->aniactive == 1u && e->ani > 0u)
        {
            e->enemycycle++;
            if (e->animax > 0u && e->enemycycle == e->animax)
                e->aniactive = e->aniwhenfire;
            else if (e->enemycycle > e->ani)
                e->enemycycle = (e->animin >= 1u) ? e->animin : 1u;
        }
        if (e->enemycycle == 0u)
            e->enemycycle = 1u;

        /* Draw enemy sprite at exact playfield X = ex + layer_x_ofs - 24
         * (2x2 sprites are centered at (sx - 6, ey - 7) matching tyrian2.c:149) */
        uint16_t gr;
        if ((e->flags & ENF_EDAMAGED) != 0u && e->edani == 0 && e->edgr > 0u)
        {
            gr = e->edgr;
        }
        else
        {
            if (e->enemycycle != e->cached_cycle)
            {
                e->cur_gr = tyr_get_enemy_graphic(e->enemytype, e->enemycycle);
                e->cached_cycle = e->enemycycle;
            }
            gr = e->cur_gr;
        }

        if (gr == 999u)
        {
            g_enemy_avail[i] = 1u;
            continue;
        }

        int16_t sx = (int16_t)(e->ex + layer_x_ofs - 24);
        if (gr > 0u && sx > -48 && sx < PLAY_W + 48)
        {
            const spr2_bank_info_t *bank = tyr_get_bank_ptr(e->bank_slot);
            if (e->size == 0u)
            {
                if (e->ey > -14)
                {
                    uint32_t addr = asset_get_spr2_addr(bank, gr);
                    if (addr)
                        blit_sprite2(sx, e->ey, addr);
                }
            }
            else
            {
                blit_sprite2x2_bank((int16_t)(sx - 6), (int16_t)(e->ey - 7), bank, gr);
            }
        }
        e->flags &= (uint8_t)(~ENF_DAMAGED);

        /* Movement (after draw, matching tyrian2.c:167-223 order & exrev/eyrev reversal) */
        step_enemy_accel(e);

        e->ex += e->exc;
        if (e->fixedmovey != 0)
            e->ey += e->fixedmovey;
        else
            e->ey += (int16_t)(e->eyc + bg_dy);

        /* Off-screen cull (matching tyrian2.c:218-223: ey < -112 preserves d5=-84 rows!) */
        if ((uint16_t)(e->ex + 80) > (uint16_t)(PLAY_W + 200) ||
            (uint16_t)(e->ey + 112) > (uint16_t)(PLAY_H + 152))
        {
            g_enemy_avail[i] = 1u;
            continue;
        }

        /* Enemy turrets */
        if ((e->flags & ENF_SCOREITEM) == 0u &&
            e->ey >= 0 && e->ey < PLAY_H - 16)
        {
            for (uint8_t t = 0; t < 3u; ++t)
            {
                if (e->freq[t] > 0u && e->tur[t] > 0u)
                {
                    if (--e->eshotwait[t] == 0u)
                    {
                        e->eshotwait[t] = (uint8_t)(e->freq[t] * 2u + 8u);
                        spawn_enemy_shot((int16_t)(sx + 6), (int16_t)(e->ey + 8), e->tur[t]);
                    }
                }
            }
        }

        /* Track boss health bar if this enemy belongs to boss_link */
        if (g_state.boss_link != 0u && e->linknum == g_state.boss_link)
        {
            if (e->armorleft > g_state.boss_cur_hp)
                g_state.boss_cur_hp = e->armorleft;
        }

        /* Player collision / pickup collection (P1 + optional P2) */
        uint8_t hit = find_hit_player((int16_t)(sx + 6), (int16_t)(e->ey + 7),
                                      e->size ? 18 : 13, false);
        if (hit != 0xFFu)
        {
            if (e->flags & ENF_SCOREITEM)
            {
                g_enemy_avail[i] = 1u;
                if (e->evalue > 0)
                {
                    g_player[0].cash  += (uint32_t)e->evalue;
                    g_player[0].score += (uint32_t)e->evalue;
                    sid_play_sfx(SFX_ITEM);
                }
                else if (g_player[hit].front_power < 11u)
                {
                    g_player[hit].front_power++;
                    sid_play_sfx(SFX_POWERUP);
                }
            }
            else if (e->armorleft != 255u && (e->flags & ENF_GROUND) == 0u)
            {
                damage_player(&g_player[hit], 2u);
            }
        }
    }
}

/* --- Live Sidekicks (opt_left / opt_right, SoA + noinline to prevent 2x unroll) --- */

__attribute__((noinline))
SEC_OVL_PLAY static void step_one_sidekick(uint8_t k, bool firing)
{
    uint8_t opt = g_state.sk.option[k];
    uint8_t wp  = g_state.sk.wport[k];
    if (opt == 0u && wp == 0u)
        return;

    uint8_t px = (uint8_t)g_player[0].x;
    uint8_t py = (uint8_t)g_player[0].y;
    uint8_t st = g_state.sk.style[k];
    uint8_t sx, sy;
    if (st == 0u)
    {
        sx = k ? (uint8_t)((px < 224u) ? (px + 24u) : 248u)
               : (uint8_t)((px > 14u)  ? (px - 12u) : 2u);
        sy = (uint8_t)(py + 8u);
    }
    else if (st == 1u)
    {
        sx = g_state.sk.x[k];
        sy = g_state.sk.y[k];
        uint8_t tx = k ? (uint8_t)(px + 14u) : (uint8_t)(px - 6u);
        uint8_t ty = (uint8_t)(py + 18u);
        if (tx > sx) sx += 2u; else if (tx < sx) sx -= 2u;
        if (ty > sy) sy += 2u; else if (ty < sy) sy -= 2u;
    }
    else if (st == 2u)
    {
        sx = (uint8_t)(px + 6u);
        sy = (py > 18u) ? (uint8_t)(py - 16u) : 4u;
    }
    else
    {
        uint8_t ang = (uint8_t)(sk_angle + (k ? 128u : 0u));
        sx = (uint8_t)((int8_t)(tyr_sin8(ang) >> 2) + (int16_t)px + 6);
        sy = (uint8_t)((int8_t)(tyr_cos8(ang) >> 2) + (int16_t)py + 7);
    }
    g_state.sk.x[k] = sx;
    g_state.sk.y[k] = sy;

    if (g_state.sk.repeat[k] > 0u)
        g_state.sk.repeat[k]--;
    if (firing && wp > 0u && g_state.sk.repeat[k] == 0u)
    {
        fire_sx = (int16_t)sx;
        fire_sy = (int16_t)sy - 8;
        fire_weapon_id(NULL, g_state.sk.wpnum[k],
                       &g_state.sk.repeat[k], &g_state.sk.multipos[k]);
    }

    uint16_t gr = g_state.sk.gr[k];
    if (opt > 0u && gr > 0u)
    {
        if (opt == 1u && g_state.sk.ani[k] > 1u && ++g_state.sk.ani_cur[k] >= g_state.sk.ani[k])
            g_state.sk.ani_cur[k] = 0u;
        gr = (uint16_t)(gr + g_state.sk.ani_cur[k]);
        if (st == 1u || st == 2u)
            blit_sprite2x2_bank((int16_t)sx - 6, (int16_t)sy, &g_state.bank_powerups, gr);
        else
            blit_sprite2((int16_t)sx, (int16_t)sy, asset_get_spr2_addr(&g_state.bank_ships, gr));
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_sidekicks(bool firing)
{
    if (!g_player[0].is_alive || g_state.end_level)
        return;
    sk_angle = (uint8_t)(sk_angle + 4u);
    step_one_sidekick(0u, firing);
    step_one_sidekick(1u, firing);
}

/* --- HUD Rendering (Layer 1 TILE8 incremental updates) --- */

__attribute__((noinline))
SEC_OVL_PLAY static void hud_draw_wpn_pips(uint8_t y, uint8_t pwr)
{
    if (pwr > 11u) pwr = 11u;
    hud_fill_rect(289u, y, 22u, 3u, HUD_OPAQUE_BLACK);
    if (pwr > 0u)
        hud_fill_rect(289u, y, (uint16_t)(pwr << 1), 3u, 121u);
}

__attribute__((noinline))
SEC_OVL_PLAY static void hud_draw_score(uint32_t val)
{
    static const uint32_t p10[7] = {
        1000000UL, 100000UL, 10000UL, 1000UL, 100UL, 10UL, 1UL
    };
    if (val > 9999999UL) val = 9999999UL;
    uint16_t x = 20u;
    for (uint8_t i = 0; i < 7u; ++i, x += 5u)
    {
        uint8_t d = 0u;
        uint32_t sub = p10[i];
        while (val >= sub)
        {
            val -= sub;
            d++;
        }
        hud_draw_tiny_glyph(x, 189u, d);
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_hud(void)
{
    const tyr_player_t *p = &g_player[0];

    if (p->shield != hud_st.shield)
    {
        hud_st.shield = p->shield;
        hud_draw_vbar(270u, 194u, p->shield, p->shield_max, 144u);
    }
    if (p->armor != hud_st.armor)
    {
        hud_st.armor = p->armor;
        hud_draw_vbar(307u, 194u, p->armor, p->armor_max, 224u);
    }
    if (p->power_level != hud_st.power)
    {
        uint8_t h = (p->power_level <= 90u) ? p->power_level : 90u;
        hud_update_power(h, hud_st.power);
        hud_st.power = h;
    }
    if (p->front_power != hud_st.fpwr)
    {
        hud_st.fpwr = p->front_power;
        hud_draw_wpn_pips(17u, p->front_port ? p->front_power : 0u);
    }
    if (p->rear_power != hud_st.rpwr)
    {
        hud_st.rpwr = p->rear_power;
        hud_draw_wpn_pips(38u, p->rear_port ? p->rear_power : 0u);
    }
    if (p->rear_mode != hud_st.rmode)
    {
        hud_st.rmode = p->rear_mode;
        hud_fill_rect(285u, 44u, 8u, 4u, (p->rear_mode == 0u) ? 236u : HUD_OPAQUE_BLACK);
        hud_fill_rect(302u, 44u, 8u, 4u, (p->rear_mode != 0u) ? 236u : HUD_OPAQUE_BLACK);
    }
    if (p->score != hud_st.score)
    {
        hud_st.score = p->score;
        hud_draw_score(p->score);
    }
    if (g_state.game_mode != GMODE_STORY && p->lives != hud_st.lives)
    {
        hud_st.lives = p->lives;
        hud_draw_tiny_glyph(82u, 189u, 13u); /* 'L' */
        hud_draw_tiny_glyph(87u, 189u, (p->lives <= 9u) ? p->lives : 9u);
    }
    if (g_state.boss_link != 0u && g_state.boss_cur_hp != hud_st.boss)
    {
        hud_st.boss = g_state.boss_cur_hp;
        hud_draw_boss_bar(g_state.boss_cur_hp, g_state.boss_max_hp);
    }
    hud_update_fps();
}

/* --- Starfield --- */

SEC_OVL_PLAY static void init_stars(void)
{
    for (uint8_t i = 0; i < STAR_COUNT; ++i)
    {
        star_x[i]   = (uint8_t)(tyr_rand16() & 0xFFu);
        uint8_t ry  = (uint8_t)(tyr_rand16() & 0xFFu);
        if (ry >= PLAY_H) ry -= PLAY_H;
        star_y[i]   = ry;
        star_col[i] = (uint8_t)(11u + (i & 3u));
    }
}

SEC_OVL_PLAY static void update_and_draw_stars(void)
{
    if (!g_state.star_active)
        return;
    for (uint8_t i = 0; i < STAR_COUNT; ++i)
    {
        uint8_t spd = (uint8_t)(1u + (i & 3u));
        star_y[i] = (uint8_t)(star_y[i] + spd);
        if (star_y[i] >= PLAY_H)
        {
            star_y[i] = 0u;
            star_x[i] = (uint8_t)(tyr_rand16() & 0xFFu);
        }
        blit_fill_clip(star_x[i], star_y[i], 1u, 1u, star_col[i]);
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void step_player_ship(tyr_player_t *pl, int8_t dx, int8_t dy)
{
    pl->x += dx;
    pl->y += dy;
    if (pl->x < 4)   pl->x = 4;
    if (pl->x > 236) pl->x = 236;
    if (pl->y < 8)   pl->y = 8;
    if (pl->y > 152) pl->y = 152;
    pl->x_vel = dx;

    if (pl->power_level < pl->power_max)
    {
        pl->power_level = (uint8_t)(pl->power_level + pl->power_speed);
        if (pl->power_level > pl->power_max)
            pl->power_level = pl->power_max;
    }
    if (pl->invuln > 0u)
        pl->invuln--;
    if (pl->front_repeat > 0u)
        pl->front_repeat--;
    if (pl->rear_repeat > 0u)
        pl->rear_repeat--;
}

__attribute__((noinline))
SEC_OVL_PLAY static void advance_scroll(uint8_t *bp, uint16_t *my, uint8_t step, uint16_t wrap)
{
    uint8_t pos = (uint8_t)(*bp + step);
    if (pos >= 28u)
    {
        pos -= 28u;
        *my = (*my > 0u) ? (uint16_t)(*my - 1u) : wrap;
    }
    *bp = pos;
}

__attribute__((noinline))
SEC_OVL_PLAY static bool step_player_death(tyr_player_t *pl, int16_t respawn_x)
{
    if (pl->is_alive)
        return false;
    if (pl->exploding_ticks > 0u)
    {
        pl->exploding_ticks--;
        if ((pl->exploding_ticks & 3u) == 0u)
        {
            int16_t ex = (int16_t)(pl->x + (int16_t)(tyr_rand16() & 31u) - 16);
            int16_t ey = (int16_t)(pl->y + (int16_t)(tyr_rand16() & 31u) - 16);
            spawn_explosion_large(false, 0u, ex, ey);
        }
        if ((pl->exploding_ticks & 7u) == 0u)
            sid_play_sfx(SFX_EXPLOSION_11);
        return false;
    }
    if (g_state.game_mode != GMODE_STORY && pl->lives > 1u)
    {
        pl->lives--;
        pl->x        = respawn_x;
        pl->y        = 152;
        pl->is_alive = 1u;
        pl->invuln   = 90u;
        pl->armor    = pl->armor_max;
        pl->shield   = (uint8_t)(pl->shield_max >> 1);
        sid_play_sfx(SFX_SOUL_OF_ZINGLON);
        return false;
    }
    return true; /* Permanently dead */
}

__attribute__((noinline))
SEC_OVL_PLAY static void joy_to_delta(uint8_t joy, int8_t *dx, int8_t *dy)
{
    *dx = (joy & JOY_LEFT) ? -4 : ((joy & JOY_RIGHT) ? 4 : 0);
    *dy = (joy & JOY_UP)   ? -4 : ((joy & JOY_DOWN)  ? 4 : 0);
}

__attribute__((noinline))
SEC_OVL_PLAY static void draw_player_ship(const tyr_player_t *pl)
{
    if (pl->is_alive && ((pl->invuln & 2u) == 0u))
    {
        int16_t bank_ofs = (pl->x_vel < -1) ? -2 : ((pl->x_vel > 1) ? 2 : 0);
        uint16_t sgr = (uint16_t)((int16_t)pl->ship_gr + bank_ofs);
        blit_sprite2x2_bank(pl->x, pl->y, &g_state.bank_ships, sgr);
    }
}

/* --- Main Mission Loop --- */

SEC_OVL_PLAY_ENTRY uint8_t ovl_play_mission(void)
{
    memset(map_cached_row, 0xFF, sizeof(map_cached_row));
    memset(&hud_st, 0xFF, sizeof(hud_st));
    sk_angle        = 0u;
    prev_f1         = 0u;
    end_song_played = 0u;
    top_enemy_over  = 0u;
    sky_enemy_over_all = 0u;
    memset(rep_explosions, 0, sizeof(rep_explosions));

    init_stars();
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;

    /* Clear bottom HUD message bar for live Score + Lives */
    hud_fill_rect(16u, 188u, 100u, 8u, HUD_OPAQUE_BLACK);

    uint8_t gameover_timer = 0u;

    while (!g_state.really_end_level)
    {
        /* 1. Execute scheduled level events at current scroll location */
        process_events();

        /* 2. Input & Player Movement (demo.1..5 keystream OR Port 2 Joystick + Keyboard) */
        tyr_player_t *p = &g_player[0];
        p->last_x = p->x;
        p->last_y = p->y;

        uint8_t joy = joy_read(2u);
        key_poll();
        if (key_runstop())
            return 0u; /* Return to menu/shop */
        bool k_fire = key_space() || key_return();

        int8_t dx = 0, dy = 0;
        bool firing = false;

        if (g_state.demo_mode)
        {
            if (joy != 0u || k_fire)
                return 0u;
            if (!tyr_demo_step(&dx, &dy, &firing))
                return 0u;
        }
        else if (gameover_timer == 0u)
        {
            joy_to_delta(joy, &dx, &dy);
            firing = ((joy & JOY_FIRE) != 0u) || k_fire;

            /* F1 toggles Rear Weapon Mode (0 / 1) */
            uint8_t cur_f1 = key_f1() ? 1u : 0u;
            if (cur_f1 && !prev_f1 && p->rear_port > 0u)
            {
                p->rear_mode ^= 1u;
                p->rear_multipos = 0u;
                sid_play_sfx(SFX_CLICK);
            }
            prev_f1 = cur_f1;
        }

        if (p->is_alive)
        {
            step_player_ship(p, dx, dy);

            /* Shield recharge */
            if (p->shield < p->shield_max && p->power_level > 12u)
            {
                if (++p->shield_wait >= 14u)
                {
                    p->shield_wait = 0u;
                    p->shield++;
                    p->power_level -= 4u;
                }
            }

            /* Fire weapons */
            if (firing)
            {
                fire_weapon_port(p, p->front_port, p->front_power, 0u,
                                 &p->front_repeat, &p->front_multipos);
                if (p->rear_port)
                    fire_weapon_port(p, p->rear_port, p->rear_power, p->rear_mode,
                                     &p->rear_repeat, &p->rear_multipos);
            }
        }

        /* Authentic Tyrian 3-layer horizontal parallax offsets (mainint.c:4443):
         * map_x3_ofs = 0..71, map_x2_ofs = 0..47, map_x1_ofs = 0..23 (division-free!) */
        int16_t tempX = (int16_t)(p->x + 24);
        if (tempX < 36)  tempX = 36;
        if (tempX > 260) tempX = 260;
        uint16_t span = (uint16_t)(260 - tempX); /* 0..224 */
        int16_t tempW = (int16_t)(((span * 82u) >> 8)); /* 0..71 */
        if (tempW > 71) tempW = 71;
        map_x3_ofs = tempW;
        map_x2_ofs = (int16_t)(((uint16_t)tempW * 171u) >> 8);
        map_x1_ofs = (int16_t)(map_x2_ofs >> 1);
        g_state.map_x_ofs = map_x1_ofs;

        if (g_state.two_player && g_player[1].is_alive)
        {
            tyr_player_t *p2 = &g_player[1];
            uint8_t j2 = joy_read(1u);
            int8_t dx2, dy2;
            joy_to_delta(j2, &dx2, &dy2);
            step_player_ship(p2, dx2, dy2);
            if (j2 & JOY_FIRE)
                fire_weapon_port(p2, p2->front_port, p2->front_power, 0u,
                                 &p2->front_repeat, &p2->front_multipos);
        }

        /* Handle player death explosions, Arcade respawn, and Game Over */
        bool p0_dead = step_player_death(&g_player[0], 120);
        bool p1_dead = g_state.two_player ? step_player_death(&g_player[1], 152) : true;
        if (p0_dead && p1_dead)
        {
            if (gameover_timer == 0u)
                sid_play_song(SONG_GAME_OVER);
            gameover_timer++;
            if (gameover_timer > 140u ||
                (gameover_timer > 25u && (((joy & JOY_FIRE) != 0u) || k_fire)))
                return 0u;
        }

        /* 3. Advance 3-layer scroll & cur_loc */
        uint8_t m1 = g_state.back_move;
        uint8_t m2 = g_state.back_move2;
        uint8_t m3 = g_state.back_move3;
        uint8_t m1_step = 0u;

        if (--g_state.map1_delay == 0u)
        {
            g_state.map1_delay = g_state.map1_delay_max;
            m1_step = m1;
            g_state.cur_loc += m1;
            advance_scroll(&g_state.back_pos, &g_state.map_y, m1, 299u);
        }
        else if (g_state.force_events && m1 == 0u)
        {
            g_state.cur_loc++;
        }

        if (--g_state.map2_delay == 0u)
        {
            g_state.map2_delay = g_state.map2_delay_max;
            advance_scroll(&g_state.back_pos2, &g_state.map_y2, m2, 599u);
        }

        advance_scroll(&g_state.back_pos3, &g_state.map_y3, m3, 599u);

        fetch_map_strips();

        /* 4. Render Frame in Authentic Tyrian Z-Order via Staged 2D DMA List */
        blit_begin_frame();
        g_state.boss_cur_hp = 0u;

        /* Layer 1 ground tiles: col c at (c - 3)*24 + map_x1_ofs (locked 1:1 with ground enemies!) */
        draw_bg_layer(0u);
        update_and_draw_stars();

        /* Layer 2 (clouds/structures) when behind ground enemies (bg2_over == 0 or 3) */
        if (g_state.bg2_over == 0u || g_state.bg2_over == 3u)
        {
            if (strip_flags[1] & 1u)
                blit_flush(); /* overlap BG1 DMA with BG2 CPU loop (zero reu_read) */
            draw_bg_layer(1u);
        }

        /* Ground enemies (slots 25..49 & 75..99): locked 1:1 to BG1 X and Y! */
        update_and_draw_enemies(25u, map_x1_ofs, (int8_t)m1_step);
        update_and_draw_enemies(75u, map_x1_ofs, (int8_t)m1_step);

        /* Layer 2 clouds/structures ABOVE ground enemies (default bg2_over == 1!):
         * Flush BG1 + ground enemies right BEFORE draw_bg_layer(1u) so BG1 DMA runs
         * 100% in parallel with BG2 (and BG3 if bg3_over==2) without stalling on reu_read! */
        if (g_state.bg2_over == 1u)
        {
            if (strip_flags[1] & 1u)
                blit_flush();
            draw_bg_layer(1u);
        }

        /* Layer 3 when bg3_over == 2 (under sky enemies) */
        if (g_state.bg3_over == 2u)
            draw_bg_layer(2u);

        /* Sky enemies (slots 0..24) when !sky_enemy_over_all */
        if (!sky_enemy_over_all)
            update_and_draw_enemies(0u, map_x2_ofs, 0);

        /* Layer 3 when bg3_over == 0 (ABOVE sky enemies, BELOW top enemies!) */
        if (g_state.bg3_over == 0u)
            draw_bg_layer(2u);

        /* Top enemies (slots 50..74) when !top_enemy_over */
        if (!top_enemy_over)
            update_and_draw_enemies(50u, map_x3_ofs, (int8_t)m3);

        /* Player shots & Enemy shots */
        update_and_draw_pshots();
        update_and_draw_eshots();

        /* Player 1 (+ optional Player 2) ships & live sidekicks */
        draw_player_ship(&g_player[0]);
        if (g_state.two_player)
            draw_player_ship(&g_player[1]);
        update_and_draw_sidekicks(firing);

        /* Layer 3 overhangs ABOVE player (bg3_over == 1), then over-top/over-sky enemies */
        if (g_state.bg3_over == 1u)
            draw_bg_layer(2u);
        if (top_enemy_over)
            update_and_draw_enemies(50u, map_x3_ofs, (int8_t)m3);
        if (sky_enemy_over_all)
            update_and_draw_enemies(0u, map_x2_ofs, 0);

        /* Explosions */
        update_and_draw_explosions();

        /* High clouds ABOVE everything (bg2_over == 2) */
        if (g_state.bg2_over == 2u)
            draw_bg_layer(1u);

        /* Game Over overlay banner */
        if (gameover_timer > 0u)
        {
            tyr_draw_text_center(132, 74, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "GAME OVER");
            if (gameover_timer > 25u)
                tyr_draw_text_center(132, 100, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "PRESS FIRE");
        }

        /* 5. Flush Final DMA List, Update HUD in Parallel, Sync VBlank, Tear-Free Flip */
        blit_flush();
        update_hud();
        blit_end_frame_finish();

        if (g_state.end_level && gameover_timer == 0u)
        {
            if (!end_song_played)
            {
                end_song_played = 1u;
                sid_play_song(SONG_END_LEVEL);
            }
            if (++g_state.level_end_timer >= 60u)
                g_state.really_end_level = 1u;
        }

        sys_wait_tyrian_tick();
        blit_flip_front();
    }

    return 1u; /* Level completed */
}
