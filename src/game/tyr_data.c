/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident XRAM database accessors, cached lookups, and entity pools.
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/vicx.h"
#include "tyr_assets.h"

#include <string.h>

/* Shared resident BSS entity pools ($A000-$CFFF) */
tyr_game_state_t g_state;
tyr_player_t     g_player[2];
tyr_save_file_t  g_save;
tyr_enemy_t      g_enemies[TYR_MAX_ENEMIES];
uint8_t          g_enemy_avail[TYR_MAX_ENEMIES];
tyr_pshot_t      g_pshots[TYR_MAX_PSHOTS];
uint8_t          g_pshot_avail[TYR_MAX_PSHOTS];
tyr_eshot_t      g_eshots[TYR_MAX_ESHOTS];
uint8_t          g_eshot_avail[TYR_MAX_ESHOTS];
tyr_explosion_t  g_explosions[TYR_MAX_EXPLOSIONS];

/* Staging-area tables ($E000-$FFF0, right after dma_stage[193]) */
__attribute__((section(".staging"))) uint32_t    g_bg_tiles[3][72];
__attribute__((section(".staging"))) uint8_t     g_bg2_opaque[72];
__attribute__((section(".staging"))) uint8_t     g_bg3_opaque[72];
__attribute__((section(".staging"))) uint8_t     g_map1_strip[9][14];
__attribute__((section(".staging"))) uint8_t     g_map2_strip[9][14];
__attribute__((section(".staging"))) uint8_t     g_map3_strip[9][15];
__attribute__((section(".staging"))) tyr_event_t g_event_win[TYR_EVENT_WIN_SIZE];

/* 8-entry direct-mapped enemy animation graphic cache (336 B in .staging)
 * Eliminates mid-frame reu_read() DMA stalls when multiple enemy types animate. */
#define EGR_CACHE_SLOTS 8u
__attribute__((section(".staging"))) static uint16_t egr_cache_id[EGR_CACHE_SLOTS];
__attribute__((section(".staging"))) static uint16_t egr_cache[EGR_CACHE_SLOTS][20];

static const uint8_t shapefile_to_bank[34] = TYR_SHAPEFILE_BANKS;

static uint16_t event_win_base = 0xFFFFu;
static uint16_t cached_edef_id = 0xFFFFu;
static struct {
    tyr_enemy_def_t def;
    uint8_t         guard[16];
} cached_edef_buf;
#define cached_edef (cached_edef_buf.def)

static uint16_t prng_state = 0xACE1u;

static inline bool use_ep4_db(void)
{
    return g_state.episode == 4u;
}

typedef struct {
    uint32_t db0;
    uint32_t db1;
    uint16_t max_id;
    uint8_t  fb;
    uint8_t  sz;
} db_desc_t;

static const db_desc_t db_tbl[6] = {
    { TYR_DB0_WEAPONS_XRAM, TYR_DB1_WEAPONS_XRAM, 780u, 0u, sizeof(tyr_weapon_t) },
    { TYR_DB0_PORTS_XRAM,   TYR_DB1_PORTS_XRAM,    42u, 0u, sizeof(tyr_weapon_port_t) },
    { TYR_DB0_SHIPS_XRAM,   TYR_DB1_SHIPS_XRAM,    13u, 1u, sizeof(tyr_ship_t) },
    { TYR_DB0_SHIELDS_XRAM, TYR_DB1_SHIELDS_XRAM,  10u, 1u, sizeof(tyr_shield_t) },
    { TYR_DB0_POWER_XRAM,   TYR_DB1_POWER_XRAM,     6u, 1u, sizeof(tyr_power_t) },
    { TYR_DB0_OPTIONS_XRAM, TYR_DB1_OPTIONS_XRAM,  30u, 0u, sizeof(tyr_option_t) }
};

__attribute__((noinline))
static void read_db_rec(uint8_t tid, uint16_t id, void *out)
{
    const db_desc_t *d = &db_tbl[tid];
    if (id > d->max_id) id = d->fb;
    uint32_t base = use_ep4_db() ? d->db1 : d->db0;
    /* Max offset across all 6 tables is 780 * 80 = 62,400 (fits in uint16_t!) */
    reu_read(out, base + (uint16_t)(id * d->sz), d->sz);
}

