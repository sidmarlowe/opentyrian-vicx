/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Packed XRAM database structs (matching tools/tyr_pack.py byte-for-byte)
 * and compacted C64 runtime entity structs.
 */
#ifndef GAME_TYR_TYPES_H
#define GAME_TYR_TYPES_H

#include "hal/vicx_blit.h"

#include <stdbool.h>
#include <stdint.h>

/* --- XRAM Packed Database Records (exact binary layout) --- */

typedef struct __attribute__((packed)) {
    uint16_t drain;
    uint8_t  shotrepeat;
    uint8_t  multi;
    uint16_t weapani;
    uint8_t  max;
    uint8_t  tx, ty, aim;
    uint8_t  attack[8];
    uint8_t  del[8];
    int8_t   sx[8];
    int8_t   sy[8];
    int8_t   bx[8];
    int8_t   by[8];
    uint16_t sg[8];
    int8_t   acceleration;
    int8_t   accelerationx;
    uint8_t  circlesize;
    uint8_t  sound;
    uint8_t  trail;
    uint8_t  shipblastfilter;
} tyr_weapon_t;
_Static_assert(sizeof(tyr_weapon_t) == 80, "tyr_weapon_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint8_t  opnum;
    uint16_t op[2][11];
    uint16_t cost;
    uint16_t itemgraphic;
    uint16_t poweruse;
} tyr_weapon_port_t;
_Static_assert(sizeof(tyr_weapon_port_t) == 82, "tyr_weapon_port_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint16_t itemgraphic;
    uint8_t  pwr;
    uint8_t  stype;
    uint16_t wpn;
} tyr_special_t;
_Static_assert(sizeof(tyr_special_t) == 37, "tyr_special_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint16_t itemgraphic;
    uint8_t  power;
    int8_t   speed;
    uint16_t cost;
} tyr_power_t;
_Static_assert(sizeof(tyr_power_t) == 37, "tyr_power_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint16_t shipgraphic;
    uint16_t itemgraphic;
    uint8_t  ani;
    int8_t   spd;
    uint8_t  dmg;
    uint16_t cost;
    uint8_t  bigshipgraphic;
} tyr_ship_t;
_Static_assert(sizeof(tyr_ship_t) == 41, "tyr_ship_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint8_t  pwr;
    uint16_t itemgraphic;
    uint16_t cost;
    uint8_t  tr;
    uint8_t  option;
    int8_t   opspd;
    uint8_t  ani;
    uint16_t gr[20];
    uint8_t  wport;
    uint16_t wpnum;
    uint8_t  ammo;
    uint8_t  stop;
    uint8_t  icongr;
} tyr_option_t;
_Static_assert(sizeof(tyr_option_t) == 86, "tyr_option_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[31];
    uint8_t  tpwr;
    uint8_t  mpwr;
    uint16_t itemgraphic;
    uint16_t cost;
} tyr_shield_t;
_Static_assert(sizeof(tyr_shield_t) == 37, "tyr_shield_t size mismatch");

typedef struct __attribute__((packed)) {
    uint8_t  ani;
    uint8_t  tur[3];
    uint8_t  freq[3];
    int8_t   xmove;
    int8_t   ymove;
    int8_t   xaccel;
    int8_t   yaccel;
    int8_t   xcaccel;
    int8_t   ycaccel;
    int16_t  startx;
    int16_t  starty;
    int8_t   startxc;
    int8_t   startyc;
    uint8_t  armor;
    uint8_t  esize;
    uint16_t egraphic[20];
    uint8_t  explosiontype;
    uint8_t  animate;
    uint8_t  shapebank;
    int8_t   xrev;
    int8_t   yrev;
    uint16_t dgr;
    int8_t   dlevel;
    int8_t   dani;
    uint8_t  elaunchfreq;
    uint16_t elaunchtype;
    int16_t  value;
    uint16_t eenemydie;
} tyr_enemy_def_t;
_Static_assert(sizeof(tyr_enemy_def_t) == 77, "tyr_enemy_def_t size mismatch");

typedef struct __attribute__((packed)) {
    uint16_t eventtime;
    uint8_t  eventtype;
    int16_t  eventdat;
    int16_t  eventdat2;
    int8_t   eventdat3;
    int8_t   eventdat5;
    int8_t   eventdat6;
    uint8_t  eventdat4;
} tyr_event_t;
_Static_assert(sizeof(tyr_event_t) == 11, "tyr_event_t size mismatch");

