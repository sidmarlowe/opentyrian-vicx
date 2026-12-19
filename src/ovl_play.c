/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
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
/* Starfield (up to 32 stars in space levels) */
#define STAR_COUNT 32u
__attribute__((section(".staging"))) static uint8_t star_x[STAR_COUNT];
__attribute__((section(".staging"))) static uint8_t star_y[STAR_COUNT];

/* Compact pure-8-bit SoA list of on-screen shootable enemies for O(P*active) shot collision */
#define TYR_TGT_MAX 48u
__attribute__((section(".staging"))) static uint8_t tgt_idx[TYR_TGT_MAX];  /* bit 7 = size, 0..6 = slot */
__attribute__((section(".staging"))) static uint8_t tgt_ey_b[TYR_TGT_MAX]; /* ey + 20 */
__attribute__((section(".staging"))) static uint8_t tgt_sx_h[TYR_TGT_MAX]; /* (sx + 24) >> 1 */
static uint8_t tgt_count;

/* Per-layer horizontal parallax offsets (matching OpenTyrian mapXOfs / mapX2Ofs / mapX3Ofs) */
static uint8_t map_x1_ofs;
static uint8_t map_x2_ofs;
static uint8_t map_x3_ofs;

/* All zero-initialized per-mission flags & visual FX state (single memset on entry) */
static struct {
    uint8_t  sk_angle;
    uint8_t  prev_f1;
    uint8_t  prev_f8;
    uint8_t  prev_p;
    uint8_t  spec_multipos;
    uint8_t  end_song_played;
    uint8_t  top_enemy_over;
    uint8_t  sk_hud_dirty;
    uint8_t  sky_enemy_over_all;
    uint8_t  cur_m1_step;
    uint8_t  cur_m3_step;
    uint8_t  bg2_opaque_all;
    uint8_t  ready_to_end;
    uint8_t  enemies_on_screen;
    uint16_t super_jump_loc;
    uint16_t level_timer_ticks;
    uint16_t level_timer_jump;
    uint8_t  radio_timer;
    uint8_t  random_explosions;
    uint8_t  smoothie_mask;
    uint8_t  filter_active;
    uint8_t  filter_fade;
    uint8_t  filter_fade_start;
    int8_t   filter_chg;
    uint8_t  fx_tick;
    uint8_t  damage_rate;
    uint8_t  bg3_x1;
    uint8_t  bg3_x1b;
} fx;
static int8_t filter_hue;
static int8_t filter_hue_new;
static int8_t filter_bright;
static int8_t pal_last_hue;
static int8_t pal_last_bright;

static char radio_buf[20];

/* Repeating chain explosions for large enemies & bosses */
#define MAX_REP_EXPLOSIONS 8u
typedef struct {
    int16_t x, y;
    uint8_t ttl;
    uint8_t delay;
    uint8_t big;
} rep_explosion_t;
__attribute__((section(".staging"))) static rep_explosion_t rep_explosions[MAX_REP_EXPLOSIONS];

/* Static scratch structs (avoids soft-stack frame copies & indirect ptr loads on 6502) */
static union {
    tyr_enemy_def_t   edef;
    tyr_weapon_port_t port;
    tyr_special_t     spec;
    tyr_option_t      opt;
} tmp_u;
static tyr_weapon_t tmp_wpn;
static tyr_event_t  cur_ev;
static union {
    tyr_enemy_t     e;
    tyr_pshot_t     sh;
    tyr_eshot_t     es;
    tyr_explosion_t ex;
} tmp_ent;
#define tmp_e  (tmp_ent.e)
#define tmp_sh (tmp_ent.sh)
#define tmp_es (tmp_ent.es)
#define tmp_ex (tmp_ent.ex)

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

    uint8_t mask = (layer == 0u) ? 1u : 0u;
    const uint8_t *fl = (layer == 1u) ? g_bg2_opaque : g_bg3_opaque;
    uint8_t total = (layer == 2u) ? 120u : 112u;
    for (uint8_t i = 0; i < total; ++i)
    {
        uint8_t s = dst[i];
        if (s >= 72u)
        {
            if (layer == 0u)
            {
                map_cached_row[0] = 0xFFFFu;
                dst[i] = 0u;
            }
        }
        else if (layer != 0u)
        {
            mask |= fl[s];
        }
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
        x_ofs = (int16_t)((int16_t)map_x2_ofs - 72);
        y_ofs = (int16_t)g_state.back_pos2;
        if (g_state.bg2_over != 2u)
        {
            if (g_state.bg3_over <= 2u && (strip_flags[2] & 2u) != 0u)
            {
                check3 = true;
                setup_occ(1u, (int8_t)(map_x2_ofs - map_x3_ofs + 24),
                          (int8_t)g_state.back_pos2 - (int8_t)g_state.back_pos3);
            }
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

            if (layer == 0u || (layer == 1u && fx.bg2_opaque_all))
                blit_tile24x28_opaque(px, py, addr & 0x00FFFFFFUL);
            else
                blit_tile24x28_masked(px, py, addr);
        }
    }
}

/* --- Explosions (authentic OpenTyrian varz.c explosion_data & unified 2x2 slots) --- */

