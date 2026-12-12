/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident XRAM database accessors, shared gameplay BSS declarations,
 * sliding event/map buffers, and fixed-point math/PRNG helpers.
 */
#ifndef GAME_TYR_DATA_H
#define GAME_TYR_DATA_H

#include "game/tyr_types.h"

/* Resident shared game state & entity pools */
extern tyr_game_state_t g_state;
extern tyr_player_t     g_player[2];
extern tyr_save_file_t  g_save;
extern tyr_enemy_t      g_enemies[TYR_MAX_ENEMIES];
extern uint8_t          g_enemy_avail[TYR_MAX_ENEMIES];
extern tyr_pshot_t      g_pshots[TYR_MAX_PSHOTS];
extern uint8_t          g_pshot_avail[TYR_MAX_PSHOTS];
extern tyr_eshot_t      g_eshots[TYR_MAX_ESHOTS];
extern uint8_t          g_eshot_avail[TYR_MAX_ESHOTS];
extern tyr_explosion_t  g_explosions[TYR_MAX_EXPLOSIONS];

/* Staging-area buffers ($E000-$FFF0, shared with DMA staging) */
extern uint32_t         g_bg_tiles[3][72];
extern uint8_t          g_bg2_opaque[72];
extern uint8_t          g_bg3_opaque[72];
extern uint8_t          g_map1_strip[9][14];
extern uint8_t          g_map2_strip[9][14];
extern uint8_t          g_map3_strip[9][15];
extern tyr_event_t      g_event_win[TYR_EVENT_WIN_SIZE];

/* XRAM Database accessors (automatically choose Ep 1-3 vs Ep 4 DB) */
void     tyr_get_level_entry(uint8_t episode, uint8_t lvl_num, tyr_level_dir_entry_t *out);
void     tyr_get_weapon(uint16_t id, tyr_weapon_t *out);
void     tyr_get_weapon_port(uint8_t id, tyr_weapon_port_t *out);
void     tyr_get_ship(uint8_t id, tyr_ship_t *out);
void     tyr_get_shield(uint8_t id, tyr_shield_t *out);
void     tyr_get_power(uint8_t id, tyr_power_t *out);
void     tyr_get_option(uint8_t id, tyr_option_t *out);
void     tyr_get_enemy_def(uint16_t id, tyr_enemy_def_t *out);
uint16_t tyr_get_enemy_graphic(uint16_t enemy_type, uint8_t cycle_1based);

/* Episode mission & Data Cube accessors */
void     tyr_get_mission(uint8_t episode, uint8_t mission_idx, tyr_mission_t *out);
void     tyr_get_cube(uint8_t episode, uint8_t cube_id_1based, tyr_cube_t *out);

/* Save / Load persistence (UCI TYRIAN.SAV + XRAM fallback) */
void     tyr_save_init(void);
bool     tyr_save_commit(void);
void     tyr_save_to_slot(uint8_t slot);
bool     tyr_load_from_slot(uint8_t slot);
void     tyr_apply_player_loadout(tyr_player_t *p);

/* Sliding event window (fetches 32 events at a time from XRAM) */
void     tyr_event_win_reset(void);
const tyr_event_t *tyr_get_event(uint16_t idx);

/* Dynamic enemy Sprite2 bank loader (maps 1-based shapeFile ID 1..34 -> XRAM bank) */
void     tyr_set_enemy_bank(uint8_t slot, uint8_t shape_file_id);
const spr2_bank_info_t *tyr_get_bank_ptr(uint8_t bank_slot);

/* Fast deterministic 16-bit PRNG & fixed-point trig */
void     tyr_srand(uint16_t seed);
uint16_t tyr_rand16(void);
uint8_t  tyr_rand_mod(uint8_t mod);
int8_t   tyr_sin8(uint8_t angle);
int8_t   tyr_cos8(uint8_t angle);

/* Authentic demo.1..5 keystream playback */
void     tyr_demo_init(uint32_t xram_pos, uint16_t len);
bool     tyr_demo_step(int8_t *dx, int8_t *dy, bool *firing);

#endif /* GAME_TYR_DATA_H */
