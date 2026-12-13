/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_DESTRUCT ($055000 -> runtime $5000): Authentic Tyrian "Destruct!"
 * Scorched-Earth artillery minigame with 5 modes, 1P vs CPU AI or 2P,
 * fixed-point 8.8 ballistics, wind, destructible 320x200 terrain in VRAM,
 * crater carving / dirt piling, and authentic newsh#.shp unit sprites.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

#define DE_MAX_UNITS    8u
#define DE_MAX_SHOTS    16u
#define DE_MAX_EXPLOS   16u
#define DE_HUD_TOP      24u
#define DE_GROUND_MAX   192u

/* Unit types (matching destruct.c) */
#define DU_TANK         0u
#define DU_NUKE         1u
#define DU_DIRT         2u
#define DU_SATELLITE    3u
#define DU_MAGNET       4u
#define DU_LASER        5u
#define DU_JUMPER       6u
#define DU_HELI         7u

/* Weapon IDs */
#define DW_SMALL        0u
#define DW_LARGE        1u
#define DW_TRACER       2u
#define DW_DEMO         3u
#define DW_MICRO        4u
#define DW_SUPER        5u
#define DW_SM_NUKE      6u
#define DW_LG_NUKE      7u
#define DW_DIRT         8u
#define DW_LASER        9u
#define DW_COUNT        10u

typedef struct {
    int16_t  x;
    int16_t  y;
    int8_t   vy;
    uint8_t  type;
    uint8_t  weapon;
    uint8_t  angle;     /* 5..85 degrees */
    uint8_t  power;     /* 16..96 */
    int16_t  hp;
    uint8_t  alive;
    uint8_t  ani;
} de_unit_t;

typedef struct {
    uint8_t  active;
    uint8_t  weapon;
    uint8_t  team;
    uint8_t  gravity;
    int16_t  x8;        /* 8.8 fixed point? 12.4 fixed point: 0..5120 fits int16_t! */
    int16_t  y8;        /* 12.4 fixed point: 0..3200 fits int16_t! */
    int16_t  vx;        /* 12.4 velocity */
    int16_t  vy;        /* 12.4 velocity */
    int16_t  tx[3], ty[3];
} de_shot_t;

typedef struct {
    uint8_t  active;
    uint8_t  is_dirt;
    int16_t  x, y;
    uint8_t  rad;
    uint8_t  max_rad;
} de_explo_t;

/* Workspace overlaid on g_enemies (5000 B) -> zero extra BSS! */
typedef struct {
    uint8_t    terrain_y[320];
    uint32_t   unit_spr[2][8];
    de_unit_t  units[2][DE_MAX_UNITS];
    uint8_t    unit_count[2];
    uint8_t    sel_unit[2];
    uint8_t    shot_delay[2];
    uint8_t    score[2];
    uint8_t    left_ai;
    uint8_t    mode;
    int8_t     wind;        /* -2..+2 */
    uint8_t    ai_cd;
    uint8_t    ai_target_ang;
    uint8_t    ai_target_pwr;
    uint8_t    prev_f1;
    uint8_t    prev_f3;
    uint8_t    hud_dirty;
    de_shot_t  shots[DE_MAX_SHOTS];
    de_explo_t explos[DE_MAX_EXPLOS];
} de_state_t;

_Static_assert(sizeof(de_state_t) <= sizeof(g_enemies), "de_state_t exceeds g_enemies scratch");

/* Authentic newsh#.shp 1-based sprite indices (destruct.c GraphicBase) */
static const uint8_t de_gr_base[2][8] = {
    {  1u,  6u, 11u, 58u, 63u, 68u,  96u, 153u },
    { 20u, 25u, 30u, 77u, 82u, 87u, 115u, 172u }
};

static const int16_t de_unit_hp[8] = {
    200, 140, 320, 260, 100, 160, 420, 80
};

static const uint8_t de_unit_def_weap[8] = {
    DW_SMALL, DW_MICRO, DW_DIRT, DW_SMALL, DW_TRACER, DW_LASER, DW_SUPER, DW_SMALL
};

/* Per-weapon parameters */
static const uint8_t de_w_rad[DW_COUNT]   = { 14u, 22u,  5u, 18u, 12u, 20u, 30u, 42u, 18u, 10u };
static const uint8_t de_w_dmg[DW_COUNT]   = { 45u, 75u, 10u, 65u, 40u, 70u, 95u,140u, 15u, 55u };
static const uint8_t de_w_delay[DW_COUNT] = { 22u, 45u, 10u, 55u, 18u, 40u, 65u, 90u, 30u, 20u };
static const uint8_t de_w_sfx[DW_COUNT]   = {
    SFX_WEAPON_2, SFX_WEAPON_1, SFX_SELECT, SFX_EXPLOSION_9, SFX_WEAPON_7,
    SFX_WEAPON_7, SFX_EXPLOSION_22, SFX_EXPLOSION_22, SFX_WEAPON_5, SFX_WEAPON_15
};
static const uint8_t de_w_col[DW_COUNT]   = {
    238u, 236u, 15u, 78u, 222u, 239u, 79u, 79u, 29u, 174u
};

