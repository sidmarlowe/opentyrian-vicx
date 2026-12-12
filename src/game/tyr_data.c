/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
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

void tyr_get_level_entry(uint8_t episode, uint8_t lvl_num, tyr_level_dir_entry_t *out)
{
    if (episode < 1u || episode > 4u || lvl_num < 1u || lvl_num > TYR_LEVELS_PER_EP)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint32_t idx = ((uint32_t)(episode - 1u) * TYR_LEVELS_PER_EP) + (uint32_t)(lvl_num - 1u);
    reu_read(out, TYR_LEVEL_DIR_XRAM + idx * sizeof(*out), sizeof(*out));
}

__attribute__((noinline))
static void read_db_rec(void *out, uint32_t db0, uint32_t db1,
                        uint16_t id, uint16_t max_id, uint8_t fallback_id, uint8_t sz)
{
    if (id > max_id) id = fallback_id;
    uint32_t base = use_ep4_db() ? db1 : db0;
    reu_read(out, base + (uint32_t)id * sz, sz);
}

void tyr_get_weapon(uint16_t id, tyr_weapon_t *out)
{
    read_db_rec(out, TYR_DB0_WEAPONS_XRAM, TYR_DB1_WEAPONS_XRAM, id, 780u, 0u, sizeof(*out));
}

void tyr_get_weapon_port(uint8_t id, tyr_weapon_port_t *out)
{
    read_db_rec(out, TYR_DB0_PORTS_XRAM, TYR_DB1_PORTS_XRAM, id, 42u, 0u, sizeof(*out));
}

void tyr_get_ship(uint8_t id, tyr_ship_t *out)
{
    read_db_rec(out, TYR_DB0_SHIPS_XRAM, TYR_DB1_SHIPS_XRAM, id, 13u, 1u, sizeof(*out));
}

void tyr_get_shield(uint8_t id, tyr_shield_t *out)
{
    read_db_rec(out, TYR_DB0_SHIELDS_XRAM, TYR_DB1_SHIELDS_XRAM, id, 10u, 1u, sizeof(*out));
}

void tyr_get_power(uint8_t id, tyr_power_t *out)
{
    read_db_rec(out, TYR_DB0_POWER_XRAM, TYR_DB1_POWER_XRAM, id, 6u, 1u, sizeof(*out));
}

void tyr_get_option(uint8_t id, tyr_option_t *out)
{
    read_db_rec(out, TYR_DB0_OPTIONS_XRAM, TYR_DB1_OPTIONS_XRAM, id, 30u, 0u, sizeof(*out));
}

void tyr_get_mission(uint8_t episode, uint8_t mission_idx, tyr_mission_t *out)
{
    if (episode < 1u || episode > 4u || mission_idx >= TYR_MISSIONS_PER_EP)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint32_t idx = ((uint32_t)(episode - 1u) * TYR_MISSIONS_PER_EP) + mission_idx;
    reu_read(out, TYR_MISSIONS_XRAM + idx * sizeof(*out), sizeof(*out));
}

void tyr_get_cube(uint8_t episode, uint8_t cube_id_1based, tyr_cube_t *out)
{
    if (episode < 1u || episode > 4u || cube_id_1based < 1u || cube_id_1based > TYR_CUBES_PER_EP)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint32_t idx = ((uint32_t)(episode - 1u) * TYR_CUBES_PER_EP) + (uint32_t)(cube_id_1based - 1u);
    reu_read(out, TYR_CUBES_XRAM + idx * sizeof(*out), sizeof(*out));
}

#define TYR_SAVE_XRAM_FALLBACK 0xFE0000UL

void tyr_save_init(void)
{
    memset(&g_save, 0, sizeof(g_save));
    if (uci_load_file("TYRIAN.SAV", &g_save, sizeof(g_save)) && g_save.magic == TYR_SAVE_MAGIC)
        return;
    reu_read(&g_save, TYR_SAVE_XRAM_FALLBACK, sizeof(g_save));
    if (g_save.magic == TYR_SAVE_MAGIC)
        return;

    /* Fresh default config & high scores */
    memset(&g_save, 0, sizeof(g_save));
    g_save.magic        = TYR_SAVE_MAGIC;
    g_save.music_on     = 1u;
    g_save.sfx_on       = 1u;
    g_save.dual_sid     = 0u;
    g_save.detail_level = 2u;
    g_save.high_scores[0] = 50000UL;
    g_save.high_scores[1] = 40000UL;
    g_save.high_scores[2] = 30000UL;
    g_save.high_scores[3] = 20000UL;
}

bool tyr_save_commit(void)
{
    reu_write(TYR_SAVE_XRAM_FALLBACK, &g_save, sizeof(g_save));
    return uci_save_file("TYRIAN.SAV", &g_save, sizeof(g_save));
}