typedef struct __attribute__((packed)) {
    uint32_t tiles_xram;
    uint32_t map1_xram;
    uint32_t map2_xram;
    uint32_t map3_xram;
    uint32_t events_xram;
    uint32_t enemies_xram;
    uint16_t map_x;
    uint16_t map_x2;
    uint16_t map_x3;
    uint16_t max_event;
    uint16_t enemy_max;
    uint8_t  shape_idx;
    uint8_t  valid;
} tyr_level_dir_entry_t;
_Static_assert(sizeof(tyr_level_dir_entry_t) == 36, "tyr_level_dir_entry_t size mismatch");

typedef struct __attribute__((packed)) {
    char     name[24];
    uint8_t  lvl_file_num;
    uint8_t  song_id;
    uint8_t  cubes[4];
    uint8_t  cube_count;
    uint8_t  ships[4];
    uint8_t  front[8];
    uint8_t  rear[6];
    uint8_t  shield[4];
    uint8_t  power[4];
    uint8_t  opt_left[6];
    uint8_t  opt_right[6];
    uint8_t  alt_idx;
    uint8_t  next_idx;
    uint8_t  valid;
    uint8_t  origin_planet; /* 1..21 origin planet from ]G[ */
    uint8_t  dest_planet;   /* 1..21 primary destination planet from ]G[ */
    uint8_t  alt_planet;    /* 1..21 branch destination planet (0 = none) */
    uint8_t  reserved[5];
} tyr_mission_t;
_Static_assert(sizeof(tyr_mission_t) == 80, "tyr_mission_t size mismatch");

typedef struct __attribute__((packed)) {
    uint8_t  face_id;
    char     title[32];
    char     body[351];
} tyr_cube_t;
_Static_assert(sizeof(tyr_cube_t) == 384, "tyr_cube_t size mismatch");

/* Persistent save slot + high scores + user options (saved to TYRIAN.SAV via UCI) */
#define TYR_SAVE_SLOTS      6u
#define TYR_SAVE_MAGIC      0x54595232UL /* "TYR2" */

typedef struct __attribute__((packed)) {
    uint8_t  used;
    uint8_t  episode;
    uint8_t  mission_idx;
    uint8_t  difficulty;
    uint8_t  ship_id;
    uint8_t  front_port;
    uint8_t  front_power;
    uint8_t  rear_port;
    uint8_t  rear_power;
    uint8_t  shield_id;
    uint8_t  power_id;
    uint8_t  opt_left;
    uint8_t  opt_right;
    uint8_t  reserved;
    uint32_t cash;
    uint32_t score;
    char     label[16];
} tyr_save_slot_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  music_on;
    uint8_t  sfx_on;
    uint8_t  dual_sid;
    uint8_t  detail_level;
    uint8_t  show_fps;
    uint32_t high_scores[4]; /* per episode */
    char     high_names[4][12];
    tyr_save_slot_t slots[TYR_SAVE_SLOTS];
} tyr_save_file_t;

/* Top-level flow actions returned by OVL_MENU / OVL_SHOP / OVL_PLAY */
typedef enum {
    APP_MENU      = 0,
    APP_SHOP      = 1,
    APP_PLAY      = 2,
    APP_DESTRUCT  = 3,
    APP_JUKEBOX   = 4,
    APP_CREDITS   = 5,
    APP_ENDING    = 6,
    APP_DEMO      = 7
} app_state_t;

typedef enum {
    GMODE_STORY       = 0,
    GMODE_ARCADE_1P   = 1,
    GMODE_ARCADE_2P   = 2,
    GMODE_SUPER_ARC   = 3
} game_mode_t;

/* --- Compacted C64 Runtime Entity Structs --- */

#define TYR_MAX_ENEMIES     100u
#define TYR_MAX_PSHOTS      64u
#define TYR_MAX_ESHOTS      60u
#define TYR_MAX_EXPLOSIONS  64u
#define TYR_EVENT_WIN_SIZE  32u

/* Enemy flags bitmask */
#define ENF_DAMAGED         0x01u
#define ENF_GROUND          0x02u
#define ENF_SCOREITEM       0x04u
#define ENF_SPECIAL         0x08u
#define ENF_SETTO           0x10u
#define ENF_EDAMAGED        0x20u