static const char *const de_w_names[DW_COUNT] = {
    "SMALL SHOT", "LARGE SHOT", "TRACER", "DEMOLISHER", "MICRO",
    "SUPER", "SMALL NUKE", "LARGE NUKE", "DIRT BOMB", "MEGA LASER"
};

/* Authentic Tyrian Destruct! music track subset (destruct.c goodsel) */
static const uint8_t de_songs[8] = { 1u, 6u, 12u, 14u, 17u, 23u, 28u, 32u };

/* Bitmask of allowed weapons per unit type */
static const uint16_t de_unit_wmask[8] = {
    (1u << DW_SMALL) | (1u << DW_LARGE) | (1u << DW_TRACER) | (1u << DW_DEMO),
    (1u << DW_MICRO) | (1u << DW_SUPER) | (1u << DW_SM_NUKE) | (1u << DW_LG_NUKE),
    (1u << DW_DIRT)  | (1u << DW_DEMO),
    (1u << DW_SMALL) | (1u << DW_TRACER),
    (1u << DW_TRACER)| (1u << DW_SMALL),
    (1u << DW_LASER) | (1u << DW_TRACER),
    (1u << DW_SUPER) | (1u << DW_SMALL) | (1u << DW_DEMO),
    (1u << DW_SMALL) | (1u << DW_DEMO)  | (1u << DW_TRACER)
};

/* Unit rosters per mode (count, types[8]) */
static const uint8_t de_mode_rosters[5][2][9] = {
    /* 0: 5-Card War */
    { { 5u, DU_TANK, DU_NUKE, DU_DIRT, DU_LASER, DU_JUMPER, 0, 0, 0 },
      { 5u, DU_TANK, DU_NUKE, DU_DIRT, DU_LASER, DU_HELI,   0, 0, 0 } },
    /* 1: Traditional */
    { { 1u, DU_TANK, 0, 0, 0, 0, 0, 0, 0 },
      { 1u, DU_TANK, 0, 0, 0, 0, 0, 0, 0 } },
    /* 2: Heli Assault */
    { { 6u, DU_TANK, DU_NUKE, DU_DIRT, DU_LASER, DU_JUMPER, DU_TANK, 0, 0 },
      { 4u, DU_HELI, DU_HELI, DU_HELI, DU_HELI,  0, 0, 0, 0 } },
    /* 3: Heli Defense */
    { { 6u, DU_HELI, DU_HELI, DU_HELI, DU_HELI, DU_HELI, DU_HELI, 0, 0 },
      { 4u, DU_TANK, DU_NUKE, DU_DIRT, DU_LASER, 0, 0, 0, 0 } },
    /* 4: Outgunned */
    { { 7u, DU_TANK, DU_NUKE, DU_DIRT, DU_LASER, DU_JUMPER, DU_HELI, DU_NUKE, 0 },
      { 4u, DU_TANK, DU_NUKE, DU_LASER, DU_HELI, 0, 0, 0, 0 } }
};

SEC_OVL_DESTRUCT static void de_draw_column_vram(uint16_t x, uint8_t gy)
{
    /* Draw one 200-pixel column into VRAM_MENU_BACKDROP ($10000) using Port 0 step=320 */
    uint32_t addr = VRAM_MENU_BACKDROP + x;
    /* Step code 13 = +320 bytes per write! (VICX_STEP table: 13 << 3 = 0x68) */
    vicx_p0_set(addr, (uint8_t)(13u << 3));

    for (uint8_t y = 0u; y < 200u; ++y)
    {
        uint8_t col;
        if (y < DE_HUD_TOP)
        {
            col = 0x01u; /* dark HUD banner */
        }
        else if (y < gy)
        {
            /* Deep space / twilight sky gradient using pal 21 blues (hue 0/1: 0..15) */
            uint8_t band = (uint8_t)((y - DE_HUD_TOP) >> 4);
            if (band > 9u) band = 9u;
            col = (uint8_t)(1u + (band >> 1));
        }
        else
        {
            /* Destructible stratified terrain (pal 21 browns/greens: 24..31 / 16..23) */
            uint8_t depth = (uint8_t)(y - gy);
            if (depth < 3u)
                col = 30u; /* bright topsoil rim */
            else if (depth < 14u)
                col = (uint8_t)(27u - ((depth >> 2) & 3u));
            else
                col = (uint8_t)(24u - (((depth + (x & 3u)) >> 4) & 3u));
        }
        VICX_P0_DATA = col;
    }
}

