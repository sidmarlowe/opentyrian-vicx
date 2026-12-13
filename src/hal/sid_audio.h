/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * C64 SID audio subsystem: 50 Hz IRQ-driven single/dual-SID music streamer
 * (playing all 41 pre-converted Tyrian LDS tracks from XRAM via double-buffered
 * 256-byte pages) + 29 synthesized SID SFX patches (zero $D418 digis).
 */
#ifndef HAL_SID_AUDIO_H
#define HAL_SID_AUDIO_H

#include "game/tyr_types.h"
#include <stdbool.h>
#include <stdint.h>

/* Well-known Tyrian song indices (0..40, matching musmast.c) */
#define SONG_BUY_SELL    2u
#define SONG_END_LEVEL   9u
#define SONG_GAME_OVER  10u
#define SONG_TITLE      29u
#define SONG_HIGH_SCORE 33u
#define SONG_NONE       0xFFu

/* Tyrian SFX IDs (1..29, matching sndmast.h) */
#define SFX_NONE             0u
#define SFX_WEAPON_1         1u
#define SFX_WEAPON_2         2u
#define SFX_ENEMY_HIT        3u
#define SFX_EXPLOSION_4      4u
#define SFX_WEAPON_5         5u
#define SFX_WEAPON_6         6u
#define SFX_WEAPON_7         7u
#define SFX_SELECT           8u
#define SFX_EXPLOSION_8      8u
#define SFX_EXPLOSION_9      9u
#define SFX_WEAPON_10       10u
#define SFX_EXPLOSION_11    11u
#define SFX_EXPLOSION_12    12u
#define SFX_WEAPON_13       13u
#define SFX_WEAPON_14       14u
#define SFX_WEAPON_15       15u
#define SFX_SPRING          16u
#define SFX_WARNING         17u
#define SFX_ITEM            18u
#define SFX_HULL_HIT        19u
#define SFX_MACHINE_GUN     20u
#define SFX_SOUL_OF_ZINGLON 21u
#define SFX_EXPLOSION_22    22u
#define SFX_CLINK           23u
#define SFX_CLICK           24u
#define SFX_WEAPON_25       25u
#define SFX_WEAPON_26       26u
#define SFX_SHIELD_HIT      27u
#define SFX_CURSOR          28u
#define SFX_POWERUP         29u

/* Live SID1 ($D400) & SID2 ($D420) voice register shadows (3 voices x 7 regs) */
extern volatile uint8_t sid1_shadow[21];
extern volatile uint8_t sid2_shadow[21];

void    sid_init(void);
void    sid_apply_settings(void);
void    sid_play_song(uint8_t song_id);
void    sid_stop_song(void);
void    sid_service(void);
void    sid_play_sfx(uint8_t sfx_id);
uint8_t sid_current_song(void);
void    sid_get_song_info(uint8_t song_id, tyr_song_entry_t *out);

#endif /* HAL_SID_AUDIO_H */