typedef struct {
    int16_t  ex, ey;
    int8_t   exc, eyc;
    int8_t   exca, eyca;
    int8_t   excc, exccw;
    uint8_t  exccwmax;
    int8_t   exccadd;
    int8_t   eycc, eyccw;
    uint8_t  eyccwmax;
    int8_t   eyccadd;
    int8_t   exrev, eyrev;
    int8_t   fixedmovey;
    uint8_t  armorleft;
    uint8_t  size;          /* 0 = 12x14, 1 = 24x28 (2x2) */
    uint8_t  linknum;
    uint8_t  ani;
    uint8_t  aniactive;
    uint8_t  animin;
    uint8_t  animax;
    uint8_t  aniwhenfire;
    uint8_t  enemycycle;
    uint8_t  bank_slot;     /* 0..3 enemy bank, 4..8 static sheet (8..12) */
    uint8_t  cached_cycle;  /* cycle corresponding to cur_gr (0 = uncached) */
    uint8_t  explonum;
    uint8_t  launchwait;
    uint8_t  launchfreq;
    uint8_t  xaccel, yaccel;
    uint8_t  eshotwait[3];
    uint16_t cur_gr;        /* cached egraphic[cached_cycle-1] */
    uint8_t  freq[3];
    uint8_t  tur[3];
    uint16_t enemytype;
    int16_t  evalue;
    uint16_t edgr;
    uint16_t launchtype;
    uint16_t enemydie;
    int8_t   edlevel, edani;
    uint8_t  flags;
    uint8_t  flagnum;
    int8_t   mapoffset;
} tyr_enemy_t;

typedef struct {
    int16_t  x, y;
    int8_t   xm, ym;
    int8_t   xc, yc;
    int8_t   devx, dirx;
    int8_t   devy, diry;
    uint8_t  cirx, ciry;
    uint8_t  complicated;
    uint8_t  trail;
    uint16_t gr;
    uint8_t  ani, animax;
    uint8_t  dmg;
    uint8_t  blast_filter;
    uint8_t  chain;
    uint8_t  player_num;
    uint8_t  aim_enemy;
    uint8_t  aim_delay, aim_delay_max;
} tyr_pshot_t;

typedef struct {
    int16_t  sx, sy;
    int8_t   sxm, sym;
    int8_t   sxc, syc;
    uint8_t  tx, ty;
    uint16_t sgr;
    uint8_t  sdmg;
    uint8_t  duration;
    uint8_t  animate;
    uint8_t  animax;
} tyr_eshot_t;

typedef struct {
    uint8_t  ttl;
    int16_t  x, y;
    uint16_t sprite;
    int8_t   delta_y;
    uint8_t  flags; /* bit 0: fixedPosition, bit 1: followPlayer */
} tyr_explosion_t;

typedef struct {
    int16_t  x, y;
    int16_t  last_x, last_y;
    int8_t   x_vel, y_vel;
    uint8_t  armor;
    uint8_t  armor_max;
    uint8_t  shield;
    uint8_t  shield_max;
    uint8_t  shield_tpwr;
    uint8_t  shield_wait;
    uint8_t  shield_flash;
    uint8_t  invuln;
    uint8_t  is_alive;
    uint8_t  lives;
    uint8_t  exploding_ticks;
    uint8_t  ship_id;
    uint16_t ship_gr;
    uint8_t  shield_id;
    uint8_t  power_id;
    uint8_t  opt_left;
    uint8_t  opt_right;
    uint8_t  special_id;
    uint8_t  special_repeat;
    uint8_t  front_port;
    uint8_t  front_power;   /* 1..11 */
    uint8_t  rear_port;
    uint8_t  rear_power;    /* 1..11 */
    uint8_t  rear_mode;     /* 0 or 1 */
    uint8_t  front_repeat;
    uint8_t  rear_repeat;
    uint8_t  front_multipos;
    uint8_t  rear_multipos;
    uint8_t  power_level;   /* generator bar 0..90 */
    uint8_t  power_max;
    uint8_t  power_speed;
    uint32_t cash;
    uint32_t score;
} tyr_player_t;