SEC_OVL_DESTRUCT static void de_generate_world(de_state_t *ds)
{
    /* Multi-harmonic rolling hills using fast fixed-point sine */
    uint8_t p1 = (uint8_t)(tyr_rand16() & 0xFFu);
    uint8_t p2 = (uint8_t)(tyr_rand16() & 0xFFu);
    uint8_t p3 = (uint8_t)(tyr_rand16() & 0xFFu);
    uint8_t base_h = (uint8_t)(124u + (tyr_rand16() & 15u));

    for (uint16_t x = 0; x < 320u; ++x)
    {
        int16_t h = base_h;
        h += (tyr_sin8((uint8_t)(p1 + (x >> 1))) >> 2);      /* +/- 31 px */
        h += (tyr_sin8((uint8_t)(p2 + x)) >> 3);             /* +/- 15 px */
        h += (tyr_sin8((uint8_t)(p3 + (x << 1))) >> 4);      /* +/- 7 px */
        if (h < 68)  h = 68;
        if (h > 184) h = 184;
        ds->terrain_y[x] = (uint8_t)h;
    }

    /* Render full terrain into VRAM_MENU_BACKDROP */
    for (uint16_t x = 0; x < 320u; ++x)
        de_draw_column_vram(x, ds->terrain_y[x]);

    /* Wind between -2 and +2 */
    ds->wind = (int8_t)((int8_t)(tyr_rand16() % 5u) - 2);

    /* Spawn units on left (x = 18..134) and right (x = 178..294) halves */
    memset(ds->units, 0, sizeof(ds->units));
    memset(ds->shots, 0, sizeof(ds->shots));
    memset(ds->explos, 0, sizeof(ds->explos));

    for (uint8_t t = 0; t < 2u; ++t)
    {
        uint8_t cnt = de_mode_rosters[ds->mode][t][0];
        if (cnt > DE_MAX_UNITS) cnt = DE_MAX_UNITS;
        ds->unit_count[t] = cnt;
        ds->sel_unit[t]   = 0u;
        ds->shot_delay[t] = 15u;

        for (uint8_t i = 0; i < cnt; ++i)
        {
            de_unit_t *u = &ds->units[t][i];
            uint8_t ut = de_mode_rosters[ds->mode][t][1u + i];
            uint16_t span = (cnt > 1u) ? (uint16_t)(112u / cnt) : 60u;
            uint16_t ux = (t == 0u)
                ? (uint16_t)(16u + i * span + (tyr_rand16() & 7u))
                : (uint16_t)(180u + i * span + (tyr_rand16() & 7u));
            if (ux > 302u) ux = 302u;

            /* Flatten 12px pad beneath ground units */
            uint8_t pad_y = ds->terrain_y[ux + 6u];
            if (ut != DU_HELI)
            {
                for (uint16_t px = ux; px < ux + 12u && px < 320u; ++px)
                {
                    ds->terrain_y[px] = pad_y;
                    de_draw_column_vram(px, pad_y);
                }
            }

            u->x      = (int16_t)ux;
            u->y      = (ut == DU_HELI) ? (int16_t)(52 + (i * 10)) : (int16_t)(pad_y - 12);
            u->vy     = 0;
            u->type   = ut;
            u->weapon = de_unit_def_weap[ut];
            u->angle  = 45u;
            u->power  = 52u;
            u->hp     = de_unit_hp[ut];
            u->alive  = 1u;
            u->ani    = 0u;
        }
    }

    ds->ai_cd = 35u;
    ds->ai_target_ang = 48u;
    ds->ai_target_pwr = 58u;
    ds->hud_dirty = 1u;
}

SEC_OVL_DESTRUCT static void de_cycle_unit(de_state_t *ds, uint8_t team)
{
    uint8_t cnt = ds->unit_count[team];
    for (uint8_t step = 1u; step <= cnt; ++step)
    {
        uint8_t idx = (uint8_t)((ds->sel_unit[team] + step) % cnt);
        if (ds->units[team][idx].alive)
        {
            ds->sel_unit[team] = idx;
            return;
        }
    }
}

SEC_OVL_DESTRUCT static void de_cycle_weapon(de_unit_t *u)
{
    uint16_t mask = de_unit_wmask[u->type];
    for (uint8_t step = 1u; step <= DW_COUNT; ++step)
    {
        uint8_t w = (uint8_t)((u->weapon + step) % DW_COUNT);
        if (mask & (uint16_t)(1u << w))
        {
            u->weapon = w;
            return;
        }
    }
}

