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
static uint8_t  hud_last_shield;
static uint8_t  hud_last_armor;
static uint8_t  hud_last_power;
static uint8_t  hud_last_boss;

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

    /* Tyrian's draw_background loops i = -1..6 starting at row (map_y - 1). */
    uint16_t r0 = (map_y > 0u) ? (uint16_t)(map_y - 1u) : (uint16_t)(max_rows - 1u);
    if (r0 == map_cached_row[layer])
        return;
    map_cached_row[layer] = r0;
    uint8_t *p = dst;
    for (uint8_t r = 0; r < 9u; ++r)
    {
        uint16_t rr = (uint16_t)(r0 + r);
        if (rr >= max_rows) rr -= max_rows;
        reu_read(p, base_xram + (uint32_t)((uint16_t)(rr * row_bytes)), row_bytes);
        p += row_bytes;
    }

    if (layer == 0u)
    {
        strip_flags[0] = 1u;
        return;
    }

    uint8_t mask = 0u;
    const uint8_t *fl = (layer == 1u) ? g_bg2_opaque : g_bg3_opaque;
    uint8_t total = (uint8_t)(row_bytes * 8u);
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

SEC_OVL_PLAY static void spawn_explosion(int16_t x, int16_t y, int8_t delta_y, uint16_t type)
{
    if (y <= -16 || y >= 190)
        return;
    for (uint8_t i = 0; i < TYR_MAX_EXPLOSIONS; ++i)
    {
        if (g_explosions[i].ttl == 0u)
        {
            tyr_explosion_t *ex = &g_explosions[i];
            ex->x = x;
            ex->y = y;
            if (type == 6u) { ex->y += 12; ex->x += 2; }
            else if (type == 98u) { type = 6u; }
            if (type >= 14u) type = 1u;
            ex->sprite  = explosion_defs[type].sprite;
            ex->ttl     = explosion_defs[type].ttl;
            ex->delta_y = delta_y;
            ex->flags   = 0u;
            return;
        }
    }
}