static const uint8_t exp_spr[4] = { 144u, 120u, 190u, 1u };

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_explosion(int16_t x, int16_t y, uint8_t type)
{
    if ((uint16_t)(y + 28) >= 221u)
        return;
    tyr_explosion_t *ex = g_explosions;
    uint8_t i = 0u;
    for (; i < TYR_MAX_EXPLOSIONS; ++i, ++ex)
    {
        if (ex->ttl == 0u)
            break;
    }
    if (i == TYR_MAX_EXPLOSIONS)
        ex = g_explosions;
    tmp_ex.x       = x;
    tmp_ex.y       = y;
    tmp_ex.sprite  = exp_spr[type];
    tmp_ex.ttl     = (type == 0u) ? 7u : 12u;
    tmp_ex.delta_y = 0;
    tmp_ex.flags   = (type >= 2u) ? (uint8_t)(type - 1u) : 0u;
    *ex = tmp_ex;
}

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_explosion_large(bool ground, uint8_t explo_num, int16_t x, int16_t y)
{
    if (y < -14)
        return;
    /* Single unified 2x2 explosion slot at top-left (x-6, y-14) so all 4 quadrants
     * always spawn, clip, and expire together. */
    spawn_explosion((int16_t)(x - 6), (int16_t)(y - 14), ground ? 2u : 3u);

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
SEC_OVL_PLAY static bool link_group_match(uint8_t lj, uint8_t link_id, bool exact_ok)
{
    if (link_id == 0u || link_id == 255u)
        return false;
    if (exact_ok && (lj == link_id || (link_id >= 100u && (uint8_t)(link_id - 100u) == lj)))
        return true;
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
        uint16_t r = tyr_rand16();
        int16_t rx = (int16_t)(re->x + (int8_t)(r & 31u) - 16);
        int16_t ry = (int16_t)(re->y + (int8_t)((r >> 8) & 31u) - 24);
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

        uint16_t sp = (uint16_t)(ex->sprite + 1u);
        if (ex->flags == 0u)
            blit_sprite2(ex->x, ex->y, asset_get_spr2_addr(&g_state.bank_explosions, sp));
        else
            blit_sprite2x2_step(ex->x, ex->y, &g_state.bank_explosions, sp,
                                (ex->flags == 1u) ? -38 : 38);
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

SEC_OVL_PLAY static uint8_t make_enemy(uint16_t edat_id)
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
    tmp_e.explonum   = (uint8_t)(tmp_u.edef.explosiontype >> 1);
    /* OpenTyrian mainint.c:4781: (explosiontype & 1) == 0 means FLYING enemy (collides with player);
     * (explosiontype & 1) != 0 means GROUND enemy (player flies safely over it). */
    tmp_e.flags      = ((tmp_u.edef.explosiontype & 1u) != 0u) ? ENF_GROUND : 0u;
    if (tmp_u.edef.dani < 0)
        tmp_e.flags |= ENF_EDAMAGED;

    #pragma clang loop unroll(disable)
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
    return ret;
}

__attribute__((noinline))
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
            g_enemy_avail[i] = make_enemy(etype);

            if (cur_ev.eventdat2 != -99)
            {
                bool bg3 = (range_start == 50u && !fx.bg3_x1);
                int16_t mx = bg3 ? (int16_t)g_state.lvl.map_x3 : (int16_t)(g_state.lvl.map_x - 1u);
                int16_t ox = (int16_t)(mx * 24 + (bg3 ? 42 : ((range_start != 0u) ? 12 : 0)));
                tmp_e.ex = (int16_t)(cur_ev.eventdat2 - ox);
                tmp_e.ey = -28;
                if (range_start == 50u && fx.bg3_x1b)
                {
                    tmp_e.ex -= 6;
                    tmp_e.ey += 4;
                }
                if (range_start != 0u && g_state.cur_loc > cur_ev.eventtime)
                    tmp_e.ey += (int16_t)(g_state.cur_loc - cur_ev.eventtime);
            }

            if (g_state.small_enemy_adjust && tmp_e.size == 0u)
            {
                tmp_e.ex -= 10;
                tmp_e.ey -= 7;
            }

            tmp_e.ey        += cur_ev.eventdat5;
            tmp_e.eyc       += cur_ev.eventdat3;
            tmp_e.linknum    = cur_ev.eventdat4;
            tmp_e.fixedmovey = cur_ev.eventdat6;
            g_enemies[i] = tmp_e;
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
SEC_OVL_PLAY static void event_jump(uint16_t target)
{
    if (target == 65535u)
    {
        g_state.cur_loc = g_state.return_loc;
    }
    else
    {
        g_state.return_loc = (uint16_t)(g_state.cur_loc + 1u);
        g_state.cur_loc = target;
    }
    g_state.event_loc = 0u;
    while (g_state.event_loc < g_state.lvl.max_event &&
           tyr_get_event(g_state.event_loc)->eventtime < g_state.cur_loc)
        g_state.event_loc++;
}

__attribute__((noinline))
SEC_OVL_PLAY static bool has_enemy_link(uint8_t link)
{
    const tyr_enemy_t *e = g_enemies;
    for (uint8_t i = 0; i < TYR_MAX_ENEMIES; ++i, ++e)
    {
        if (g_enemy_avail[i] != 0u)
            continue;
        if (link == 0u)
        {
            if (e->linknum >= 1u && e->linknum <= 19u)
                return true;
        }
        else if (e->linknum == link)
        {
            return true;
        }
    }
    return false;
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
    else if (et == 20u || et == 25u || et == 27u || et == 47u || et == 55u)
    {
        all = (match_link == 0u);
    }
    else if (et == 39u)
    {
        match_link = (uint8_t)cur_ev.eventdat;
    }
    else if (et == 79u)
    {
        match_link = (uint8_t)cur_ev.eventdat;
        g_state.boss_link = match_link;
        g_state.boss_max_hp = 0u;
        sid_play_sfx(SFX_WARNING);
    }

    int16_t d1 = cur_ev.eventdat;
    int16_t d2 = cur_ev.eventdat2;
    int8_t  d3 = cur_ev.eventdat3;
    int8_t  d5 = cur_ev.eventdat5;
    int8_t  d6 = cur_ev.eventdat6;
    bool d1_ok = (d1 != -99);
    bool d2_ok = (d2 != -99);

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
            if (d1_ok) e->exc = (int8_t)d1;
            if (d2_ok) e->eyc = (int8_t)d2;
            if (d6 == -99) e->fixedmovey = 0;
            else if (d6 != 0) e->fixedmovey = d6;
            if (d5 > 0) e->enemycycle = (uint8_t)d5;
            break;
        case 20:
            if (d1_ok) set_enemy_accel((int8_t)d1, &e->excc);
            if (d2_ok) set_enemy_accel((int8_t)d2, &e->eycc);
            if (d5 > 0) e->enemycycle = (uint8_t)d5;
            if (d6 > 0)
            {
                e->ani       = (uint8_t)d6;
                e->animin    = (uint8_t)d5;
                e->animax    = 0u;
                e->aniactive = 1u;
            }
            break;
        case 24:
            e->aniactive = 1u;
            e->aniwhenfire = 0u;
            if (d2 > 0)
            {
                e->enemycycle = (uint8_t)d2;
                e->animin     = (uint8_t)d2;
            }
            if (d1 > 0) e->ani = (uint8_t)d1;
            break;
        case 25:
        case 47:
            e->armorleft = (uint8_t)d1;
            break;
        case 27:
            if (d1_ok) e->exrev = (int8_t)d1;
            if (d2_ok) e->eyrev = (int8_t)d2;
            break;
        case 31:
            e->freq[0] = (uint8_t)d1;
            e->freq[1] = (uint8_t)d2;
            e->freq[2] = (uint8_t)d3;
            e->eshotwait[0] = e->eshotwait[1] = e->eshotwait[2] = 1u;
            break;
        case 45:
            if (g_state.game_mode == GMODE_STORY)
                break;
            /* fall through */
        case 33:
            e->enemydie = (uint16_t)d1;
            break;
        case 39:
            e->linknum = (uint8_t)d2;
            break;
        case 55:
            if (d1_ok) e->xaccel = (uint8_t)d1;
            if (d2_ok) e->yaccel = (uint8_t)d2;
            break;
        case 60:
            e->flags  |= ENF_SPECIAL;
            e->flagnum = (uint8_t)d1;
            if (d2 == 1) e->flags |= ENF_SETTO;
            else         e->flags &= (uint8_t)(~ENF_SETTO);
            break;
        case 79:
            if (g_enemy_avail[i] == 0u && e->armorleft > g_state.boss_max_hp)
                g_state.boss_max_hp = e->armorleft;
            break;
        }
    }
}