SEC_OVL_DESTRUCT static void de_fire_unit(de_state_t *ds, uint8_t team)
{
    de_unit_t *u = &ds->units[team][ds->sel_unit[team]];
    if (!u->alive || ds->shot_delay[team] > 0u)
        return;

    uint8_t slot = DE_MAX_SHOTS;
    for (uint8_t i = 0; i < DE_MAX_SHOTS; ++i)
    {
        if (!ds->shots[i].active)
        {
            slot = i;
            break;
        }
    }
    if (slot >= DE_MAX_SHOTS)
        return;

    de_shot_t *sh = &ds->shots[slot];
    sh->active  = 1u;
    sh->weapon  = u->weapon;
    sh->team    = team;
    sh->gravity = (u->weapon == DW_LASER) ? 0u : 1u;

    /* Convert angle (0..90 deg -> 0..64 quarter-wave) into 12.4 velocity */
    uint8_t ang64 = (uint8_t)(((uint16_t)u->angle * 182u) >> 8); /* deg * 64/90 */
    int16_t c = tyr_cos8(ang64); /* 0..127 */
    int16_t s = tyr_sin8(ang64); /* 0..127 */

    uint16_t spd = (u->weapon == DW_LASER) ? 96u : (uint16_t)(u->power);
    int16_t vx = (int16_t)((c * (int16_t)spd) >> 7); /* 12.4 subpixels/tick */
    int16_t vy = (int16_t)(-((s * (int16_t)spd) >> 7));
    if (team == 1u)
        vx = (int16_t)(-vx);

    int16_t sx = (int16_t)(u->x + 6 + (vx >> 4));
    int16_t sy = (int16_t)(u->y + 4 + (vy >> 4));
    sh->x8 = (int16_t)(sx << 4);
    sh->y8 = (int16_t)(sy << 4);
    sh->vx = vx;
    sh->vy = vy;
    for (uint8_t k = 0; k < 3u; ++k)
    {
        sh->tx[k] = sx;
        sh->ty[k] = sy;
    }

    ds->shot_delay[team] = de_w_delay[u->weapon];
    sid_play_sfx(de_w_sfx[u->weapon]);
}

SEC_OVL_DESTRUCT static void de_detonate(de_state_t *ds, int16_t ex, int16_t ey, uint8_t weapon)
{
    uint8_t rad = de_w_rad[weapon];
    uint8_t dmg = de_w_dmg[weapon];
    uint8_t is_dirt = (weapon == DW_DIRT) ? 1u : 0u;

    /* Spawn visual fireball / dirt burst */
    for (uint8_t i = 0; i < DE_MAX_EXPLOS; ++i)
    {
        if (!ds->explos[i].active)
        {
            ds->explos[i].active  = 1u;
            ds->explos[i].is_dirt = is_dirt;
            ds->explos[i].x       = ex;
            ds->explos[i].y       = ey;
            ds->explos[i].rad     = 2u;
            ds->explos[i].max_rad = rad;
            break;
        }
    }

    sid_play_sfx((rad >= 24u) ? SFX_EXPLOSION_9 : SFX_EXPLOSION_4);

    /* Modify destructible terrain heightmap & redraw affected VRAM columns */
    int16_t x0 = (int16_t)(ex - rad);
    int16_t x1 = (int16_t)(ex + rad);
    if (x0 < 0)   x0 = 0;
    if (x1 > 319) x1 = 319;
    uint16_t r2 = (uint16_t)rad * (uint16_t)rad;

    for (int16_t cx = x0; cx <= x1; ++cx)
    {
        int16_t dx = cx - ex;
        uint16_t dx2 = (uint16_t)(dx * dx);
        if (dx2 > r2)
            continue;
        /* Fast integer chord half-height approx: dy = rad - dx^2 / (2*rad) */
        uint8_t dy = (rad > 0u) ? (uint8_t)(rad - (dx2 / (uint16_t)(rad << 1))) : 0u;
        int16_t cur = ds->terrain_y[cx];

        if (is_dirt)
        {
            cur -= (int16_t)dy;
            if (cur < (int16_t)(DE_HUD_TOP + 12u))
                cur = (int16_t)(DE_HUD_TOP + 12u);
        }
        else
        {
            int16_t bot = ey + (int16_t)dy;
            if (bot > cur)
            {
                cur = bot;
                if (cur > (int16_t)DE_GROUND_MAX)
                    cur = (int16_t)DE_GROUND_MAX;
            }
        }
        if ((uint8_t)cur != ds->terrain_y[cx])
        {
            ds->terrain_y[cx] = (uint8_t)cur;
            de_draw_column_vram((uint16_t)cx, (uint8_t)cur);
        }
    }

    /* Splash damage against all units */
    if (!is_dirt)
    {
        for (uint8_t t = 0; t < 2u; ++t)
        {
            for (uint8_t i = 0; i < ds->unit_count[t]; ++i)
            {
                de_unit_t *u = &ds->units[t][i];
                if (!u->alive)
                    continue;
                int16_t dx = (u->x + 6) - ex;
                int16_t dy = (u->y + 6) - ey;
                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                int16_t dist = (dx > dy) ? dx : dy;
                int16_t hit_r = (int16_t)(rad + 8u);
                if (dist < hit_r)
                {
                    int16_t d = (int16_t)(((uint16_t)dmg * (uint16_t)(hit_r - dist)) / (uint16_t)hit_r);
                    if (d < 8) d = 8;
                    u->hp -= d;
                    if (u->hp <= 0)
                    {
                        u->alive = 0u;
                        ds->score[t ^ 1u]++;
                        ds->hud_dirty = 1u;
                        sid_play_sfx(SFX_EXPLOSION_22);
                        if (ds->sel_unit[t] == i)
                            de_cycle_unit(ds, t);
                    }
                }
            }
        }
    }
}