void tyr_get_weapon(uint16_t id, tyr_weapon_t *out)       { read_db_rec(0u, id, out); }
void tyr_get_weapon_port(uint8_t id, tyr_weapon_port_t *out) { read_db_rec(1u, id, out); }
void tyr_get_ship(uint8_t id, tyr_ship_t *out)            { read_db_rec(2u, id, out); }
void tyr_get_shield(uint8_t id, tyr_shield_t *out)        { read_db_rec(3u, id, out); }
void tyr_get_power(uint8_t id, tyr_power_t *out)          { read_db_rec(4u, id, out); }
void tyr_get_option(uint8_t id, tyr_option_t *out)        { read_db_rec(5u, id, out); }

void tyr_get_mission(uint8_t episode, uint8_t mission_idx, tyr_mission_t *out)
{
    if (episode < 1u || episode > 4u || mission_idx >= TYR_MISSIONS_PER_EP)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint16_t flat = (uint16_t)(((uint16_t)(episode - 1u) << 4) + mission_idx);
    uint16_t ofs  = (uint16_t)((flat << 6) + (flat << 4)); /* flat * 80 */
    reu_read(out, TYR_MISSIONS_XRAM + ofs, sizeof(*out));
}

#define TYR_SAVE_XRAM_FALLBACK 0xFE0000UL

bool tyr_save_commit(void)
{
    reu_write(TYR_SAVE_XRAM_FALLBACK, &g_save, sizeof(g_save));
    return uci_save_file("TYRIAN.SAV", &g_save, sizeof(g_save));
}

void tyr_apply_player_loadout(tyr_player_t *p)
{
    union {
        tyr_ship_t   ship;
        tyr_shield_t shld;
        tyr_power_t  pwr;
    } u;
    tyr_get_ship(p->ship_id ? p->ship_id : 1u, &u.ship);
    p->ship_gr     = u.ship.shipgraphic;
    p->armor_max   = (u.ship.dmg > 0u) ? u.ship.dmg : 10u;
    p->armor       = p->armor_max;

    tyr_get_shield(p->shield_id ? p->shield_id : 1u, &u.shld);
    p->shield_max  = (uint8_t)(u.shld.mpwr * 2u);
    if (p->shield_max > 28u) p->shield_max = 28u;
    if (p->shield_max < 8u)  p->shield_max = 8u;
    p->shield      = p->shield_max;

    tyr_get_power(p->power_id ? p->power_id : 1u, &u.pwr);
    p->power_max   = (uint8_t)(40u + u.pwr.power * 8u);
    if (p->power_max > 90u) p->power_max = 90u;
    p->power_level = p->power_max;
    p->power_speed = (u.pwr.speed > 0) ? (uint8_t)u.pwr.speed : 2u;
}

__attribute__((noinline))
static void load_cached_edef(uint16_t id)
{
    if (id != cached_edef_id)
    {
        uint32_t base = use_ep4_db() ? TYR_DB1_ENEMIES_XRAM : TYR_DB0_ENEMIES_XRAM;
        /* Max offset is 850 * 77 = 65,450 (fits in uint16_t!) */
        reu_read(&cached_edef, base + (uint16_t)(id * sizeof(cached_edef)), sizeof(cached_edef));
        cached_edef_id = id;
    }
}

void tyr_get_enemy_def(uint16_t id, tyr_enemy_def_t *out)
{
    if (id > 850u) id = 0u;
    load_cached_edef(id);
    *out = cached_edef;
}

uint16_t tyr_get_enemy_graphic(uint16_t enemy_type, uint8_t cycle_1based)
{
    if (enemy_type > 850u)
        return 0;
    if (cycle_1based < 1u || cycle_1based > 20u)
        cycle_1based = 1u;
    uint8_t slot = (uint8_t)(enemy_type & (EGR_CACHE_SLOTS - 1u));
    uint16_t *row = (uint16_t *)((uint8_t *)egr_cache + ((uint16_t)slot << 5) + ((uint16_t)slot << 3));
    if (egr_cache_id[slot] != enemy_type)
    {
        load_cached_edef(enemy_type);
        memcpy(row, cached_edef.egraphic, sizeof(cached_edef.egraphic));
        egr_cache_id[slot] = enemy_type;
    }
    return row[cycle_1based - 1u];
}

void tyr_event_win_reset(void)
{
    event_win_base = 0xFFFFu;
    cached_edef_id = 0xFFFFu;
    memset(egr_cache_id, 0xFF, sizeof(egr_cache_id));
}