static const uint8_t rng4[4] = { 25u, 0u, 50u, 75u };

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_custom_enemy(void)
{
    uint16_t cgr   = (uint16_t)cur_ev.eventdat;
    uint8_t  cbank = (uint8_t)cur_ev.eventdat3;
    uint8_t  carm  = (uint8_t)cur_ev.eventdat6;
    cur_ev.eventdat = 0; cur_ev.eventdat3 = 0; cur_ev.eventdat6 = 0;
    int8_t idx = spawn_event_enemy(rng4[cur_ev.eventtype - 49u]);
    if (idx >= 0)
    {
        tyr_enemy_t *ce = &g_enemies[idx];
        ce->cur_gr       = cgr;
        ce->cached_cycle = 1u;
        ce->bank_slot    = resolve_enemy_bank_slot(cbank);
        if (carm > 0u)
        {
            ce->armorleft      = carm;
            g_enemy_avail[idx] = 0u;
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void show_radio(uint8_t id, uint8_t dur, uint8_t sfx)
{
    fx.radio_timer = dur;
    reu_read(radio_buf, TYR_RADIO_XRAM + ((uint16_t)(id - 1u) << 5), 20u);
    if (sfx != 0u)
        sid_play_sfx(sfx);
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
            tyr_set_enemy_bank(0u, (uint8_t)cur_ev.eventdat);
            tyr_set_enemy_bank(1u, (uint8_t)cur_ev.eventdat2);
            tyr_set_enemy_bank(2u, (uint8_t)cur_ev.eventdat3);
            tyr_set_enemy_bank(3u, cur_ev.eventdat4);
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
            uint8_t r6  = (uint8_t)(cur_ev.eventdat6 - 1);
            uint8_t rng = (r6 < 4u) ? rng4[r6] : 25u;
            cur_ev.eventdat6 = 0;
            #pragma clang loop unroll(disable)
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

        case 16: /* In-level Radio / Warning Banner */
            if (cur_ev.eventdat >= 1 && cur_ev.eventdat <= 9)
                show_radio((uint8_t)cur_ev.eventdat, 90u,
                           (cur_ev.eventdat == 2 || cur_ev.eventdat == 6 || cur_ev.eventdat == 8)
                           ? SFX_WARNING : SFX_SELECT);
            break;

        case 17: /* Ground Enemy on Bottom */
        case 18: /* Sky Enemy on Bottom */
        case 23: /* Top Enemy on Bottom */
        case 32: /* Top Enemy on Bottom */
        case 56: /* Ground2 Enemy on Bottom */
        {
            uint8_t rng = (cur_ev.eventtype == 17u) ? 25u :
                          ((cur_ev.eventtype == 32u || cur_ev.eventtype == 23u) ? 50u :
                          ((cur_ev.eventtype == 56u) ? 75u : 0u));
            int8_t idx = spawn_event_enemy(rng);
            if (idx >= 0)
                g_enemies[idx].ey = (cur_ev.eventtype == 32u || cur_ev.eventtype == 56u)
                    ? 190 : (int16_t)(180 + cur_ev.eventdat5);
            break;
        }

        case 19: case 20: case 24: case 25: case 27:
        case 31: case 33: case 39: case 45: case 47:
        case 55: case 60: case 79:
            apply_enemy_event();
            break;

        case 21: g_state.bg3_over = 1u; break;
        case 22: g_state.bg3_over = 0u; break;
        case 26: g_state.small_enemy_adjust = (uint8_t)cur_ev.eventdat; break;
        case 28: fx.top_enemy_over = 0u; break;
        case 29: fx.top_enemy_over = 1u; break;

        case 34: /* Music fade/stop before boss */
            sid_stop_song();
            break;

        case 35: /* Play new song (boss theme, etc.) */
            if (cur_ev.eventdat > 0)
                sid_play_song((uint8_t)(cur_ev.eventdat - 1));
            break;

        case 36: fx.ready_to_end = 1u; break;

        case 38: /* Jump to curLoc */
        case 54:
            event_jump((uint16_t)cur_ev.eventdat);
            break;

        case 41: /* Clear enemies */
            memset(g_enemy_avail, 1, (cur_ev.eventdat == 0) ? sizeof(g_enemy_avail) : 25u);
            break;

        case 42: g_state.bg3_over = 2u; break;
        case 43: g_state.bg2_over = (uint8_t)cur_ev.eventdat; break;

        case 44: /* Hardware VIC-X Palette Filter / Hue Fade / Lightning Flash */
            fx.filter_active     = (cur_ev.eventdat > 0) ? 1u : 0u;
            fx.filter_fade       = (cur_ev.eventdat == 2) ? 1u : 0u;
            filter_hue           = (int8_t)cur_ev.eventdat2;
            filter_bright        = (int8_t)cur_ev.eventdat3;
            filter_hue_new       = (int8_t)cur_ev.eventdat4;
            fx.filter_chg        = cur_ev.eventdat5;
            fx.filter_fade_start = (cur_ev.eventdat6 == 0) ? 1u : 0u;
            break;

        case 46: /* Change difficulty / collision damageRate (tyrian2.c:4722) */
            if (cur_ev.eventdat3 > 0)
                fx.damage_rate = (uint8_t)cur_ev.eventdat3;
            break;

        case 48: fx.bg2_opaque_all = 1u; break;

        case 49: case 50: case 51: case 52: /* Custom-graphic enemy/hazard spawns (Ep 2-4) */
            spawn_custom_enemy();
            break;

        case 53: g_state.force_events = (cur_ev.eventdat != 99) ? 1u : 0u; break;
        case 57: fx.super_jump_loc = (uint16_t)cur_ev.eventdat; break;

        case 61: /* Conditional Flag Event Skip */
            if (cur_ev.eventdat >= 1 && cur_ev.eventdat <= 10 &&
                g_state.global_flags[cur_ev.eventdat - 1] == (uint8_t)cur_ev.eventdat2)
                g_state.event_loc += (uint16_t)cur_ev.eventdat3;
            break;

        case 62: /* Play sound effect */
            if (cur_ev.eventdat > 0 && cur_ev.eventdat <= 29)
                sid_play_sfx((uint8_t)cur_ev.eventdat);
            break;

        case 63: /* Skip events if not 2P/Arcade */
            if (!g_state.two_player && g_state.game_mode == GMODE_STORY)
                g_state.event_loc += (uint16_t)cur_ev.eventdat;
            break;

        case 64: /* Smoothies / Weather & Environment Tints */
            if (cur_ev.eventdat >= 1 && cur_ev.eventdat <= 6)
            {
                uint8_t bit = (uint8_t)(1u << (uint8_t)(cur_ev.eventdat - 1));
                if (cur_ev.eventdat2 != 0) fx.smoothie_mask |= bit;
                else                       fx.smoothie_mask &= (uint8_t)(~bit);
            }
            break;

        case 65: /* Background 3 & Top Enemies use BG1 X-offset (tyrian2.c:4852) */
            fx.bg3_x1 = (cur_ev.eventdat == 0) ? 1u : 0u;
            break;

        case 66: /* Skip events if difficulty <= eventdat */
            if (g_state.difficulty <= (uint8_t)cur_ev.eventdat)
                g_state.event_loc += (uint16_t)cur_ev.eventdat2;
            break;

        case 67: /* Level countdown timer */
            fx.level_timer_ticks = (cur_ev.eventdat == 1) ? (uint16_t)((uint16_t)cur_ev.eventdat3 * 35u) : 0u;
            fx.level_timer_jump  = (uint16_t)cur_ev.eventdat2;
            break;

        case 68: /* Random screen explosions */
            fx.random_explosions = (cur_ev.eventdat == 1) ? 1u : 0u;
            break;

        case 69: /* Grant invulnerability ticks */
            g_player[0].invuln = (uint8_t)cur_ev.eventdat;
            g_player[1].invuln = (uint8_t)cur_ev.eventdat;
            break;

        case 70: /* Conditional jump if target enemies cleared */
        {
            bool alive = (cur_ev.eventdat2 == 0)
                ? has_enemy_link(0u)
                : (has_enemy_link((uint8_t)cur_ev.eventdat2) ||
                   (cur_ev.eventdat3 != 0 && has_enemy_link((uint8_t)cur_ev.eventdat3)) ||
                   (cur_ev.eventdat4 != 0u && has_enemy_link(cur_ev.eventdat4)));
            if (!alive)
                event_jump((uint16_t)cur_ev.eventdat);
            break;
        }

        case 72: /* Background 3 Top Enemies fine offset (tyrian2.c:4900) */
            fx.bg3_x1b = (cur_ev.eventdat == 1) ? 1u : 0u;
            break;

        case 73: fx.sky_enemy_over_all = (cur_ev.eventdat == 1) ? 1u : 0u; break;

        case 80: /* Skip events if in 2P mode */
            if (g_state.two_player)
                g_state.event_loc = (uint16_t)(g_state.event_loc + cur_ev.eventdat);
            break;

        case 82: /* Grant Special Weapon */
            if (cur_ev.eventdat > 0)
            {
                g_player[0].special_id = (uint8_t)cur_ev.eventdat;
                show_radio(12u, 70u, SFX_POWERUP);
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

__attribute__((noinline))
SEC_OVL_PLAY static uint8_t uabs16_shr1(int16_t v)
{
    if (v < 0) v = -v;
    return (uint8_t)((uint16_t)v >> 1);
}

__attribute__((noinline))
SEC_OVL_PLAY static void aim_enemy_shot(uint8_t aim)
{
    if (g_state.difficulty > 2u)
        aim = (uint8_t)(aim + (uint8_t)(g_state.difficulty - 2u));
    int16_t dx = (int16_t)((g_player[0].x + 6) - tmp_es.sx);
    int16_t dy = (int16_t)((g_player[0].y + 6) - tmp_es.sy);
    uint8_t ax = uabs16_shr1(dx);
    uint8_t ay = uabs16_shr1(dy);
    bool x_maj = (ax >= ay);
    uint8_t maj = x_maj ? ax : ay;
    uint8_t min = x_maj ? ay : ax;
    while (maj > 24u) { maj >>= 1; min >>= 1; }
    if (maj == 0u) maj = 1u;
    uint8_t num = (uint8_t)(maj >> 1);
    for (uint8_t k = aim; k != 0u; --k)
        num = (uint8_t)(num + min);
    uint8_t q = 0u;
    while (num >= maj) { num = (uint8_t)(num - maj); q++; }
    int8_t vx = (int8_t)(x_maj ? aim : q);
    int8_t vy = (int8_t)(x_maj ? q   : aim);
    tmp_es.sxm = (dx < 0) ? (int8_t)(-vx) : vx;
    tmp_es.sym = (dy < 0) ? (int8_t)(-vy) : vy;
}

__attribute__((noinline))
SEC_OVL_PLAY static void handle_magnet(int16_t x, int16_t y, uint8_t tid)
{
    int16_t dx  = (int16_t)(g_player[0].x - x);
    uint8_t adx = uabs16_shr1(dx);
    uint8_t ady = uabs16_shr1((int16_t)(g_player[0].y - y));
    int8_t push = 0;
    if (tid == 253u || tid == 254u) /* Left/Right ShortRange Magnet */
    {
        if (adx < 18u && ady < 14u)
            push = (tid == 253u) ? 2 : -2;
    }
    else if (tid == 251u || g_state.difficulty > 1u) /* 251: Suck-O-Magnet, 255: RePulse */
    {
        if ((uint8_t)(adx + ady) < ((tid == 251u) ? 100u : 40u))
            push = ((tid == 251u) == (dx > 0)) ? -2 : 2;
    }
    g_player[0].x_vel = (int8_t)(g_player[0].x_vel + push);
}

__attribute__((noinline))
SEC_OVL_PLAY static void spawn_enemy_shot(int16_t x, int16_t y, uint8_t weapon_id)
{
    if (weapon_id == 0u)
        return;
    if (weapon_id >= 251u)
    {
        if (weapon_id == 252u)
        {
            if (y > 20)
                spawn_explosion((int16_t)(x - 8), (int16_t)(y - 28), 0u);
        }
        else
        {
            handle_magnet(x, y, weapon_id);
        }
        return;
    }

    tyr_get_weapon(weapon_id, &tmp_wpn);

    uint8_t count = tmp_wpn.multi ? tmp_wpn.multi : 1u;
    if (count > 6u) count = 6u; /* allows full 5-mortar bursts (wid=144) */

    for (uint8_t k = 0; k < count; ++k)
    {
        uint8_t s = find_zero_slot(g_eshot_avail, TYR_MAX_ESHOTS);
        if (s >= TYR_MAX_ESHOTS)
            break;
        g_eshot_avail[s] = 1u;
        tmp_es.sx  = (int16_t)(x + tmp_wpn.bx[k]);
        tmp_es.sy  = (int16_t)(y + tmp_wpn.by[k]);
        tmp_es.sxm = tmp_wpn.sx[k];
        tmp_es.sym = tmp_wpn.sy[k];
        tmp_es.sxc = tmp_wpn.accelerationx;
        tmp_es.syc = tmp_wpn.acceleration;

        if (tmp_wpn.aim > 0u && g_player[0].is_alive)
            aim_enemy_shot(tmp_wpn.aim);

        tmp_es.sgr      = tmp_wpn.sg[k];
        tmp_es.sdmg     = (tmp_wpn.attack[k] > 0u) ? tmp_wpn.attack[k] : 1u;
        tmp_es.duration = (tmp_wpn.del[k] > 0u) ? tmp_wpn.del[k] : 120u;
        tmp_es.animate  = 0u;
        tmp_es.animax   = (uint8_t)(tmp_wpn.weapani > 0u ? tmp_wpn.weapani : 1u);
        g_eshots[s] = tmp_es;
    }
}

SEC_OVL_PLAY static void damage_player(tyr_player_t *p, uint8_t dmg)
{
    if (!p->is_alive || p->invuln > 0u)
        return;

    if (p->shield >= dmg)
    {
        p->shield = (uint8_t)(p->shield - dmg);
        p->shield_flash = 6u;
        sid_play_sfx(SFX_SHIELD_HIT);
    }
    else
    {
        if (p->shield > 0u)
            p->shield_flash = 6u;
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

        uint8_t del = tmp_wpn.del[k];
        if (del == 121u) del = 255u;
        g_pshot_avail[s] = (del > 0u) ? del : 40u;
        tmp_sh.x  = (int16_t)(fire_sx + tmp_wpn.bx[k]);
        tmp_sh.y  = (int16_t)(fire_sy + tmp_wpn.by[k]);
        tmp_sh.xm = tmp_wpn.sx[k];
        tmp_sh.ym = (tmp_wpn.sy[k] > 100) ? tmp_wpn.sy[k] : (int8_t)(-tmp_wpn.sy[k]);
        tmp_sh.xc = tmp_wpn.accelerationx;
        tmp_sh.yc = (int8_t)(-tmp_wpn.acceleration);
        tmp_sh.complicated = (tmp_wpn.circlesize != 0u) ? 1u : 0u;
        tmp_sh.cirx = tmp_wpn.circlesize;
        tmp_sh.ciry = tmp_wpn.circlesize;
        tmp_sh.devx = 0; tmp_sh.dirx = 1;
        tmp_sh.devy = 0; tmp_sh.diry = -1;
        tmp_sh.gr   = tmp_wpn.sg[k];
        tmp_sh.ani  = 0u;
        tmp_sh.animax = (uint8_t)(tmp_wpn.weapani + 1u);
        tmp_sh.dmg  = (tmp_wpn.attack[k] > 0u) ? tmp_wpn.attack[k] : 1u;
        tmp_sh.trail = tmp_wpn.trail;
        g_pshots[s] = tmp_sh;
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void fire_weapon_port(tyr_player_t *p, bool is_rear)
{
    uint8_t port_id, power_lvl, mode;
    uint8_t *repeat, *multi_pos;
    if (is_rear)
    {
        port_id = p->rear_port; power_lvl = p->rear_power; mode = p->rear_mode;
        repeat = &p->rear_repeat; multi_pos = &p->rear_multipos;
    }
    else
    {
        port_id = p->front_port; power_lvl = p->front_power; mode = 0u;
        repeat = &p->front_repeat; multi_pos = &p->front_multipos;
    }
    if (port_id == 0u || *repeat > 0u)
        return;

    tyr_get_weapon_port(port_id, &tmp_u.port);
    uint8_t lvl_idx = (power_lvl >= 1u && power_lvl <= 11u) ? (uint8_t)(power_lvl - 1u) : 0u;
    fire_sx = (int16_t)(p->x + 6);
    fire_sy = (int16_t)(p->y - 12);
    fire_weapon_id(p, tmp_u.port.op[mode & 1u][lvl_idx], repeat, multi_pos);
}

__attribute__((noinline))
SEC_OVL_PLAY static bool explode_enemy_part(const tyr_enemy_t *ej, uint8_t explo_num, int8_t small_dy)
{
    int16_t jx = (int16_t)(ej->ex + ej->mapoffset - 24);
    if (ej->size == 1u)
    {
        spawn_explosion_large((ej->flags & ENF_GROUND) != 0u, explo_num, jx, ej->ey);
        return true;
    }
    spawn_explosion(jx, (int16_t)(ej->ey + small_dy), 1u);
    return false;
}

__attribute__((noinline))
SEC_OVL_PLAY static void add_cash_score(uint16_t v)
{
    g_player[0].cash  += v;
    g_player[0].score += v;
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
                if (j != i &&
                    !link_group_match(lj, link_id, ej->edlevel > 0))
                    continue;

                ej->flags ^= ENF_EDAMAGED;
                ej->animax = 0u;
                if (ej->edani != 0)
                {
                    ej->ani        = (uint8_t)((ej->edani < 0) ? -ej->edani : ej->edani);
                    ej->aniactive  = 1u;
                    ej->animin     = (uint8_t)ej->edgr;
                    ej->enemycycle = (ej->animin > 0u) ? (uint8_t)(ej->animin - 1u) : 0u;
                }
                else if (ej->edgr > 0u)
                {
                    ej->ani        = 1u;
                    ej->aniactive  = 0u;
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

                (void)explode_enemy_part(ej, (uint8_t)(ej->explonum >> 1), -6);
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
        if (j != i && link_id != 254u &&
            !link_group_match(lj, link_id, true))
            continue;

        uint16_t jdie    = ej->enemydie;
        int16_t  drop_ex = ej->ex;
        int16_t  drop_ey = ej->ey;
        int8_t   drop_mo = ej->mapoffset;

        if (ej->evalue > 0 && ej->evalue < 10000)
            add_cash_score((uint16_t)ej->evalue);
        if ((ej->flags & ENF_SPECIAL) != 0u && ej->flagnum >= 1u && ej->flagnum <= 10u)
            g_state.global_flags[ej->flagnum - 1u] = (ej->flags & ENF_SETTO) ? 1u : 0u;

        g_state.enemies_killed++;

        if (explode_enemy_part(ej, ej->explonum, 0))
            played_big = true;

        /* Authentic dlevel == -1 ruin replacement (tyrian2.c:1549):
         * ONLY when link_id == lj (direct/same-link kill); clear edlevel=0 while keeping
         * linknum intact so killing a parent boss later removes all charred child turrets! */
        if (ej->edlevel == -1 && link_id == lj && ej->edgr > 0u)
        {
            ej->edlevel      = 0;
            ej->armorleft    = 0u;
            g_enemy_avail[j] = 2u;
            ej->flags       |= ENF_EDAMAGED;
            ej->freq[0] = ej->freq[1] = ej->freq[2] = 0u;
        }
        else
        {
            g_enemy_avail[j] = 1u;
            /* Death-spawn drop (powerup / coin / sub-enemy) */
            if (jdie > 0u)
            {
                g_enemy_avail[j] = make_enemy(jdie);
                tmp_e.ex = drop_ex;
                tmp_e.ey = drop_ey;
                tmp_e.mapoffset = drop_mo;
                tmp_e.exc = 0;
                tmp_e.eyc = 1;
                *ej = tmp_e;
            }
        }
    }
    sid_play_sfx(played_big ? SFX_EXPLOSION_9 : SFX_EXPLOSION_4);
    if (link_id == 254u && fx.super_jump_loc > 0u)
    {
        event_jump(fx.super_jump_loc);
        fx.super_jump_loc = 0u;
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

        /* Collide against pre-filtered on-screen shootable enemies (pure 8-bit SoA checks!) */
        uint8_t sy_b = (uint8_t)(sh->y + 20);
        uint8_t sx_h = (uint8_t)((uint16_t)(sh->x + 24) >> 1);
        for (uint8_t k = 0; k < tgt_count; ++k)
        {
            uint8_t raw = tgt_idx[k];
            uint8_t i   = (uint8_t)(raw & 0x7Fu);
            if (g_enemy_avail[i] != 0u)
                continue;
            uint8_t h1 = (raw & 0x80u) ? 17u : 9u;
            if ((uint8_t)((uint8_t)(sy_b - tgt_ey_b[k]) + h1) >= (uint8_t)((h1 << 1) + 1u))
                continue;
            uint8_t w1 = (raw & 0x80u) ? 8u : 5u;
            if ((uint8_t)((uint8_t)(sx_h - tgt_sx_h[k]) + w1) < (uint8_t)((w1 << 1) + 1u))
            {
                g_pshot_avail[s] = 0u;
                handle_enemy_hit(i, &g_enemies[i], sh->dmg, sh->x, sh->y);
                break;
            }
        }
    }
    tgt_count = 0u;
}

__attribute__((noinline))
SEC_OVL_PLAY static void equip_live_sidekick(uint8_t opt_id)
{
    g_player[0].opt_left  = opt_id;
    g_player[0].opt_right = opt_id;
    tyr_get_option(opt_id, &tmp_u.opt);
    memset(&g_state.sk, 0, sizeof(g_state.sk));
    uint8_t ani = (tmp_u.opt.ani > 0u && tmp_u.opt.ani <= 20u) ? tmp_u.opt.ani : 1u;
    #pragma clang loop unroll(disable)
    for (uint8_t i = 0; i < 20u; ++i)
        g_state.sk.gr[i] = g_state.sk.gr[i + 20u] = tmp_u.opt.gr[i];
    g_state.sk.option[0] = g_state.sk.option[1] = tmp_u.opt.option;
    g_state.sk.style[0]  = g_state.sk.style[1]  = tmp_u.opt.tr;
    g_state.sk.ani[0]    = g_state.sk.ani[1]    = ani;
    g_state.sk.wport[0]  = g_state.sk.wport[1]  = tmp_u.opt.wport;
    g_state.sk.wpnum[0]  = g_state.sk.wpnum[1]  = tmp_u.opt.wpnum;
    fx.sk_hud_dirty = 1u;
}

__attribute__((noinline))
SEC_OVL_PLAY static void equip_wport(uint8_t *pp, uint8_t id)
{
    /* pp[0] = front_port/rear_port, pp[1] = front_power/rear_power (adjacent in tyr_player_t) */
    if (id == 0u || pp[0] == id)
    {
        if (pp[1] < 11u) pp[1]++;
    }
    else
    {
        pp[0] = id;
        if (pp[1] == 0u) pp[1] = 1u;
    }
    g_player[0].front_multipos = 0u;
    g_player[0].rear_multipos  = 0u;
}

__attribute__((noinline))
SEC_OVL_PLAY static void handle_pickup(int16_t ev)
{
    uint16_t pts = 0u;
    uint8_t  sfx = SFX_POWERUP;

    if (ev < 0)
    {
        if (ev == -5) /* Hot Dog */
        {
            equip_wport(&g_player[0].front_port, 25u);
            equip_wport(&g_player[0].rear_port,  26u);
        }
        else
            equip_wport((ev == -2 && g_player[0].rear_port > 0u)
                        ? &g_player[0].rear_port : &g_player[0].front_port, 0u);
    }
    else
    {
        uint16_t uv = (uint16_t)ev;
        if (uv >= 30000u)
        {
            uint16_t d = (uint16_t)(uv - 30000u);
            pts = (d == 0u) ? 100u : 250u;
            if (d == 0u) /* Purple power-up orb */
                equip_wport((g_player[0].front_power >= 11u && g_player[0].rear_port > 0u)
                            ? &g_player[0].rear_port : &g_player[0].front_port, 0u);
            else if (d > 2100u) /* Special weapon */
            {
                g_player[0].special_id = (uint8_t)(d - 2100u);
                show_radio(12u, 70u, 0u);
            }
            else if (d > 2000u) /* Sidekick pair */
                equip_live_sidekick((uint8_t)(d - 2000u));
            else if (d > 1000u) /* Rear weapon */
                equip_wport(&g_player[0].rear_port, (uint8_t)(d - 1000u));
            else /* Front weapon */
                equip_wport(&g_player[0].front_port, (uint8_t)d);
        }
        else if (uv > 20000u) /* Armor repair */
        {
            uint8_t a = (uint8_t)(g_player[0].armor + (uint8_t)(uv - 20000u));
            g_player[0].armor = (a > 28u) ? 28u : a;
        }
        else
        {
            pts = (uv > 10000u) ? 500u : uv;
            sfx = SFX_ITEM;
        }
    }

    if (pts > 0u)
        add_cash_score(pts);
    sid_play_sfx(sfx);
}

/* --- Enemy Update & Drawing (by layer range matching Tyrian z-order) --- */

__attribute__((noinline))
SEC_OVL_PLAY static void step_axis_accel(int8_t *c, int8_t *ax, int8_t *rev)
{
    if (ax[0] != 0 && --ax[1] <= 0)
    {
        if (*c != *rev)
        {
            *c += ax[3];
            ax[1] = ax[2];
        }
        if (*c == *rev)
        {
            ax[0] = (int8_t)(-ax[0]);
            *rev  = (int8_t)(-*rev);
            ax[3] = (int8_t)(-ax[3]);
        }
    }
}

SEC_OVL_PLAY static void step_enemy_accel(tyr_enemy_t *e)
{
    step_axis_accel(&e->exc, &e->excc, &e->exrev);
    step_axis_accel(&e->eyc, &e->eycc, &e->eyrev);
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_enemies(uint8_t range_start)
{
    uint8_t layer_x_ofs = (range_start == 0u) ? map_x2_ofs
                        : ((range_start == 50u) ? map_x3_ofs : map_x1_ofs);
    int8_t  bg_dy       = (range_start == 0u) ? 0
                        : ((range_start == 50u) ? (int8_t)fx.cur_m3_step : (int8_t)fx.cur_m1_step);
    uint8_t range_end = (uint8_t)(range_start + 25u);

    tyr_enemy_t *e = &g_enemies[range_start];
    for (uint8_t i = range_start; i < range_end; ++i, ++e)
    {
        if (g_enemy_avail[i] == 1u)
            continue;
        if (g_enemy_avail[i] == 0u && e->armorleft != 255u)
            fx.enemies_on_screen++;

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
        if (gr > 0u && (uint16_t)(sx + 48) < (uint16_t)(PLAY_W + 96))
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

        /* Off-screen cull (matching tyrian2.c:218-223: -112 <= ey <= 190 frees slots promptly) */
        if ((uint16_t)(e->ex + 80) > (uint16_t)(PLAY_W + 200) ||
            (uint16_t)(e->ey + 112) > (uint16_t)(PLAY_H + 118))
        {
            g_enemy_avail[i] = 1u;
            continue;
        }

        /* Enemy turrets */
        if ((e->flags & ENF_SCOREITEM) == 0u &&
            e->ey >= 0 && e->ey < PLAY_H - 16)
        {
            #pragma clang loop unroll(disable)
            for (uint8_t t = 0; t < 3u; ++t)
            {
                if (e->freq[t] > 0u && e->tur[t] > 0u)
                {
                    if (--e->eshotwait[t] == 0u)
                    {
                        uint8_t f = e->freq[t];
                        e->eshotwait[t] = (g_state.difficulty > 2u) ? (uint8_t)((f >> 1) + 1u) : f;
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
                handle_pickup(e->evalue);
            }
            else if (g_enemy_avail[i] == 0u && (e->flags & ENF_GROUND) == 0u)
            {
                /* Flying enemy / air hazard collided with player (mainint.c:4784) */
                if (g_player[hit].invuln == 0u)
                {
                    uint8_t dr   = fx.damage_rate ? fx.damage_rate : 2u;
                    uint8_t cdmg = (e->armorleft < dr) ? e->armorleft : dr;
                    if (cdmg == 0u) cdmg = 1u;
                    damage_player(&g_player[hit], cdmg);
                    if (e->armorleft != 255u)
                        handle_enemy_hit(i, e, cdmg, (int16_t)(sx + 6), (int16_t)(e->ey + 7));
                }
            }
        }

        /* Register surviving on-screen shootable enemy for fast shot collision */
        if (g_enemy_avail[i] == 0u && e->armorleft != 255u && (e->flags & ENF_SCOREITEM) == 0u &&
            tgt_count < TYR_TGT_MAX)
        {
            uint16_t ux = (uint16_t)(sx + e->exc + 24);
            uint16_t uy = (uint16_t)(e->ey + 20);
            if (ux < 308u && uy < 224u)
            {
                uint8_t k = tgt_count++;
                tgt_idx[k]  = (uint8_t)(i | (e->size ? 0x80u : 0u));
                tgt_ey_b[k] = (uint8_t)uy;
                tgt_sx_h[k] = (uint8_t)(ux >> 1);
            }
        }
    }
}

/* --- Live Sidekicks (opt_left / opt_right, SoA + noinline to prevent 2x unroll) --- */

__attribute__((noinline))
SEC_OVL_PLAY static uint8_t step2_u8(uint8_t cur, uint8_t tgt)
{
    if (tgt > cur) return (uint8_t)(cur + 2u);
    if (tgt < cur) return (uint8_t)(cur - 2u);
    return cur;
}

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
        sx = step2_u8(g_state.sk.x[k], k ? (uint8_t)(px + 14u) : (uint8_t)(px - 6u));
        sy = step2_u8(g_state.sk.y[k], (uint8_t)(py + 18u));
    }
    else if (st == 2u)
    {
        sx = (uint8_t)(px + 6u);
        sy = (py > 18u) ? (uint8_t)(py - 16u) : 4u;
    }
    else
    {
        uint8_t ang = (uint8_t)(fx.sk_angle + (k ? 128u : 0u));
        sx = (uint8_t)((uint8_t)(tyr_sin8(ang) >> 2) + px + 6u);
        sy = (uint8_t)((uint8_t)(tyr_cos8(ang) >> 2) + py + 7u);
    }
    g_state.sk.x[k] = sx;
    g_state.sk.y[k] = sy;

    if (g_state.sk.repeat[k] > 0u)
        g_state.sk.repeat[k]--;
    uint8_t amax = g_state.sk.ani[k];
    if (firing && wp > 0u && g_state.sk.repeat[k] == 0u)
    {
        fire_sx = (int16_t)sx;
        fire_sy = (int16_t)sy - 8;
        fire_weapon_id(NULL, g_state.sk.wpnum[k],
                       &g_state.sk.repeat[k], &g_state.sk.multipos[k]);
        if (opt == 2u && amax > 1u)
            g_state.sk.ani_cur[k] = 1u;
    }

    if (opt > 0u)
    {
        uint8_t ac = g_state.sk.ani_cur[k];
        uint16_t gr = g_state.sk.gr[(uint8_t)(ac + (k ? 20u : 0u))];
        if ((opt == 1u || ac > 0u) && amax > 1u)
        {
            if (++ac >= amax)
                ac = 0u;
            g_state.sk.ani_cur[k] = ac;
        }
        if (gr > 0u)
        {
            if (st == 1u || st == 2u)
                blit_sprite2x2_bank((int16_t)sx - 6, (int16_t)sy, &g_state.bank_powerups, gr);
            else
                blit_sprite2((int16_t)sx, (int16_t)sy, asset_get_spr2_addr(&g_state.bank_ships, gr));
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_and_draw_sidekicks(bool firing)
{
    if (!g_player[0].is_alive || g_state.end_level)
        return;
    fx.sk_angle = (uint8_t)(fx.sk_angle + 4u);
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
    uint8_t rp = p->rear_port ? p->rear_power : 0u;
    if (rp != hud_st.rpwr)
    {
        hud_st.rpwr = rp;
        hud_draw_wpn_pips(38u, rp);
    }
    uint8_t rm = p->rear_port ? (uint8_t)(p->rear_mode + 1u) : 0u;
    if (rm != hud_st.rmode)
    {
        hud_st.rmode = rm;
        #pragma clang loop unroll(disable)
        for (uint8_t m = 0; m < 2u; ++m)
            hud_fill_rect(m ? 303u : 286u, 46u, 8u, 4u,
                          (rm == (uint8_t)(m + 1u)) ? 236u : HUD_OPAQUE_BLACK);
    }
    if (p->score != hud_st.score)
    {
        hud_st.score = p->score;
        hud_draw_u32(20u, 189u, p->score);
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
    if (fx.sk_hud_dirty)
    {
        fx.sk_hud_dirty = 0u;
        uint8_t oid = p->opt_left;
        if (oid <= 30u)
        {
            static const uint8_t d_tail[15] = {
                (uint8_t)(VRAM_HUD_TILES + 3776u),
                (uint8_t)((VRAM_HUD_TILES + 3776u) >> 8),
                (uint8_t)((VRAM_HUD_TILES + 3776u) >> 16), 0u,
                0u, 1u,          /* len = 256 */
                4u, 0u,          /* height = 4 */
                0u, 1u,          /* sstride = 256 */
                0xC0u, 0x01u,    /* dstride = 448 */
                0u, 0u,          /* fill = 0, trans = 0 */
                VICX_DMA_NONE
            };
            uint16_t pg = (uint16_t)((TYR_SK_HUD_XRAM >> 8) + ((uint16_t)oid << 2));
            vicx_p0_set(VICX_DMADESC, VICX_STEP_1);
            VICX_P0_DATA = VICX_DMA_COPY;
            VICX_P0_DATA = VICX_DMA_SRC_XRAM | VICX_DMA_DST_VRAM | VICX_DMA_2D;
            VICX_P0_DATA = 0u;
            VICX_P0_DATA = (uint8_t)pg;
            VICX_P0_DATA = (uint8_t)(pg >> 8);
            VICX_P0_DATA = 0u;
            #pragma clang loop unroll(disable)
            for (uint8_t i = 0; i < 15u; ++i)
                VICX_P0_DATA = d_tail[i];
            VICX_DMA_CMD = 0x01u;
            vicx_dma_wait();
        }
    }
    if (g_save.show_fps)
        hud_update_fps();
}

/* --- Starfield --- */

SEC_OVL_PLAY static void init_stars(void)
{
    uint8_t sx = 19u, sy = 7u;
    for (uint8_t i = 0; i < STAR_COUNT; ++i)
    {
        star_x[i] = sx;
        star_y[i] = (sy >= PLAY_H) ? (uint8_t)(sy - PLAY_H) : sy;
        sx += 37u;
        sy += 23u;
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
        blit_fill_clip(star_x[i], star_y[i], 1u, 1u, (uint8_t)(11u + (i & 3u)));
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static int8_t step_vel(int8_t v, int8_t d, uint8_t fmask)
{
    if ((fx.fx_tick & fmask) == 0u)
    {
        if (v < 0) v++;
        else if (v > 0) v--;
    }
    v = (int8_t)(v + d);
    if (v < -4) return -4;
    if (v > 4)  return 4;
    return v;
}

__attribute__((noinline))
SEC_OVL_PLAY static void step_player_ship(tyr_player_t *pl, int8_t dx, int8_t dy)
{
    /* Authentic OpenTyrian momentum & friction (mainint.c:3775-3809) */
    int8_t vx = step_vel(pl->x_vel, dx, 1u);
    int8_t vy = step_vel(pl->y_vel, dy, 3u);
    pl->x_vel = vx;
    pl->y_vel = vy;
    pl->x += (int16_t)(dx + vx);
    pl->y += (int16_t)(dy + vy);
    if (pl->x < 4)   pl->x = 4;
    if (pl->x > 236) pl->x = 236;
    if (pl->y < 8)   pl->y = 8;
    if (pl->y > 152) pl->y = 152;

    if (pl->power_level < pl->power_max)
    {
        pl->power_level = (uint8_t)(pl->power_level + pl->power_speed);
        if (pl->power_level > pl->power_max)
            pl->power_level = pl->power_max;
    }
    if (pl->invuln > 0u)         pl->invuln--;
    if (pl->shield_flash > 0u)   pl->shield_flash--;
    if (pl->front_repeat > 0u)   pl->front_repeat--;
    if (pl->rear_repeat > 0u)    pl->rear_repeat--;
    if (pl->special_repeat > 0u) pl->special_repeat--;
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
            uint16_t r = tyr_rand16();
            spawn_explosion_large(false, 0u,
                                  (int16_t)(pl->x + (int8_t)(r & 31u) - 16),
                                  (int16_t)(pl->y + (int8_t)((r >> 8) & 31u) - 16));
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
    *dx = (joy & JOY_LEFT) ? -1 : ((joy & JOY_RIGHT) ? 1 : 0);
    *dy = (joy & JOY_UP)   ? -1 : ((joy & JOY_DOWN)  ? 1 : 0);
}

__attribute__((noinline))
SEC_OVL_PLAY static void play_pal_filter(int8_t h, int8_t b)
{
    vicx_pal_filter(TYR_PAL_BASE_XRAM + ((uint32_t)TYR_PIC_03_PAL * 1024UL), h, b);
}

__attribute__((noinline))
SEC_OVL_PLAY static void draw_player_ship(const tyr_player_t *pl)
{
    if (!pl->is_alive)
        return;

    int16_t px = pl->x;
    int16_t py = pl->y;
    int16_t bank_ofs = (pl->x_vel < -1) ? -2 : ((pl->x_vel > 1) ? 2 : 0);
    uint16_t sgr = (uint16_t)((int16_t)pl->ship_gr + bank_ofs);

    /* Authentic parallax-offset darkened ship shadow (mainint.c:3922: x - mapX2Ofs + 30, y + 10)
     * Switches smoothly from left (-17px) on left side of screen to right (+30px) on right side! */
    blit_sprite2x2_bank((int16_t)(px - map_x2_ofs + 30), (int16_t)(py + 10),
                        &g_state.bank_ship_shadow, sgr);

    /* Ship sprite (shimmers during spawn/hit invulnerability) */
    if ((pl->invuln & 2u) == 0u)
        blit_sprite2x2_bank(px, py, &g_state.bank_ships, sgr);

    /* Authentic Tyrian 9-tile animated curved blue shield bubble (newsh6.shp 227..271) */
    if (pl->shield_flash > 0u)
    {
        static const int8_t  sh_dx[9] = { -12,  0, 12, 24, -12, 24, -12,  0, 12 };
        static const int8_t  sh_dy[9] = {  -3, -3, -3, -3,  11, 11,  25, 25, 25 };
        static const uint8_t sh_gr[9] = {   2,  5,  8, 27,  21, 24,  40, 43, 46 };
        uint16_t base = (uint16_t)(227u + ((6u - pl->shield_flash) >> 1));
        #pragma clang loop unroll(disable)
        for (uint8_t a = 0; a < 9u; ++a)
        {
            uint32_t addr = asset_get_spr2_addr(&g_state.bank_explosions,
                                                (uint16_t)(base + sh_gr[a]));
            if (addr)
                blit_sprite2((int16_t)(px + sh_dx[a]), (int16_t)(py + sh_dy[a]), addr);
        }
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void fire_special_weapon(tyr_player_t *p)
{
    uint8_t sid = p->special_id;
    if (sid == 0u || p->special_repeat > 0u)
        return;
    uint32_t base = (g_state.episode == 4u) ? TYR_DB1_SPECIAL_XRAM : TYR_DB0_SPECIAL_XRAM;
    uint16_t ofs  = (uint16_t)(((uint16_t)sid << 5) + ((uint16_t)sid << 2) + sid);
    reu_read(&tmp_u.spec, base + ofs, sizeof(tyr_special_t));
    if (tmp_u.spec.wpn > 0u && p->power_level >= tmp_u.spec.pwr)
    {
        fire_sx = (int16_t)(p->x + 6);
        fire_sy = (int16_t)(p->y - 12);
        fire_weapon_id(p, tmp_u.spec.wpn, &p->special_repeat, &fx.spec_multipos);
        if (p->special_repeat < 14u)
            p->special_repeat = 14u;
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static bool run_pause_loop(void)
{
    play_pal_filter(-99, -5);
    blit_begin_frame();
    blit_fill_clip(72, 76, 120u, 26u, HUD_OPAQUE_BLACK);
    tyr_draw_text_center(132, 82, TYR_FONT_SMALL, TYR_STYLE_GOLD, true, "PAUSED");
    blit_end_frame_flip();
    for (;;)
    {
        sys_wait_frame();
        key_poll();
        if (key_runstop())
            return true; /* Quit mission */
        uint8_t cp = key_down(5, 1) ? 1u : 0u; /* P */
        if (cp && !fx.prev_p)
        {
            fx.prev_p = 1u;
            pal_last_bright = -98; /* force palette restore */
            return false;
        }
        fx.prev_p = cp;
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void update_visual_fx(void)
{
    fx.fx_tick++;

    /* Random base-collapse explosions (case 68) */
    if (fx.random_explosions && (fx.fx_tick & 7u) == 0u)
    {
        uint16_t r = tyr_rand16();
        spawn_explosion_large(false, 0u, (int16_t)(16u + (uint8_t)(r & 223u)),
                              (int16_t)(16u + (uint8_t)((r >> 8) & 127u)));
        sid_play_sfx(SFX_EXPLOSION_9);
    }

    /* Subtle animated weather streaks for water/ice/fog smoothies (case 64, zero mul/div!) */
    if (fx.smoothie_mask & 0x1Eu)
    {
        uint8_t col = (fx.smoothie_mask & 0x02u) ? 44u : 93u;
        uint8_t sx  = (uint8_t)(fx.fx_tick << 1);
        uint8_t sy  = (uint8_t)(fx.fx_tick << 2);
        #pragma clang loop unroll(disable)
        for (uint8_t i = 0; i < 6u; ++i, sx += 43u, sy += 31u)
            blit_fill_clip(sx, (sy >= PLAY_H) ? (uint8_t)(sy - PLAY_H) : sy, 1u, 5u, col);
    }

    /* In-level Radio / Warning Banner (case 16) */
    if (fx.radio_timer > 0u)
    {
        fx.radio_timer--;
        blit_fill_clip(24, 4, 216u, 11u, HUD_OPAQUE_BLACK);
        tyr_draw_text_center(132, 6, TYR_FONT_TINY,
                             (fx.radio_timer & 4u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER,
                             true, radio_buf);
    }
}

__attribute__((noinline))
SEC_OVL_PLAY static void step_palette_fx(void)
{
    if (fx.filter_active && fx.filter_fade)
    {
        filter_bright = (int8_t)(filter_bright + fx.filter_chg);
        if ((fx.filter_fade_start && filter_bright < -14) || filter_bright > 14)
        {
            fx.filter_chg        = (int8_t)(-fx.filter_chg);
            fx.filter_fade_start = 0u;
            filter_hue           = filter_hue_new;
        }
        if (!fx.filter_fade_start && filter_bright == 0)
        {
            fx.filter_fade = 0u;
            filter_bright  = -99;
        }
    }

    int8_t eh = fx.filter_active ? filter_hue    : -99;
    int8_t eb = fx.filter_active ? filter_bright : -99;

    /* Map active smoothie (case 64) to hardware palette tint/dimming if no case-44 override */
    if (fx.smoothie_mask != 0u)
    {
        if (eh == -99)
        {
            if (fx.smoothie_mask & 0x01u)      eh = 7; /* Lava red */
            else if (fx.smoothie_mask & 0x02u) eh = 2; /* Water blue */
            else if (fx.smoothie_mask & 0x1Cu) eh = 5; /* Ice/fog cyan */
        }
        if (eb == -99 && (fx.smoothie_mask & 0x20u))
            eb = -5; /* Darkness / headlight dim */
    }

    if (eh != pal_last_hue || eb != pal_last_bright)
    {
        pal_last_hue    = eh;
        pal_last_bright = eb;
        play_pal_filter(eh, eb);
    }
}

/* --- Main Mission Loop --- */

SEC_OVL_PLAY_ENTRY uint8_t ovl_play_mission(void)
{
    memset(map_cached_row, 0xFF, sizeof(map_cached_row));
    memset(&hud_st, 0xFF, sizeof(hud_st));
    memset(&fx, 0, sizeof(fx));
    tgt_count       = 0u;
    filter_hue      = -99;
    filter_bright   = -99;
    pal_last_hue    = -99;
    pal_last_bright = -99;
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
        g_player[0].last_x = g_player[0].x;
        g_player[0].last_y = g_player[0].y;

        uint8_t joy = joy_read(2u);
        key_poll();
        if (key_runstop())
            return 0u; /* Return to menu/shop */
        bool k_fire = key_space() || key_return();

        int8_t dx = 0, dy = 0;
        bool firing = false;
        bool fire_all = false;

        if (g_state.demo_mode)
        {
            if (joy != 0u || k_fire)
                return 0u;
            if (!tyr_demo_step(&dx, &dy, &firing))
                return 0u;
            fire_all = firing;
        }
        else if (gameover_timer == 0u)
        {
            /* Optional keyboard flight (W/A/S/D) merged with Port 2 Joystick */
            static const uint8_t wasd[12] = {
                1u, 1u, JOY_UP, 1u, 5u, JOY_DOWN,
                1u, 2u, JOY_LEFT, 2u, 2u, JOY_RIGHT
            };
            const uint8_t *wk = wasd;
            #pragma clang loop unroll(disable)
            for (uint8_t k = 0; k < 4u; ++k, wk += 3)
                if (key_down(wk[0], wk[1])) joy |= wk[2];

            /* P toggles In-Game Pause */
            uint8_t cur_p = key_down(5, 1) ? 1u : 0u;
            if (cur_p && !fx.prev_p)
            {
                fx.prev_p = 1u;
                if (run_pause_loop())
                    return 0u;
            }
            else
            {
                fx.prev_p = cur_p;
            }

            joy_to_delta(joy, &dx, &dy);
            firing   = ((joy & JOY_FIRE) != 0u) || k_fire;
            fire_all = firing && (g_state.joy_all_weapons != 0u);

            /* F1 toggles Rear Weapon Mode (0 / 1) */
            uint8_t cur_f1 = key_f1() ? 1u : 0u;
            if (cur_f1 && !fx.prev_f1 && g_player[0].rear_port > 0u)
            {
                g_player[0].rear_mode ^= 1u;
                g_player[0].rear_multipos = 0u;
                sid_play_sfx(SFX_CLICK);
            }
            fx.prev_f1 = cur_f1;

            /* F8 (Shift+F7, or F7) toggles Joystick Fire Mode: Regular vs ALL Weapons */
            uint8_t cur_f8 = key_f7() ? 1u : 0u;
            if (cur_f8 && !fx.prev_f8)
            {
                g_state.joy_all_weapons ^= 1u;
                show_radio(g_state.joy_all_weapons ? 11u : 10u, 70u, SFX_CLICK);
            }
            fx.prev_f8 = cur_f8;
        }

        if (g_player[0].is_alive && !g_state.end_level)
        {
            step_player_ship(&g_player[0], dx, dy);

            /* Shield recharge (authentic tpwr-scaled power cost every 15 ticks) */
            uint8_t scost = (uint8_t)(g_player[0].shield_tpwr << 1);
            if (g_player[0].shield < g_player[0].shield_max && g_player[0].power_level > scost)
            {
                if (++g_player[0].shield_wait >= 15u)
                {
                    g_player[0].shield_wait = 0u;
                    g_player[0].shield++;
                    g_player[0].power_level = (uint8_t)(g_player[0].power_level - scost);
                }
            }

            /* Fire weapons */
            if (firing)
            {
                fire_weapon_port(&g_player[0], false);
                fire_weapon_port(&g_player[0], true);
            }
            if (fire_all || (!g_state.demo_mode && key_f5()))
                fire_special_weapon(&g_player[0]);
        }

        /* Authentic Tyrian 3-layer horizontal parallax offsets (mainint.c:4443):
         * map_x3_ofs = 0..71, map_x2_ofs = 0..47, map_x1_ofs = 0..23 (division-free!) */
        uint8_t px    = (uint8_t)g_player[0].x;
        uint8_t span  = (px <= 12u) ? 224u : (uint8_t)(236u - px); /* 0..224 */
        uint8_t tempW = (uint8_t)(((uint16_t)span * 82u) >> 8);    /* 0..71 */
        if (tempW > 71u) tempW = 71u;
        map_x2_ofs = (uint8_t)(((uint16_t)tempW * 171u) >> 8);
        map_x1_ofs = (uint8_t)(map_x2_ofs >> 1);
        map_x3_ofs = fx.bg3_x1 ? map_x1_ofs : tempW;
        g_state.map_x_ofs = (int16_t)map_x1_ofs;

        if (g_state.two_player && g_player[1].is_alive)
        {
            uint8_t j2 = joy_read(1u);
            int8_t dx2, dy2;
            joy_to_delta(j2, &dx2, &dy2);
            step_player_ship(&g_player[1], dx2, dy2);
            if (j2 & JOY_FIRE)
                fire_weapon_port(&g_player[1], false);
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

        /* 3. Compute this frame's vertical scroll step & fetch current strips
         *    (scroll advances AFTER draw so BG1 & Ground/Top enemies stay in 0-px lockstep) */
        fx.cur_m1_step = 0u;
        if (--g_state.map1_delay == 0u)
        {
            g_state.map1_delay = g_state.map1_delay_max;
            fx.cur_m1_step = g_state.back_move;
        }
        fx.cur_m3_step = g_state.back_move3;

        fetch_map_strips();

        /* 4. Render Frame in Authentic Tyrian Z-Order via Staged 2D DMA List */
        blit_begin_frame();
        g_state.boss_cur_hp  = 0u;
        fx.enemies_on_screen = 0u;

        /* Layer 1 ground tiles: flush asynchronously onto VRAM_DMALIST ($1C900) so VIC-X
         * blits BG1 in parallel with stars, BG2/BG3, enemy logic, and REU reads. */
        draw_bg_layer(0u);
        blit_flush();
        update_and_draw_stars();

        /* Layer 2 (clouds/structures) when behind ground enemies (bg2_over == 0 or 3) */
        if (g_state.bg2_over == 0u || g_state.bg2_over == 3u)
            draw_bg_layer(1u);

        /* Ground enemies (slots 25..49 & 75..99): locked 1:1 to BG1 X and Y! */
        update_and_draw_enemies(25u);
        update_and_draw_enemies(75u);

        /* Layer 2 clouds/structures ABOVE ground enemies (default bg2_over == 1) */
        if (g_state.bg2_over == 1u)
            draw_bg_layer(1u);

        /* Layer 3 when bg3_over == 2 (under sky enemies) */
        if (g_state.bg3_over == 2u)
            draw_bg_layer(2u);

        /* Sky enemies (slots 0..24) when !sky_enemy_over_all */
        if (!fx.sky_enemy_over_all)
            update_and_draw_enemies(0u);

        /* Layer 3 when bg3_over == 0 (ABOVE sky enemies, BELOW top enemies!) */
        if (g_state.bg3_over == 0u)
            draw_bg_layer(2u);

        /* Top enemies (slots 50..74) when !top_enemy_over */
        if (!fx.top_enemy_over)
            update_and_draw_enemies(50u);

        /* Flush BG2/BG3 + enemies asynchronously onto alternating VRAM list so VIC-X blits
         * in parallel with shot, collision, ship, sidekick, and explosion CPU work. */
        blit_flush();

        /* Player shots & Enemy shots */
        update_and_draw_pshots();
        update_and_draw_eshots();

        /* Player 1 (+ optional Player 2) ships & live sidekicks */
        draw_player_ship(&g_player[0]);
        if (g_state.two_player)
            draw_player_ship(&g_player[1]);
        update_and_draw_sidekicks(fire_all);

        /* Layer 3 overhangs ABOVE player (bg3_over == 1), then over-top/over-sky enemies */
        if (g_state.bg3_over == 1u)
            draw_bg_layer(2u);
        if (fx.top_enemy_over)
            update_and_draw_enemies(50u);
        if (fx.sky_enemy_over_all)
            update_and_draw_enemies(0u);

        /* Explosions */
        update_and_draw_explosions();

        /* High clouds ABOVE everything (bg2_over == 2) */
        if (g_state.bg2_over == 2u)
            draw_bg_layer(1u);

        /* Secondary visual effects: radio banners, weather streaks, random explosions */
        update_visual_fx();

        /* Game Over overlay banner */
        if (gameover_timer > 0u)
        {
            tyr_draw_text_center(132, 74, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "GAME OVER");
            if (gameover_timer > 25u)
                tyr_draw_text_center(132, 100, TYR_FONT_SMALL, TYR_STYLE_SILVER, true, "PRESS FIRE");
        }

        /* 5. Finish Final DMA List Before HUD VICX_P0 Writes, Sync VBlank, Tear-Free Flip */
        blit_end_frame_finish();
        update_hud();
        step_palette_fx();

        /* Advance 3-layer scroll & cur_loc after draw (exact lockstep with post-draw enemies) */
        if (fx.cur_m1_step > 0u)
        {
            g_state.cur_loc += fx.cur_m1_step;
            advance_scroll(&g_state.back_pos, &g_state.map_y, fx.cur_m1_step, 299u);
        }
        else if (g_state.force_events && g_state.back_move == 0u)
        {
            g_state.cur_loc++;
        }
        if (--g_state.map2_delay == 0u)
        {
            g_state.map2_delay = g_state.map2_delay_max;
            advance_scroll(&g_state.back_pos2, &g_state.map_y2, g_state.back_move2, 599u);
        }
        advance_scroll(&g_state.back_pos3, &g_state.map_y3, fx.cur_m3_step, 599u);

        if (fx.level_timer_ticks > 0u && --fx.level_timer_ticks == 0u)
            event_jump(fx.level_timer_jump);

        if (!g_state.end_level && fx.enemies_on_screen == 0u)
        {
            if (fx.ready_to_end)
            {
                fx.ready_to_end      = 0u;
                g_state.end_level    = 1u;
                fx.level_timer_ticks = 0u;
            }
            if (g_state.stop_bg)
            {
                g_state.stop_bg    = 0u;
                g_state.back_move  = 1u;
                g_state.back_move2 = 2u;
                g_state.back_move3 = 3u;
            }
        }

        if (g_state.end_level && gameover_timer == 0u)
        {
            if (!fx.end_song_played)
            {
                fx.end_song_played = 1u;
                sid_play_song(SONG_END_LEVEL);
            }
            /* Iconic Tyrian end-of-level warp-out off the top of the screen */
            uint8_t t = ++g_state.level_end_timer;
            if (t > 12u)
            {
                int8_t wv = (int8_t)((t - 10u) >> 2);
                g_player[0].y -= wv;
                if (g_state.two_player) g_player[1].y -= wv;
                if ((t & 1u) == 0u)
                    spawn_explosion((int16_t)(g_player[0].x + 6), (int16_t)(g_player[0].y + 24), 0u);
            }
            if (t >= 60u)
                g_state.really_end_level = 1u;
        }

        sys_wait_tyrian_tick();
        blit_flip_front();
    }

    play_pal_filter(-99, -99);
    return 1u; /* Level completed */
}