SEC_OVL_DESTRUCT static void de_step_ai(de_state_t *ds)
{
    if (!ds->left_ai)
        return;
    de_unit_t *u = &ds->units[0][ds->sel_unit[0]];
    if (!u->alive)
    {
        de_cycle_unit(ds, 0u);
        return;
    }

    if (ds->ai_cd > 0u)
    {
        ds->ai_cd--;
        if (u->angle < ds->ai_target_ang) u->angle++;
        else if (u->angle > ds->ai_target_ang) u->angle--;
        if (u->power < ds->ai_target_pwr) u->power++;
        else if (u->power > ds->ai_target_pwr) u->power--;
        return;
    }

    /* Pick a live right-side target and compute rough ballistic estimate */
    const de_unit_t *tgt = NULL;
    for (uint8_t i = 0; i < ds->unit_count[1]; ++i)
    {
        if (ds->units[1][i].alive)
        {
            tgt = &ds->units[1][i];
            if ((tyr_rand16() & 1u) != 0u)
                break;
        }
    }
    if (!tgt)
        return;

    int16_t dist = tgt->x - u->x;
    if (dist < 40) dist = 40;
    uint8_t ang = (uint8_t)(38u + (tyr_rand16() & 31u));
    if (ang > 78u) ang = 78u;
    /* Rough power proportional to distance (calibrated for gravity=5, 12.4 fp) */
    uint8_t pwr = (uint8_t)(28u + (uint8_t)(dist >> 2) + (int8_t)((tyr_rand16() & 15u) - 7));
    if (pwr < 26u) pwr = 26u;
    if (pwr > 92u) pwr = 92u;
    ds->ai_target_ang = ang;
    ds->ai_target_pwr = pwr;

    if (u->type == DU_HELI)
    {
        int16_t nx = u->x + ((tyr_rand16() & 1u) ? 4 : -4);
        if (nx > 12 && nx < 140) u->x = nx;
    }

    de_fire_unit(ds, 0u);
    if ((tyr_rand16() & 3u) == 0u)
        de_cycle_unit(ds, 0u);
    ds->ai_cd = (uint8_t)(42u + (tyr_rand16() & 31u));
}

SEC_OVL_DESTRUCT static uint8_t de_count_alive(const de_state_t *ds, uint8_t team)
{
    uint8_t n = 0u;
    for (uint8_t i = 0; i < ds->unit_count[team]; ++i)
        if (ds->units[team][i].alive)
            n++;
    return n;
}

SEC_OVL_DESTRUCT static void de_draw_hud(const de_state_t *ds)
{
    /* Clear top 24-row HUD banner once when dirty, then blit HUD text/bars */
    vicx_dma_fill_vram(VRAM_MENU_SCREEN, 7680u, 0x01u);
    blit_begin_frame();

    const de_unit_t *u = &ds->units[1][ds->sel_unit[1]];

    /* Top bar: Left Score | Weapon + Wind | Right Score */
    tyr_draw_text(4, 3, TYR_FONT_TINY, TYR_STYLE_SILVER, true, ds->left_ai ? "CPU" : "P2");
    tyr_draw_u32(28, 3, TYR_FONT_TINY, TYR_STYLE_GOLD, ds->score[0]);

    tyr_draw_text_center(160, 3, TYR_FONT_TINY, TYR_STYLE_GOLD, true, de_w_names[u->weapon]);

    tyr_draw_text(274, 3, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "P1");
    tyr_draw_u32(292, 3, TYR_FONT_TINY, TYR_STYLE_GOLD, ds->score[1]);

    /* Second HUD row: Angle, Power bar, Wind indicator */
    tyr_draw_text(4, 14, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "ANG");
    tyr_draw_u32(26, 14, TYR_FONT_TINY, TYR_STYLE_GOLD, u->angle);

    tyr_draw_text(62, 14, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "PWR");
    blit_fill_clip(84, 15, 52u, 6u, 0x02u);
    uint16_t pw = (uint16_t)(u->power >> 1);
    if (pw > 50u) pw = 50u;
    if (pw > 0u)
        blit_fill_clip(85, 16, pw, 4u, 236u);

    tyr_draw_text(152, 14, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "WIND");
    if (ds->wind < 0)
        blit_fill_clip((int16_t)(192 + ds->wind * 8), 16, (uint16_t)(-ds->wind * 8), 4u, 174u);
    else if (ds->wind > 0)
        blit_fill_clip(192, 16, (uint16_t)(ds->wind * 8), 4u, 78u);
    else
        blit_fill_clip(191, 16, 2u, 4u, 15u);

    tyr_draw_text(224, 14, TYR_FONT_TINY, TYR_STYLE_SILVER, true, "F1:UNIT F3:WPN");
    blit_end_frame_flip();
}