void tyr_apply_player_loadout(tyr_player_t *p)
{
    tyr_ship_t   ship;
    tyr_shield_t shld;
    tyr_power_t  pwr;
    tyr_get_ship(p->ship_id ? p->ship_id : 1u, &ship);
    tyr_get_shield(p->shield_id ? p->shield_id : 1u, &shld);
    tyr_get_power(p->power_id ? p->power_id : 1u, &pwr);

    p->ship_gr     = ship.shipgraphic;
    p->armor_max   = (ship.dmg > 0u) ? ship.dmg : 10u;
    p->armor       = p->armor_max;
    p->shield_max  = (uint8_t)(shld.mpwr * 2u);
    if (p->shield_max > 28u) p->shield_max = 28u;
    if (p->shield_max < 8u)  p->shield_max = 8u;
    p->shield      = p->shield_max;
    p->power_max   = (uint8_t)(40u + pwr.power * 8u);
    if (p->power_max > 90u) p->power_max = 90u;
    p->power_level = p->power_max;
    p->power_speed = (pwr.speed > 0) ? (uint8_t)pwr.speed : 2u;
}

void tyr_save_to_slot(uint8_t slot)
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

    tyr_mission_t m;
    tyr_get_mission(g_state.episode, g_state.mission_idx, &m);
    memcpy(s->label, m.name, 15u);
    s->label[15] = '\0';
    (void)tyr_save_commit();
}

bool tyr_load_from_slot(uint8_t slot)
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
    tyr_apply_player_loadout(p);
    return true;
}

__attribute__((noinline))
static void load_cached_edef(uint16_t id)
{
    if (id != cached_edef_id)
    {
        uint32_t base = use_ep4_db() ? TYR_DB1_ENEMIES_XRAM : TYR_DB0_ENEMIES_XRAM;
        reu_read(&cached_edef, base + (uint32_t)id * sizeof(cached_edef), sizeof(cached_edef));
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
    load_cached_edef(enemy_type);
    if (cycle_1based < 1u || cycle_1based > 20u)
        cycle_1based = 1u;
    return cached_edef.egraphic[cycle_1based - 1u];
}

void tyr_event_win_reset(void)
{
    event_win_base = 0xFFFFu;
    cached_edef_id = 0xFFFFu;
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
        reu_read(g_event_win,
                 g_state.lvl.events_xram + (uint32_t)event_win_base * sizeof(tyr_event_t),
                 (uint16_t)(avail * sizeof(tyr_event_t)));
    }
    return &g_event_win[idx - event_win_base];
}

void tyr_set_enemy_bank(uint8_t slot, uint8_t shape_file_id)
{
    if (slot >= 4u)
        return;
    g_state.enemy_bank_ids[slot] = shape_file_id;
    if (shape_file_id == 0u || shape_file_id > 34u)
    {
        g_state.enemy_banks[slot].table_xram = 0;
        g_state.enemy_banks[slot].count = 0;
        return;
    }
    uint8_t bank_id = shapefile_to_bank[shape_file_id - 1u];
    if (bank_id == 0xFFu)
    {
        g_state.enemy_banks[slot].table_xram = 0;
        g_state.enemy_banks[slot].count = 0;
        return;
    }
    asset_get_spr2_bank(bank_id, &g_state.enemy_banks[slot]);
}

const spr2_bank_info_t *tyr_get_bank_ptr(uint8_t bank_slot)
{
    if (bank_slot < 4u)
        return &g_state.enemy_banks[bank_slot];
    if (bank_slot == 4u)
        return &g_state.bank_shots1;
    if (bank_slot == 5u)
        return &g_state.bank_ships;
    if (bank_slot == 6u)
        return &g_state.bank_powerups;
    if (bank_slot == 7u)
        return &g_state.bank_coins;
    if (bank_slot == 8u)
        return &g_state.bank_shots2;
    return &g_state.bank_explosions;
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

static uint32_t demo_pos = 0;
static uint16_t demo_rem = 0;
static uint16_t demo_wait = 0;
static uint8_t  demo_keys = 0;

void tyr_demo_init(uint32_t xram_pos, uint16_t len)
{
    demo_pos  = xram_pos;
    demo_rem  = len;
    demo_keys = 0u;
    demo_wait = 0u;
    if (demo_rem >= 2u)
    {
        uint8_t w[2];
        reu_read(w, demo_pos, 2u);
        demo_pos += 2u;
        demo_rem -= 2u;
        demo_wait = (uint16_t)(((uint16_t)w[0] << 8) | w[1]);
    }
}

bool tyr_demo_step(int8_t *dx, int8_t *dy, bool *firing)
{
    while (demo_wait == 0u)
    {
        if (demo_rem < 3u)
            return false;
        uint8_t rec[3];
        reu_read(rec, demo_pos, 3u);
        demo_pos += 3u;
        demo_rem -= 3u;
        demo_keys = rec[0];
        demo_wait = (uint16_t)(((uint16_t)rec[1] << 8) | rec[2]);
    }
    demo_wait--;

    *dx = 0;
    *dy = 0;
    if (demo_keys & 0x01u) *dy = -4; /* UP */
    if (demo_keys & 0x02u) *dy =  4; /* DOWN */
    if (demo_keys & 0x04u) *dx = -4; /* LEFT */
    if (demo_keys & 0x08u) *dx =  4; /* RIGHT */
    *firing = (demo_keys & 0x10u) != 0u; /* FIRE */
    return true;
}