SEC_OVL_PLAY static void spawn_explosion_large(bool ground, uint8_t explo_num, int16_t x, int16_t y)
{
    if (y < -14)
        return;
    /* All 4 aligned 12x14 quadrants of a Tyrian 24x28 explosion! */
    uint8_t b = ground ? 2u : 7u;
    spawn_explosion((int16_t)(x - 6), (int16_t)(y - 14), 0, b);
    spawn_explosion((int16_t)(x + 6), (int16_t)(y - 14), 0, (uint16_t)(b + 2u));
    spawn_explosion((int16_t)(x - 6), y,                 0, (uint16_t)(b + 1u));
    spawn_explosion((int16_t)(x + 6), y,                 0, (uint16_t)(b + 3u));

    uint8_t big = 0u;
    if (explo_num > 10u)
    {
        explo_num = (uint8_t)(explo_num - 10u);
        big = 1u;
    }
    if (explo_num > 0u)
    {
        for (uint8_t i = 0; i < MAX_REP_EXPLOSIONS; ++i)
        {
            if (rep_explosions[i].ttl == 0u)
            {
                rep_explosions[i].ttl   = explo_num;
                rep_explosions[i].delay = 2u;
                rep_explosions[i].x     = x;
                rep_explosions[i].y     = y;
                rep_explosions[i].big   = big;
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
    for (uint8_t i = 0; i < MAX_REP_EXPLOSIONS; ++i)
    {
        if (rep_explosions[i].ttl == 0u)
            continue;
        if (rep_explosions[i].delay > 0u)
        {
            rep_explosions[i].delay--;
            continue;
        }
        rep_explosions[i].y += (int16_t)(g_state.back_move2 + 1u);
        int16_t rx = (int16_t)(rep_explosions[i].x + (int16_t)((tyr_rand16() & 31u) - 16));
        int16_t ry = (int16_t)(rep_explosions[i].y + (int16_t)((tyr_rand16() & 31u) - 24));
        if (rep_explosions[i].big)
        {
            spawn_explosion_large(false, 0u, rx, ry);
            rep_explosions[i].delay = (uint8_t)(4u + (tyr_rand16() & 3u));
            sid_play_sfx(SFX_EXPLOSION_9);
        }
        else
        {
            spawn_explosion(rx, ry, 0, 1u);
            rep_explosions[i].delay = 3u;
            sid_play_sfx(SFX_EXPLOSION_4);
        }
        rep_explosions[i].ttl--;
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
SEC_OVL_PLAY static void set_enemy_accel(int8_t v, int8_t *cc, int8_t *ccw,
                                         uint8_t *ccwmax, int8_t *ccadd)
{
    *cc     = v;
    *ccw    = (int8_t)((v < 0) ? -v : v);
    *ccwmax = (uint8_t)(*ccw);
    *ccadd  = (v > 0) ? 1 : -1;
}

SEC_OVL_PLAY static uint8_t make_enemy(uint8_t slot_idx, uint16_t edat_id)
{
    tyr_enemy_def_t def;
    tyr_get_enemy_def(edat_id, &def);

    tyr_enemy_t *e = &g_enemies[slot_idx];
    memset(e, 0, sizeof(*e));

    e->enemytype  = edat_id;
    e->bank_slot  = resolve_enemy_bank_slot(def.shapebank);
    e->cur_gr     = def.egraphic[0];
    e->cached_cycle = 1u;
    e->ex         = jitter_start(def.startx, def.startxc);
    e->ey         = jitter_start(def.starty, def.startyc);
    e->exc        = def.xmove;
    e->eyc        = def.ymove;
    e->exca       = def.xmove;
    e->eyca       = def.ymove;
    set_enemy_accel(def.xcaccel, &e->excc, &e->exccw, &e->exccwmax, &e->exccadd);
    set_enemy_accel(def.ycaccel, &e->eycc, &e->eyccw, &e->eyccwmax, &e->eyccadd);
    e->xaccel     = (uint8_t)def.xaccel;
    e->yaccel     = (uint8_t)def.yaccel;
    e->exrev      = (def.xrev == 0) ? 100 : ((def.xrev == -99) ? 0 : def.xrev);
    e->eyrev      = (def.yrev == 0) ? 100 : ((def.yrev == -99) ? 0 : def.yrev);
    e->armorleft  = def.armor;
    e->size       = def.esize;
    e->ani        = def.ani;
    e->animin     = 1u;
    if (def.animate == 1u)
    {
        e->enemycycle = 0u;
        e->aniactive  = 1u;
    }
    else if (def.animate == 2u)
    {
        e->enemycycle  = 1u;
        e->aniactive   = 2u;
        e->animax      = def.ani;
        e->aniwhenfire = 2u;
    }
    else
    {
        e->enemycycle = 1u;
    }
    e->edgr       = def.dgr;
    e->edlevel    = def.dlevel;
    e->edani      = def.dani;
    e->evalue     = def.value;
    e->enemydie   = def.eenemydie;
    e->launchfreq = def.elaunchfreq;
    e->launchwait = def.elaunchfreq;
    {
        uint16_t lt = def.elaunchtype;
        while (lt >= 1000u) lt -= 1000u;
        e->launchtype = lt;
    }
    e->explonum   = (uint8_t)(def.explosiontype >> 1);
    e->flags      = ((def.explosiontype & 1u) == 0u) ? ENF_GROUND : 0u;
    if (def.dani < 0)
        e->flags |= ENF_EDAMAGED;

    for (uint8_t t = 0; t < 3u; ++t)
    {
        e->tur[t]  = def.tur[t];
        e->freq[t] = def.freq[t];
        e->eshotwait[t] = (uint8_t)(def.freq[t] ? (1u + (tyr_rand16() & 15u)) : 0u);
    }

    /* Authentic OpenTyrian armor / scoreitem semantics (tyrian2.c:3982-4045):
     *   def.armor > 0  -> avail = 0 (254 is real boss HP, 255 is invulnerable)
     *   def.armor == 0 -> avail = 2, armorleft = 255, scoreitem if value != 0 */
    if (def.armor > 0u)
    {
        if (def.armor != 255u)
            g_state.total_enemies++;
        return 0u;
    }
    e->armorleft = 255u;
    if (e->evalue != 0)
        e->flags |= ENF_SCOREITEM;
    return 2u;
}

SEC_OVL_PLAY static int8_t spawn_event_enemy_ofs(uint8_t type_ofs, uint8_t range_start, const tyr_event_t *ev)
{
    uint8_t end = (uint8_t)(range_start + 25u);
    if (end > TYR_MAX_ENEMIES)
        end = TYR_MAX_ENEMIES;

    for (uint8_t i = range_start; i < end; ++i)
    {
        if (g_enemy_avail[i] == 1u)
        {
            uint16_t etype = (uint16_t)(ev->eventdat + type_ofs);
            g_enemy_avail[i] = make_enemy(i, etype);
            tyr_enemy_t *e = &g_enemies[i];

            if (ev->eventdat2 != -99)
            {
                if (range_start == 0u)
                {
                    e->ex = (int16_t)(ev->eventdat2 - (int16_t)(g_state.lvl.map_x - 1u) * 24);
                    e->ey = -28;
                }
                else if (range_start == 25u || range_start == 75u)
                {
                    e->ex = (int16_t)(ev->eventdat2 - (int16_t)(g_state.lvl.map_x - 1u) * 24 - 12);
                    e->ey = -28;
                }
                else
                {
                    e->ex = (int16_t)(ev->eventdat2 - (int16_t)g_state.lvl.map_x3 * 24 - 42);
                    e->ey = -28;
                }
            }

            if (g_state.small_enemy_adjust && e->size == 0u)
            {
                e->ex -= 10;
                e->ey -= 7;
            }

            e->ey        += ev->eventdat5;
            e->eyc       += ev->eventdat3;
            e->linknum    = ev->eventdat4;
            e->fixedmovey = ev->eventdat6;
            return (int8_t)i;
        }
    }
    return -1;
}

SEC_OVL_PLAY static int8_t spawn_event_enemy(uint8_t range_start, const tyr_event_t *ev)
{
    return spawn_event_enemy_ofs(0u, range_start, ev);
}

__attribute__((noinline))
SEC_OVL_PLAY static void process_events(void)
{
    while (g_state.event_loc < g_state.lvl.max_event)
    {
        const tyr_event_t *ev = tyr_get_event(g_state.event_loc);
        if (ev->eventtime > g_state.cur_loc)
            break;

        tyr_event_t cur = *ev;
        g_state.event_loc++;

        switch (cur.eventtype)
        {
        case 1: /* Star speed */
            g_state.star_speed = (int8_t)cur.eventdat;
            break;

        case 2: /* Background scroll speeds */
        case 30:
            g_state.map1_delay = g_state.map1_delay_max = 1u;
            g_state.map2_delay = g_state.map2_delay_max = 1u;
            g_state.back_move  = (uint8_t)cur.eventdat;
            g_state.back_move2 = (uint8_t)cur.eventdat2;
            g_state.back_move3 = (uint8_t)cur.eventdat3;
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
            g_state.stop_bg_num = (cur.eventdat <= 1) ? 1u : (uint8_t)cur.eventdat;
            break;

        case 5: /* Load enemy sprite shape banks */
            tyr_set_enemy_bank(0u, (cur.eventdat  > 0) ? (uint8_t)cur.eventdat  : 0u);
            tyr_set_enemy_bank(1u, (cur.eventdat2 > 0) ? (uint8_t)cur.eventdat2 : 0u);
            tyr_set_enemy_bank(2u, (cur.eventdat3 > 0) ? (uint8_t)cur.eventdat3 : 0u);
            tyr_set_enemy_bank(3u, (cur.eventdat4 > 0) ? (uint8_t)cur.eventdat4 : 0u);
            break;

        case 6:  (void)spawn_event_enemy(25u, &cur); break; /* Ground Enemy */
        case 7:  (void)spawn_event_enemy(50u, &cur); break; /* Top Enemy */
        case 8:  g_state.star_active = 0u; break;
        case 9:  g_state.star_active = 1u; break;
        case 10: (void)spawn_event_enemy(75u, &cur); break; /* Ground Enemy 2 */

        case 11: /* End Level */
            g_state.end_level = 1u;
            if (cur.eventdat == 1)
                g_state.really_end_level = 1u;
            break;

        case 12: /* Custom 4x4 Multi-Part Enemy */
        {
            uint8_t rng = 25u;
            if (cur.eventdat6 == 2)      rng = 0u;
            else if (cur.eventdat6 == 3) rng = 50u;
            else if (cur.eventdat6 == 4) rng = 75u;
            cur.eventdat6 = 0;
            (void)spawn_event_enemy_ofs(0u, rng, &cur);
            int8_t b1 = spawn_event_enemy_ofs(1u, rng, &cur);
            if (b1 >= 0) g_enemies[b1].ex += 24;
            int8_t b2 = spawn_event_enemy_ofs(2u, rng, &cur);
            if (b2 >= 0) g_enemies[b2].ey -= 28;
            int8_t b3 = spawn_event_enemy_ofs(3u, rng, &cur);
            if (b3 >= 0) { g_enemies[b3].ex += 24; g_enemies[b3].ey -= 28; }
            break;
        }

        case 13: g_state.enemies_active = 0u; break;
        case 14: g_state.enemies_active = 1u; break;
        case 15: (void)spawn_event_enemy(0u, &cur); break; /* Sky Enemy */

        case 17: /* Ground Enemy on Bottom */
        case 18: /* Sky Enemy on Bottom */
        case 23:
        case 32: /* Top Enemy on Bottom */
        {
            uint8_t rng = (cur.eventtype == 17u) ? 25u : ((cur.eventtype == 32u) ? 50u : 0u);
            int8_t idx = spawn_event_enemy(rng, &cur);
            if (idx >= 0)
                g_enemies[idx].ey = (cur.eventtype == 32u) ? 190 : (int16_t)(180 + cur.eventdat5);
            break;
        }

        case 19: /* Enemy Global Move */
        {
            uint8_t i0 = 0u, i1 = TYR_MAX_ENEMIES;
            bool all = false;
            if (cur.eventdat3 == 2)      { i0 = 0u;  i1 = 25u; all = true; }
            else if (cur.eventdat3 == 1) { i0 = 25u; i1 = 50u; all = true; }
            else if (cur.eventdat3 == 3) { i0 = 50u; i1 = 75u; all = true; }
            else if (cur.eventdat3 == 99){ i0 = 0u;  i1 = TYR_MAX_ENEMIES; all = true; }

            for (uint8_t i = i0; i < i1; ++i)
            {
                if (g_enemy_avail[i] != 1u && (all || g_enemies[i].linknum == cur.eventdat4))
                {
                    if (cur.eventdat  != -99) g_enemies[i].exc = (int8_t)cur.eventdat;
                    if (cur.eventdat2 != -99) g_enemies[i].eyc = (int8_t)cur.eventdat2;
                    if (cur.eventdat6 == -99) g_enemies[i].fixedmovey = 0;
                    else if (cur.eventdat6 != 0) g_enemies[i].fixedmovey = cur.eventdat6;
                    if (cur.eventdat5 > 0) g_enemies[i].enemycycle = (uint8_t)cur.eventdat5;
                }
            }
            break;
        }

        case 20: /* Enemy Global Accel */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u &&
                    (cur.eventdat4 == 0u || g_enemies[i].linknum == cur.eventdat4))
                {
                    if (cur.eventdat != -99)
                        set_enemy_accel((int8_t)cur.eventdat, &g_enemies[i].excc, &g_enemies[i].exccw,
                                        &g_enemies[i].exccwmax, &g_enemies[i].exccadd);
                    if (cur.eventdat2 != -99)
                        set_enemy_accel((int8_t)cur.eventdat2, &g_enemies[i].eycc, &g_enemies[i].eyccw,
                                        &g_enemies[i].eyccwmax, &g_enemies[i].eyccadd);
                    if (cur.eventdat5 > 0) g_enemies[i].enemycycle = (uint8_t)cur.eventdat5;
                    if (cur.eventdat6 > 0)
                    {
                        g_enemies[i].ani       = (uint8_t)cur.eventdat6;
                        g_enemies[i].animin    = (uint8_t)cur.eventdat5;
                        g_enemies[i].animax    = 0u;
                        g_enemies[i].aniactive = 1u;
                    }
                }
            }
            break;

        case 21: g_state.bg3_over = 1u; break;
        case 22: g_state.bg3_over = 0u; break;
        case 42: g_state.bg3_over = 2u; break;
        case 43: g_state.bg2_over = (uint8_t)cur.eventdat; break;

        case 24: /* Global Animate */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u && g_enemies[i].linknum == cur.eventdat4)
                {
                    g_enemies[i].aniactive = 1u;
                    g_enemies[i].aniwhenfire = 0u;
                    if (cur.eventdat2 > 0)
                    {
                        g_enemies[i].enemycycle = (uint8_t)cur.eventdat2;
                        g_enemies[i].animin = (uint8_t)cur.eventdat2;
                    }
                    if (cur.eventdat > 0) g_enemies[i].ani = (uint8_t)cur.eventdat;
                }
            }
            break;

        case 25: /* Global Armor Set */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u &&
                    (cur.eventdat4 == 0u || g_enemies[i].linknum == cur.eventdat4))
                    g_enemies[i].armorleft = (uint8_t)cur.eventdat;
            }
            break;

        case 26: g_state.small_enemy_adjust = (uint8_t)cur.eventdat; break;

        case 27: /* Global AccelRev */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u &&
                    (cur.eventdat4 == 0u || g_enemies[i].linknum == cur.eventdat4))
                {
                    if (cur.eventdat  != -99) g_enemies[i].exrev = (int8_t)cur.eventdat;
                    if (cur.eventdat2 != -99) g_enemies[i].eyrev = (int8_t)cur.eventdat2;
                }
            }
            break;

        case 31: /* Fire Override */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u &&
                    (cur.eventdat4 == 99u || g_enemies[i].linknum == cur.eventdat4))
                {
                    g_enemies[i].freq[0] = (uint8_t)cur.eventdat;
                    g_enemies[i].freq[1] = (uint8_t)cur.eventdat2;
                    g_enemies[i].freq[2] = (uint8_t)cur.eventdat3;
                    g_enemies[i].eshotwait[0] = 1u;
                    g_enemies[i].eshotwait[1] = 1u;
                    g_enemies[i].eshotwait[2] = 1u;
                }
            }
            break;

        case 33: /* Enemy Drop / Death Spawn */
        case 45:
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u && g_enemies[i].linknum == cur.eventdat4)
                    g_enemies[i].enemydie = (uint16_t)cur.eventdat;
            }
            break;

        case 38: /* Jump to curLoc */
            g_state.cur_loc = (uint16_t)cur.eventdat;
            g_state.event_loc = 0u;
            while (g_state.event_loc < g_state.lvl.max_event &&
                   tyr_get_event(g_state.event_loc)->eventtime < g_state.cur_loc)
                g_state.event_loc++;
            break;

        case 41: /* Clear enemies */
            if (cur.eventdat == 0)
                memset(g_enemy_avail, 1, sizeof(g_enemy_avail));
            else
                memset(g_enemy_avail, 1, 25u);
            break;

        case 28: top_enemy_over = 0u; break;
        case 29: top_enemy_over = 1u; break;
        case 35: /* Play new song (boss theme, etc.) */
            if (cur.eventdat > 0)
                sid_play_song((uint8_t)(cur.eventdat - 1));
            break;
        case 60: /* Assign Special Enemy Flag */
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] != 1u && g_enemies[i].linknum == cur.eventdat4)
                {
                    g_enemies[i].flags  |= ENF_SPECIAL;
                    g_enemies[i].flagnum = (uint8_t)cur.eventdat;
                    if (cur.eventdat2 == 1) g_enemies[i].flags |= ENF_SETTO;
                    else                    g_enemies[i].flags &= (uint8_t)(~ENF_SETTO);
                }
            }
            break;
        case 61: /* Conditional Flag Event Skip */
            if (cur.eventdat >= 1 && cur.eventdat <= 10 &&
                g_state.global_flags[cur.eventdat - 1] == (uint8_t)cur.eventdat2)
                g_state.event_loc = (uint16_t)(g_state.event_loc + cur.eventdat3);
            break;
        case 73: sky_enemy_over_all = (cur.eventdat == 1) ? 1u : 0u; break;

        case 79: /* Boss Health Bar */
            g_state.boss_link = (uint8_t)cur.eventdat;
            g_state.boss_max_hp = 0u;
            sid_play_sfx(SFX_WARNING);
            for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i)
            {
                if (g_enemy_avail[i] == 0u && g_enemies[i].linknum == g_state.boss_link)
                {
                    if (g_enemies[i].armorleft > g_state.boss_max_hp)
                        g_state.boss_max_hp = g_enemies[i].armorleft;
                }
            }
            break;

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

    tyr_weapon_t w;
    tyr_get_weapon(weapon_id, &w);

    uint8_t count = w.max;
    if (count == 0u) count = 1u;
    if (count > 4u)  count = 4u; /* cap burst per turret tick */

    for (uint8_t k = 0; k < count; ++k)
    {
        uint8_t s = find_zero_slot(g_eshot_avail, TYR_MAX_ESHOTS);
        if (s >= TYR_MAX_ESHOTS)
            break;
        tyr_eshot_t *es = &g_eshots[s];
        g_eshot_avail[s] = 1u;
        es->sx = (int16_t)(x + w.bx[k]);
        es->sy = (int16_t)(y + w.by[k]);
        es->sxm = w.sx[k];
        es->sym = w.sy[k];
        es->sxc = w.accelerationx;
        es->syc = w.acceleration;

        /* Aimed enemy shot (w.aim > 0): point toward player 0 */
        if (w.aim > 0u && g_player[0].is_alive)
        {
            int16_t dx = g_player[0].x - es->sx;
            int16_t dy = g_player[0].y - es->sy;
            int16_t adx = (dx < 0) ? -dx : dx;
            int16_t ady = (dy < 0) ? -dy : dy;
            int16_t dist = (adx > ady) ? adx : ady;
            if (dist < 4) dist = 4;
            int8_t spd = (int8_t)((w.aim > 6u) ? 6 : w.aim);
            es->sxm = (int8_t)((dx * spd) / dist);
            es->sym = (int8_t)((dy * spd) / dist);
            if (es->sxm == 0 && es->sym == 0)
                es->sym = 3;
        }

        es->sgr = w.sg[k];
        es->sdmg = (w.attack[k] > 0u) ? w.attack[k] : 1u;
        es->duration = (w.del[k] > 0u) ? w.del[k] : 120u;
        es->animate = 0u;
        es->animax = (uint8_t)(w.weapani > 0u ? w.weapani : 1u);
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
            p->armor = (uint8_t)(p->armor - rem);
        else
            p->armor = 1u; /* Keep playable; game-over handled by mission exit */
        sid_play_sfx(SFX_HULL_HIT);
    }
    spawn_explosion(p->x + 6, p->y + 6, 0, 0u);
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_eshots(void)
{
    tyr_player_t *p = &g_player[0];

    tyr_eshot_t *es = g_eshots;
    for (uint8_t s = 0; s < TYR_MAX_ESHOTS; ++s, ++es)
    {
        if (g_eshot_avail[s] == 0u)
            continue;
        es->sxm += es->sxc;
        es->sym += es->syc;
        es->sx  += es->sxm;
        es->sy  += es->sym;

        if (es->sx < -16 || es->sx > PLAY_W + 16 ||
            es->sy < -16 || es->sy > PLAY_H + 16 ||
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

        /* Player hitbox check */
        if (p->is_alive && p->invuln == 0u)
        {
            int16_t dx = es->sx - (p->x + 6);
            int16_t dy = es->sy - (p->y + 7);
            if (dx > -10 && dx < 10 && dy > -10 && dy < 10)
            {
                damage_player(p, es->sdmg);
                g_eshot_avail[s] = 0u;
            }
        }
    }
}

/* --- Player Weapons & Shots --- */

SEC_OVL_PLAY static void fire_weapon_port(tyr_player_t *p, uint8_t port_id,
                                          uint8_t power_lvl, uint8_t mode,
                                          uint8_t *repeat_ctr, uint8_t *multi_pos)
{
    if (port_id == 0u || *repeat_ctr > 0u)
        return;

    tyr_weapon_port_t port;
    tyr_get_weapon_port(port_id, &port);
    uint8_t lvl_idx = (power_lvl >= 1u && power_lvl <= 11u) ? (uint8_t)(power_lvl - 1u) : 0u;
    uint16_t wpn_id = port.op[mode & 1u][lvl_idx];
    if (wpn_id == 0u)
        return;

    tyr_weapon_t w;
    tyr_get_weapon(wpn_id, &w);

    uint8_t drain = (uint8_t)((w.drain > 20u) ? 20u : w.drain);
    if (p->power_level < drain)
        return;
    p->power_level = (uint8_t)(p->power_level - drain);
    *repeat_ctr = w.shotrepeat;
    sid_play_sfx((w.sound > 0u && w.sound <= 29u) ? w.sound : SFX_WEAPON_1);

    uint8_t wmax = w.max;
    if (wmax == 0u) wmax = 1u;
    if (wmax > 8u)  wmax = 8u;
    uint8_t multi = (w.multi > 0u) ? w.multi : 1u;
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

        if (w.sg[k] == 0u)
            continue;

        tyr_pshot_t *sh = &g_pshots[s];
        uint8_t del = w.del[k];
        if (del == 121u) del = 255u;
        g_pshot_avail[s] = (del > 0u) ? del : 40u;
        sh->x  = (int16_t)(p->x + 6 + w.bx[k]);
        sh->y  = (int16_t)(p->y + w.by[k] - 12);
        sh->xm = w.sx[k];
        sh->ym = (w.sy[k] > 100) ? w.sy[k] : (int8_t)(-w.sy[k]);
        sh->xc = w.accelerationx;
        sh->yc = (int8_t)(-w.acceleration);
        sh->complicated = (w.circlesize != 0u) ? 1u : 0u;
        sh->cirx = w.circlesize;
        sh->ciry = w.circlesize;
        sh->devx = 0; sh->dirx = 1;
        sh->devy = 0; sh->diry = -1;
        sh->gr   = w.sg[k];
        sh->ani  = 0u;
        sh->animax = (uint8_t)(w.weapani + 1u);
        sh->dmg  = (w.attack[k] > 0u) ? w.attack[k] : 1u;
        sh->trail = w.trail;
        sh->player_num = 1u;
        sh->aim_enemy = 0u;
    }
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

        if (sh->x < -20 || sh->x > PLAY_W + 20 || sh->y < -20 || sh->y > PLAY_H + 16)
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
                uint8_t link_id = e->linknum;
                uint8_t prev_armor = e->armorleft;
                e->flags |= ENF_DAMAGED;

                if (prev_armor > sh->dmg)
                {
                    e->armorleft = (uint8_t)(prev_armor - sh->dmg);
                    spawn_explosion(sh->x, sh->y, 0, 0u);
                    sid_play_sfx(SFX_ENEMY_HIT);

                    /* Check damage-stage threshold (edlevel -> switch to damaged edgr/edani!) */
                    if ((int16_t)e->armorleft <= (int16_t)e->edlevel &&
                        (((e->flags & ENF_EDAMAGED) == 0u) ^ (e->edani < 0)))
                    {
                        for (uint8_t j = 0; j < TYR_MAX_ENEMIES; ++j)
                        {
                            if (g_enemy_avail[j] == 1u)
                                continue;
                            tyr_enemy_t *ej = &g_enemies[j];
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
                                spawn_explosion(jx, (int16_t)(ej->ey - 6), 0, 1u);
                        }
                    }
                }
                else
                {
                    /* Enemy destroyed — destroy ALL linked parts together (tyrian2.c:1484)! */
                    bool played_big = false;
                    for (uint8_t j = 0; j < TYR_MAX_ENEMIES; ++j)
                    {
                        if (g_enemy_avail[j] == 1u)
                            continue;
                        tyr_enemy_t *ej = &g_enemies[j];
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
                        int16_t drop_ey = ej->ey;
                        int8_t  drop_mo = ej->mapoffset;

                        if (ej->evalue > 0 && ej->evalue < 30000)
                        {
                            g_player[0].score += (uint32_t)ej->evalue;
                            g_player[0].cash  += (uint32_t)ej->evalue;
                        }
                        if (ej->flags & ENF_SPECIAL)
                        {
                            if (ej->flagnum >= 1u && ej->flagnum <= 10u)
                                g_state.global_flags[ej->flagnum - 1u] = (ej->flags & ENF_SETTO) ? 1u : 0u;
                        }

                        g_enemy_avail[j] = 1u;
                        g_state.enemies_killed++;

                        if (jsize == 1u)
                        {
                            spawn_explosion_large(jground != 0u, jexplo, jx, jy);
                            played_big = true;
                        }
                        else
                        {
                            spawn_explosion(jx, jy, 0, 1u);
                        }

                        /* Death-spawn drop (powerup / coin / sub-enemy) */
                        if (jdie > 0u)
                        {
                            g_enemy_avail[j] = make_enemy(j, jdie);
                            g_enemies[j].ex = drop_ex;
                            g_enemies[j].ey = drop_ey;
                            g_enemies[j].mapoffset = drop_mo;
                            g_enemies[j].exc = 0;
                            g_enemies[j].eyc = 1;
                        }
                    }
                    sid_play_sfx(played_big ? SFX_EXPLOSION_9 : SFX_EXPLOSION_4);
                }
                break;
            }
        }
    }
}