SEC_OVL_DESTRUCT static bool de_mode_menu(de_state_t *ds)
{
    static const char *const mode_names[6] = {
        "5-CARD WAR",
        "TRADITIONAL",
        "HELI ASSAULT",
        "HELI DEFENSE",
        "OUTGUNNED",
        "OPPONENT: CPU AI"
    };

    vicx_menu_load_pic(2u, true, true); /* Menu backdrop + pal 7 */
    uint8_t sel = ds->mode;
    bool dirty = true;

    for (;;)
    {
        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();
            tyr_draw_text_center(160, 12, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "DESTRUCT!");
            for (uint8_t i = 0; i < 6u; ++i)
            {
                uint8_t st = (i == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
                const char *lbl = mode_names[i];
                if (i == 5u && !ds->left_ai)
                    lbl = "OPPONENT: 2P JOY1";
                tyr_draw_text_center(160, (int16_t)(52 + i * 20), TYR_FONT_SMALL, st, true, lbl);
            }
            tyr_draw_text_center(160, 182, TYR_FONT_TINY, TYR_STYLE_SILVER, true,
                                 "FIRE/SPACE: PLAY   STOP: RETURN TO MENU");
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)
        {
            sel = (sel == 0u) ? 5u : (uint8_t)(sel - 1u);
            sid_play_sfx(SFX_CURSOR);
            dirty = true;
        }
        else if (nav & UI_DOWN)
        {
            sel = (uint8_t)((sel + 1u) % 6u);
            sid_play_sfx(SFX_CURSOR);
            dirty = true;
        }
        else if (nav & UI_CANCEL)
        {
            sid_play_sfx(SFX_SPRING);
            return false;
        }
        else if (nav & (UI_OK | UI_LEFT | UI_RIGHT))
        {
            sid_play_sfx(SFX_CLICK);
            if (sel == 5u)
            {
                ds->left_ai ^= 1u;
                dirty = true;
            }
            else if (nav & UI_OK)
            {
                ds->mode = sel;
                return true;
            }
        }
    }
}