const tyr_event_t *tyr_get_event(uint16_t idx)
{
    if (idx > g_state.lvl.max_event)
        idx = g_state.lvl.max_event;

    if (event_win_base == 0xFFFFu || idx < event_win_base ||
        idx >= (uint16_t)(event_win_base + TYR_EVENT_WIN_SIZE))
    {
        event_win_base = idx;
        uint16_t avail = (uint16_t)((g_state.lvl.max_event + 1u) - event_win_base);
        if (avail > TYR_EVENT_WIN_SIZE)
            avail = TYR_EVENT_WIN_SIZE;
        uint16_t ofs = (uint16_t)((event_win_base << 3) + (event_win_base << 1) + event_win_base);
        uint16_t len = (uint16_t)((avail << 3) + (avail << 1) + avail);
        reu_read(g_event_win, g_state.lvl.events_xram + ofs, len);
    }
    return &g_event_win[idx - event_win_base];
}

void tyr_set_enemy_bank(uint8_t slot, uint8_t shape_file_id)
{
    if (slot >= 4u)
        return;
    g_state.enemy_bank_ids[slot] = shape_file_id;
    uint8_t bank_id = (shape_file_id >= 1u && shape_file_id <= 34u)
        ? shapefile_to_bank[shape_file_id - 1u] : 0xFFu;
    if (bank_id == 0xFFu)
    {
        g_state.enemy_banks[slot].table_xram = 0;
        g_state.enemy_banks[slot].count = 0;
        return;
    }
    asset_get_spr2_bank(bank_id, &g_state.enemy_banks[slot]);
    asset_cache_spr2_mask(slot, &g_state.enemy_banks[slot]);
}

const spr2_bank_info_t *tyr_get_bank_ptr(uint8_t bank_slot)
{
    if (bank_slot > 9u) bank_slot = 9u;
    return &g_state.enemy_banks[bank_slot];
}

void tyr_srand(uint16_t seed)
{
    prng_state = seed ? seed : 0xACE1u;
}

uint16_t tyr_rand16(void)
{
    /* Fast 16-bit Galois LFSR */
    uint16_t lsb = prng_state & 1u;
    prng_state >>= 1;
    if (lsb)
        prng_state ^= 0xB400u;
    return prng_state;
}

uint8_t tyr_rand_mod(uint8_t mod)
{
    if (mod <= 1u)
        return 0;
    return (uint8_t)(tyr_rand16() % mod);
}

/* Quarter-wave sine table (0..63 -> 0..127) */
static const uint8_t qsin[65] = {
      0,   3,   6,   9,  12,  16,  19,  22,  25,  28,  31,  34,  37,  40,  43,  46,
     49,  51,  54,  57,  60,  63,  65,  68,  71,  73,  76,  78,  81,  83,  85,  88,
     90,  92,  94,  96,  98, 100, 102, 104, 106, 107, 109, 111, 112, 113, 115, 116,
    117, 118, 120, 121, 122, 122, 123, 124, 125, 125, 126, 126, 126, 127, 127, 127,
    127
};

int8_t tyr_sin8(uint8_t angle)
{
    uint8_t q = angle >> 6;
    uint8_t i = angle & 63u;
    switch (q)
    {
    case 0: return (int8_t)qsin[i];
    case 1: return (int8_t)qsin[64u - i];
    case 2: return (int8_t)(-(int8_t)qsin[i]);
    default: return (int8_t)(-(int8_t)qsin[64u - i]);
    }
}

int8_t tyr_cos8(uint8_t angle)
{
    return tyr_sin8((uint8_t)(angle + 64u));
}

/* --- Authentic OpenTyrian demo.1..5 keystream decoder (demo.c) --- */

uint32_t g_demo_pos  = 0;
uint16_t g_demo_rem  = 0;
uint16_t g_demo_wait = 0;
uint8_t  g_demo_keys = 0;

bool tyr_demo_step(int8_t *dx, int8_t *dy, bool *firing)
{
    while (g_demo_wait == 0u)
    {
        if (g_demo_rem < 3u)
            return false;
        uint8_t rec[3];
        reu_read(rec, g_demo_pos, 3u);
        g_demo_pos += 3u;
        g_demo_rem -= 3u;
        g_demo_keys = rec[0];
        g_demo_wait = (uint16_t)(((uint16_t)rec[1] << 8) | rec[2]);
    }
    g_demo_wait--;

    *dx = 0;
    *dy = 0;
    if (g_demo_keys & 0x01u) *dy = -4; /* UP */
    if (g_demo_keys & 0x02u) *dy =  4; /* DOWN */
    if (g_demo_keys & 0x04u) *dx = -4; /* LEFT */
    if (g_demo_keys & 0x08u) *dx =  4; /* RIGHT */
    *firing = (g_demo_keys & 0x10u) != 0u; /* FIRE */
    return true;
}