/* --- Enemy Update & Drawing (by layer range matching Tyrian z-order) --- */

__attribute__((noinline))
SEC_OVL_PLAY static void step_enemy_axis_accel(int8_t *c, int8_t *cc, int8_t *ccw,
                                               uint8_t ccwmax, int8_t *ccadd, int8_t *rev)
{
    if (*cc == 0)
        return;
    if (--(*ccw) <= 0)
    {
        if (*c != *rev)
        {
            *c += *ccadd;
            *ccw = (int8_t)ccwmax;
        }
        if (*c == *rev)
        {
            *cc    = (int8_t)(-*cc);
            *rev   = (int8_t)(-*rev);
            *ccadd = (int8_t)(-*ccadd);
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_enemies(uint8_t range_start,
                                                 int16_t layer_x_ofs, int8_t bg_dy)
{
    tyr_player_t *p = &g_player[0];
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
        step_enemy_axis_accel(&e->exc, &e->excc, &e->exccw, e->exccwmax, &e->exccadd, &e->exrev);
        step_enemy_axis_accel(&e->eyc, &e->eycc, &e->eyccw, e->eyccwmax, &e->eyccadd, &e->eyrev);

        e->ex += e->exc;
        if (e->fixedmovey != 0)
            e->ey += e->fixedmovey;
        else
            e->ey += (int16_t)(e->eyc + bg_dy);

        /* Off-screen cull (matching tyrian2.c:218-223: ey < -112 preserves d5=-84 rows!) */
        if (e->ex < -80 || e->ex > PLAY_W + 120 || e->ey < -112 || e->ey > PLAY_H + 40)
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

        /* Player collision / pickup collection */
        if (p->is_alive)
        {
            int16_t dx = (int16_t)(sx + 6) - (p->x + 12);
            int16_t dy = (int16_t)(e->ey + 7) - (p->y + 14);
            int16_t hr = e->size ? 18 : 13;
            if (dx > -hr && dx < hr && dy > -hr && dy < hr)
            {
                if (e->flags & ENF_SCOREITEM)
                {
                    /* Pickup collected! */
                    g_enemy_avail[i] = 1u;
                    if (e->evalue > 0)
                    {
                        p->cash  += (uint32_t)e->evalue;
                        p->score += (uint32_t)e->evalue;
                        sid_play_sfx(SFX_ITEM);
                    }
                    else if (p->front_power < 11u)
                    {
                        p->front_power++;
                        sid_play_sfx(SFX_POWERUP);
                    }
                }
                else if (e->armorleft != 255u && (e->flags & ENF_GROUND) == 0u)
                {
                    damage_player(p, 2u);
                }
            }
        }
    }
}

/* --- HUD Rendering (Layer 1 TILE8 incremental updates) --- */

SEC_OVL_PLAY static void update_hud(void)
{
    const tyr_player_t *p = &g_player[0];

    if (p->shield != hud_last_shield)
    {
        hud_last_shield = p->shield;
        hud_draw_vbar(270u, 194u, p->shield, p->shield_max, 144u);
    }
    if (p->armor != hud_last_armor)
    {
        hud_last_armor = p->armor;
        hud_draw_vbar(307u, 194u, p->armor, p->armor_max, 224u);
    }
    if (p->power_level != hud_last_power)
    {
        uint8_t h = (p->power_level <= 90u) ? p->power_level : 90u;
        hud_update_power(h, hud_last_power);
        hud_last_power = h;
    }
    if (g_state.boss_link != 0u && g_state.boss_cur_hp != hud_last_boss)
    {
        hud_last_boss = g_state.boss_cur_hp;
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

/* --- Main Mission Loop --- */

SEC_OVL_PLAY_ENTRY uint8_t ovl_play_mission(void)
{
    map_cached_row[0] = 0xFFFFu;
    map_cached_row[1] = 0xFFFFu;
    map_cached_row[2] = 0xFFFFu;
    hud_last_shield = 0xFFu;
    hud_last_armor  = 0xFFu;
    hud_last_power  = 0xFFu;
    hud_last_boss   = 0xFFu;
    top_enemy_over  = 0u;
    sky_enemy_over_all = 0u;
    memset(rep_explosions, 0, sizeof(rep_explosions));

    init_stars();
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;

    /* Rear mode indicator LED */
    hud_fill_rect(285u, 44u, 8u, 4u, 236u);

    uint16_t frame = 0u;
    bool     player_took_control = false;

    while (!g_state.really_end_level)
    {
        /* 1. Execute scheduled level events at current scroll location */
        process_events();

        /* 2. Input & Player Movement (Port 2 Joystick + Keyboard, with attract autopilot) */
        tyr_player_t *p = &g_player[0];
        p->last_x = p->x;
        p->last_y = p->y;

        uint8_t joy = joy_read(2u);
        key_poll();
        if (key_runstop())
            return 0u; /* Return to menu/shop */
        bool k_fire = key_space() || key_return();
        if (joy != 0u || k_fire)
            player_took_control = true;

        int8_t dx = 0, dy = 0;
        bool firing = false;

        if (player_took_control)
        {
            if (joy & JOY_LEFT)  dx = -4;
            if (joy & JOY_RIGHT) dx =  4;
            if (joy & JOY_UP)    dy = -4;
            if (joy & JOY_DOWN)  dy =  4;
            firing = ((joy & JOY_FIRE) != 0u) || k_fire;
        }
        else
        {
            /* Gentle showcase autopilot until the player touches joystick/keyboard */
            int16_t target_x = (int16_t)(120 + (tyr_sin8((uint8_t)(frame * 2u)) >> 1));
            if (p->x < target_x - 2) dx = 2;
            else if (p->x > target_x + 2) dx = -2;
            firing = true;
        }

        step_player_ship(p, dx, dy);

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

        /* Fire weapons (Player 1 + optional Player 2 on Joystick Port 1) */
        if (firing)
        {
            fire_weapon_port(p, p->front_port, p->front_power, 0u,
                             &p->front_repeat, &p->front_multipos);
            if (p->rear_port)
                fire_weapon_port(p, p->rear_port, p->rear_power, p->rear_mode,
                                 &p->rear_repeat, &p->rear_multipos);
        }

        if (g_state.two_player && g_player[1].is_alive)
        {
            tyr_player_t *p2 = &g_player[1];
            uint8_t j2 = joy_read(1u);
            int8_t dx2 = 0, dy2 = 0;
            if (j2 & JOY_LEFT)  dx2 = -4;
            if (j2 & JOY_RIGHT) dx2 =  4;
            if (j2 & JOY_UP)    dy2 = -4;
            if (j2 & JOY_DOWN)  dy2 =  4;
            step_player_ship(p2, dx2, dy2);
            if (j2 & JOY_FIRE)
                fire_weapon_port(p2, p2->front_port, p2->front_power, 0u,
                                 &p2->front_repeat, &p2->front_multipos);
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
            g_state.back_pos += m1;
            if (g_state.back_pos >= 28u)
            {
                g_state.back_pos -= 28u;
                g_state.map_y = (g_state.map_y > 0u) ? (uint16_t)(g_state.map_y - 1u) : 299u;
            }
        }
        else if (g_state.force_events && m1 == 0u)
        {
            g_state.cur_loc++;
        }

        if (--g_state.map2_delay == 0u)
        {
            g_state.map2_delay = g_state.map2_delay_max;
            g_state.back_pos2 += m2;
            if (g_state.back_pos2 >= 28u)
            {
                g_state.back_pos2 -= 28u;
                g_state.map_y2 = (g_state.map_y2 > 0u) ? (uint16_t)(g_state.map_y2 - 1u) : 599u;
            }
        }

        g_state.back_pos3 += m3;
        if (g_state.back_pos3 >= 28u)
        {
            g_state.back_pos3 -= 28u;
            g_state.map_y3 = (g_state.map_y3 > 0u) ? (uint16_t)(g_state.map_y3 - 1u) : 599u;
        }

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

        /* Player 1 (+ optional Player 2) ships */
        for (uint8_t pi = 0; pi < (g_state.two_player ? 2u : 1u); ++pi)
        {
            tyr_player_t *pl = &g_player[pi];
            if (pl->is_alive && ((pl->invuln & 2u) == 0u))
            {
                int16_t bank_ofs = (pl->x_vel < -1) ? -2 : ((pl->x_vel > 1) ? 2 : 0);
                uint16_t sgr = (uint16_t)((int16_t)pl->ship_gr + bank_ofs);
                blit_sprite2x2_bank(pl->x, pl->y, &g_state.bank_ships, sgr);
            }
        }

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

        /* 5. Flush Final DMA List, Update HUD in Parallel, Sync VBlank, Tear-Free Flip */
        blit_flush();
        update_hud();
        blit_end_frame_finish();

        if (g_state.end_level)
        {
            if (++g_state.level_end_timer >= 60u)
                g_state.really_end_level = 1u;
        }

        frame++;
        sys_wait_tyrian_tick();
        blit_flip_front();
    }

    return 1u; /* Level completed */
}