SEC_OVL_DESTRUCT_ENTRY uint8_t ovl_destruct_run(void)
{
    de_state_t *ds = (de_state_t *)g_enemies;
    memset(ds, 0, sizeof(*ds));
    ds->left_ai = 1u;
    ds->mode    = 0u;

    vicx_mode_menu();
    sid_play_song(de_songs[tyr_rand16() & 7u]);

    /* Cache unit sprite XRAM addresses once from newsh~.shp (TYR_BANK_DESTRUCT) */
    spr2_bank_info_t d_bank;
    asset_get_spr2_bank(TYR_BANK_DESTRUCT, &d_bank);
    for (uint8_t t = 0; t < 2u; ++t)
        for (uint8_t u = 0; u < 8u; ++u)
        {
            uint16_t idx = (uint16_t)(de_gr_base[t][u] + ((u <= DU_DIRT || u == DU_LASER) ? 2u : 0u));
            ds->unit_spr[t][u] = asset_get_spr2_addr(&d_bank, idx);
        }

    while (de_mode_menu(ds))
    {
        /* Load authentic Destruct palette (pal 21) and generate battlefield */
        vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint32_t)TYR_PIC_11_PAL * 1024UL));
        de_generate_world(ds);

        uint16_t round_over_timer = 0u;
        uint8_t  winner = 0xFFu;

        for (;;)
        {
            uint8_t j2 = joy_read(2u);
            key_poll();
            if (key_runstop())
                break;

            /* Player 1 (Right Team) input: Joystick Port 2 + Keyboard */
            de_unit_t *p1 = &ds->units[1][ds->sel_unit[1]];
            if (p1->alive)
            {
                if ((j2 & JOY_LEFT)  || key_down(1, 2)) { if (p1->angle < 85u) { p1->angle++; ds->hud_dirty = 1u; } }
                if ((j2 & JOY_RIGHT) || key_down(2, 2)) { if (p1->angle > 5u)  { p1->angle--; ds->hud_dirty = 1u; } }
                if ((j2 & JOY_UP)    || key_down(1, 1)) { if (p1->power < 96u) { p1->power++; ds->hud_dirty = 1u; } }
                if ((j2 & JOY_DOWN)  || key_down(1, 5)) { if (p1->power > 16u) { p1->power--; ds->hud_dirty = 1u; } }
                if (p1->type == DU_HELI)
                {
                    if ((j2 & JOY_LEFT)  && p1->x > 164) p1->x--;
                    if ((j2 & JOY_RIGHT) && p1->x < 302) p1->x++;
                }

                uint8_t f1 = key_f1() ? 1u : 0u;
                uint8_t f3 = key_f3() ? 1u : 0u;
                if (f1 && !ds->prev_f1) { de_cycle_unit(ds, 1u); ds->hud_dirty = 1u; sid_play_sfx(SFX_CURSOR); }
                if (f3 && !ds->prev_f3) { de_cycle_weapon(p1);   ds->hud_dirty = 1u; sid_play_sfx(SFX_CLICK); }
                ds->prev_f1 = f1;
                ds->prev_f3 = f3;

                if ((j2 & JOY_FIRE) || key_space() || key_return())
                    de_fire_unit(ds, 1u);
            }

            /* Player 2 (Left Team): CPU AI or Joystick Port 1 */
            if (ds->left_ai)
            {
                de_step_ai(ds);
            }
            else
            {
                uint8_t j1 = joy_read(1u);
                de_unit_t *p2 = &ds->units[0][ds->sel_unit[0]];
                if (p2->alive)
                {
                    if (j1 & JOY_LEFT)  { if (p2->angle < 85u) p2->angle++; }
                    if (j1 & JOY_RIGHT) { if (p2->angle > 5u)  p2->angle--; }
                    if (j1 & JOY_UP)    { if (p2->power < 96u) p2->power++; }
                    if (j1 & JOY_DOWN)  { if (p2->power > 16u) p2->power--; }
                    if (j1 & JOY_FIRE)  de_fire_unit(ds, 0u);
                }
            }

            if (ds->shot_delay[0] > 0u) ds->shot_delay[0]--;
            if (ds->shot_delay[1] > 0u) ds->shot_delay[1]--;

            /* Unit gravity (ground units fall into newly carved craters) */
            for (uint8_t t = 0; t < 2u; ++t)
            {
                for (uint8_t i = 0; i < ds->unit_count[t]; ++i)
                {
                    de_unit_t *u = &ds->units[t][i];
                    if (!u->alive || u->type == DU_HELI)
                        continue;
                    int16_t gy = (int16_t)ds->terrain_y[u->x + 6] - 12;
                    if (u->y < gy)
                    {
                        u->vy++;
                        u->y += u->vy;
                        if (u->y >= gy)
                        {
                            u->y = gy;
                            if (u->vy > 5)
                                u->hp -= (int16_t)(u->vy * 6);
                            u->vy = 0;
                        }
                    }
                    else
                    {
                        u->y = gy;
                        u->vy = 0;
                    }
                }
            }

            /* Step projectiles (12.4 fixed point) */
            for (uint8_t i = 0; i < DE_MAX_SHOTS; ++i)
            {
                de_shot_t *sh = &ds->shots[i];
                if (!sh->active)
                    continue;
                int16_t px = (int16_t)(sh->x8 >> 4);
                int16_t py = (int16_t)(sh->y8 >> 4);
                sh->tx[2] = sh->tx[1]; sh->ty[2] = sh->ty[1];
                sh->tx[1] = sh->tx[0]; sh->ty[1] = sh->ty[0];
                sh->tx[0] = px;        sh->ty[0] = py;

                if (sh->gravity)
                {
                    sh->vy += 3; /* gravity */
                    if ((tyr_rand16() & 7u) == 0u)
                        sh->vx += ds->wind;
                }
                sh->x8 += sh->vx;
                sh->y8 += sh->vy;

                px = (int16_t)(sh->x8 >> 4);
                py = (int16_t)(sh->y8 >> 4);
                if (px < 0 || px >= 320 || py >= 198)
                {
                    sh->active = 0u;
                    continue;
                }

                /* Terrain or direct unit hit */
                bool hit = (py >= (int16_t)ds->terrain_y[px]);
                if (!hit && py >= (int16_t)DE_HUD_TOP)
                {
                    for (uint8_t t = 0; t < 2u && !hit; ++t)
                    {
                        for (uint8_t j = 0; j < ds->unit_count[t]; ++j)
                        {
                            const de_unit_t *u = &ds->units[t][j];
                            if (!u->alive) continue;
                            if (px >= u->x && px < u->x + 12 && py >= u->y && py < u->y + 13)
                            {
                                hit = true;
                                break;
                            }
                        }
                    }
                }
                if (hit)
                {
                    sh->active = 0u;
                    de_detonate(ds, px, py, sh->weapon);
                }
            }

            /* Step explosions */
            for (uint8_t i = 0; i < DE_MAX_EXPLOS; ++i)
            {
                de_explo_t *ex = &ds->explos[i];
                if (!ex->active) continue;
                ex->rad += 3u;
                if (ex->rad > ex->max_rad)
                    ex->active = 0u;
            }

            /* Check round victory */
            if (winner == 0xFFu)
            {
                if (de_count_alive(ds, 0u) == 0u)      { winner = 1u; round_over_timer = 90u; }
                else if (de_count_alive(ds, 1u) == 0u) { winner = 0u; round_over_timer = 90u; }
            }
            else if (--round_over_timer == 0u)
            {
                winner = 0xFFu;
                de_generate_world(ds);
                sid_play_song(de_songs[tyr_rand16() & 7u]);
            }

            /* Update top HUD banner only when values change (zero flicker!) */
            if (ds->hud_dirty)
            {
                ds->hud_dirty = 0u;
                de_draw_hud(ds);
            }

            /* Sync to lower-border VBlank before copying playfield rows 24..199 (56 KB) */
            sys_wait_tyrian_tick();
            vicx_wait_vblank();
            vicx_dma_run0(VICX_DMA_COPY, VICX_DMA_SRC_VRAM | VICX_DMA_DST_VRAM,
                          VRAM_MENU_BACKDROP + 7680u, VRAM_MENU_SCREEN + 7680u, 56320u, 0u);
            blit_begin_frame();

            /* Draw units + selection indicator + aim crosshair */
            for (uint8_t t = 0; t < 2u; ++t)
            {
                for (uint8_t i = 0; i < ds->unit_count[t]; ++i)
                {
                    const de_unit_t *u = &ds->units[t][i];
                    if (!u->alive) continue;
                    blit_sprite2(u->x, u->y, ds->unit_spr[t][u->type]);

                    /* Selected unit reticle & aim dot */
                    if (i == ds->sel_unit[t])
                    {
                        blit_fill_clip((int16_t)(u->x + 4), (int16_t)(u->y - 4), 4u, 2u,
                                       (t == 1u) ? 239u : 78u);
                        uint8_t ang64 = (uint8_t)(((uint16_t)u->angle * 182u) >> 8);
                        int16_t dx = (int16_t)((tyr_cos8(ang64) * 20) >> 7);
                        int16_t dy = (int16_t)(-((tyr_sin8(ang64) * 20) >> 7));
                        if (t == 1u) dx = -dx;
                        int16_t cx = (int16_t)(u->x + 6 + dx);
                        int16_t cy = (int16_t)(u->y + 5 + dy);
                        blit_fill_clip((int16_t)(cx - 2), cy, 5u, 1u, 15u);
                        blit_fill_clip(cx, (int16_t)(cy - 2), 1u, 5u, 15u);
                    }
                }
            }

            /* Draw active shots + trails */
            for (uint8_t i = 0; i < DE_MAX_SHOTS; ++i)
            {
                const de_shot_t *sh = &ds->shots[i];
                if (!sh->active) continue;
                uint8_t c = de_w_col[sh->weapon];
                for (uint8_t k = 0; k < 3u; ++k)
                    blit_fill_clip(sh->tx[k], sh->ty[k], 2u, 2u, (uint8_t)(c - 4u - k));
                blit_fill_clip((int16_t)((sh->x8 >> 4) - 1), (int16_t)((sh->y8 >> 4) - 1), 3u, 3u, c);
            }

            /* Draw expanding explosions */
            for (uint8_t i = 0; i < DE_MAX_EXPLOS; ++i)
            {
                const de_explo_t *ex = &ds->explos[i];
                if (!ex->active) continue;
                uint8_t r = ex->rad;
                uint8_t col = ex->is_dirt ? 28u : (uint8_t)(239u - ((r >> 2) & 7u));
                blit_fill_clip((int16_t)(ex->x - r), (int16_t)(ex->y - (r >> 1)),
                               (uint16_t)(r << 1), r, col);
                blit_fill_clip((int16_t)(ex->x - (r >> 1)), (int16_t)(ex->y - r),
                               r, (uint16_t)(r << 1), (uint8_t)(col + 1u));
            }

            if (winner != 0xFFu)
                tyr_draw_text_center(160, 86, TYR_FONT_LARGE, TYR_STYLE_GOLD, true,
                                     winner ? "PLAYER 1 WINS!" : (ds->left_ai ? "CPU WINS!" : "PLAYER 2 WINS!"));

            blit_end_frame_flip();
        }
    }

    return APP_MENU;
}