/* Live sidekick Structure-of-Arrays (2 slots: 0=left, 1=right) for compact 6502 indexing */
typedef struct {
    uint8_t  x[2];
    uint8_t  y[2];
    uint16_t gr[40];        /* [0..19] = left sidekick, [20..39] = right sidekick */
    uint16_t wpnum[2];
    uint8_t  option[2];     /* >0 = active sprite (1=loop ani, 2=fire ani) */
    uint8_t  style[2];      /* opt.tr: 0=wing, 1=trail, 2=front, 3/4=orbit */
    uint8_t  wport[2];      /* >0 = fires wpnum */
    uint8_t  ani[2];
    uint8_t  ani_cur[2];
    uint8_t  repeat[2];
    uint8_t  multipos[2];
} tyr_sidekicks_t;

typedef struct {
    uint8_t  episode;       /* 1..4 */
    uint8_t  mission_idx;   /* 0..15 index into episode mission table */
    uint8_t  level_num;     /* 1-based lvlFileNum */
    uint8_t  difficulty;    /* 1..5 */
    uint8_t  two_player;
    uint8_t  game_mode;     /* game_mode_t */

    tyr_level_dir_entry_t lvl;

    /* Background scroll state */
    uint16_t cur_loc;
    uint16_t event_loc;     /* 0-based next event index */
    uint16_t map_y, map_y2, map_y3;
    uint8_t  back_pos, back_pos2, back_pos3;
    uint8_t  back_move, back_move2, back_move3;
    uint8_t  map1_delay, map1_delay_max;
    uint8_t  map2_delay, map2_delay_max;
    uint8_t  bg2_over;
    uint8_t  bg3_over;
    uint8_t  stop_bg;
    uint8_t  stop_bg_num;
    uint8_t  star_active;
    int8_t   star_speed;
    int16_t  map_x_ofs;

    /* Level flags & state */
    uint8_t  enemies_active;
    uint8_t  force_events;
    uint8_t  small_enemy_adjust;
    uint8_t  end_level;
    uint8_t  really_end_level;
    uint8_t  level_end_timer;
    uint16_t return_loc;
    uint8_t  global_flags[10];
    uint8_t  boss_link;     /* linknum of tracked boss (0 = none) */
    uint8_t  boss_max_hp;
    uint8_t  boss_cur_hp;
    uint16_t total_enemies;
    uint16_t enemies_killed;

    /* Active Sprite2 banks: 4 dynamic enemy banks (0..3) + 6 static banks (4..9) contiguous */
    spr2_bank_info_t enemy_banks[4];
    spr2_bank_info_t bank_shots1;       /* slot 4: sheet 8 */
    spr2_bank_info_t bank_ships;        /* slot 5: sheet 9 */
    spr2_bank_info_t bank_powerups;     /* slot 6: sheet 10 */
    spr2_bank_info_t bank_coins;        /* slot 7: sheet 11 */
    spr2_bank_info_t bank_shots2;       /* slot 8: sheet 12 */
    spr2_bank_info_t bank_explosions;   /* slot 9: newsh6 */
    spr2_bank_info_t bank_ship_shadow;  /* 50%-dithered ship shadows */
    uint8_t          enemy_bank_ids[4]; /* 1-based shapeFile IDs */

    /* Demo playback state (demo.1..5) & UX/flow flags */
    uint8_t  demo_mode;
    uint8_t  demo_num;
    uint8_t  demo_song;
    uint8_t  joy_all_weapons; /* 0 = Regular (Front+Rear), 1 = ALL (Front+Rear+Sidekicks+Special) */
    uint8_t  just_cleared;    /* 1 = show Mission Debrief & branch picker in OVL_SHOP */
    uint8_t  new_highscore;   /* 1..4 = episode+1 awaiting pilot name entry in OVL_MENU */

    /* Live sidekicks for Player 1 (opt_left, opt_right) */
    tyr_sidekicks_t sk;
} tyr_game_state_t;

/* SID music directory entry packed in XRAM (40 bytes) */
typedef struct {
    uint16_t base_page;     /* XRAM start address >> 8 */
    uint16_t end_page;      /* XRAM exclusive end page */
    uint16_t loop_page;     /* XRAM loop target page */
    uint16_t frames;        /* total song length in 50 Hz frames */
    char     title[32];     /* NUL-terminated song title */
} tyr_song_entry_t;

_Static_assert(sizeof(tyr_song_entry_t) == 40, "tyr_song_entry_t size");

#endif /* GAME_TYR_TYPES_H */
