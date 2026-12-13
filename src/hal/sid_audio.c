/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * High-level SID audio control: song loading, double-buffered XRAM REU page
 * prefetching (always on main thread), volume/dual-SID config, and SFX dispatch.
 */
#include "hal/sid_audio.h"
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/vicx.h"
#include "tyr_assets.h"

#include <string.h>

#define SID1_REG(r) (*(volatile uint8_t *)(0xD400u + (r)))
#define SID2_REG(r) (*(volatile uint8_t *)(0xD420u + (r)))

extern uint8_t sid_page0[256];
extern uint8_t sid_page1[256];

extern volatile uint8_t sid_is_ntsc;
extern volatile uint8_t sid_music_on;
extern volatile uint8_t sid_dual_flag;
extern volatile uint8_t sid_cur_buf;
extern volatile uint8_t sid_pos;
extern volatile uint8_t sid_wait;
extern volatile uint8_t sid_need_refill;
extern volatile uint8_t sid_sfx_req;
extern volatile uint8_t sid_sfx_prio;
extern volatile uint8_t sid_sfx_timer;
extern volatile uint8_t sid_v2_preempt;
extern volatile uint8_t sid_v5_preempt;
extern const uint8_t    sfx_prio_tab[30];

static uint8_t  cur_song_id   = SONG_NONE;
static uint16_t song_end_page = 0u;
static uint16_t song_loop_pg  = 0u;
static uint16_t prefetch_page = 0u;

static void sid_clear_chip(volatile uint8_t *base)
{
    for (uint8_t i = 0; i < 25u; i++)
        base[i] = 0u;
}

void sid_apply_settings(void)
{
    uint8_t dual = g_save.dual_sid ? 0x80u : 0x00u;
    uint8_t vol  = (g_save.music_on || g_save.sfx_on) ? 15u : 0u;
    /* Enable warm Low-Pass filter (bit 4 = 0x10) on Voice 1 (bass/pad) */
    uint8_t mode_vol = vol ? (uint8_t)(0x10u | vol) : 0u;

    sid_dual_flag = dual;
    /* Order matters: on a Single-SID C64, $D420-$D43F mirrors $D400-$D41F!
     * Muting $D438 BEFORE setting $D418 safely silences SID2 on Dual-SID
     * hardware while preserving SID1 volume on Single-SID hardware. */
    if (!dual)
        SID2_REG(0x18u) = 0u;

    SID1_REG(0x15u) = 0x00u;        /* LP filter cutoff lo */
    SID1_REG(0x16u) = 0x48u;        /* LP filter cutoff hi (warm bass/pad) */
    SID1_REG(0x17u) = 0x22u;        /* resonance 2, route Voice 1 through LP */
    SID1_REG(0x18u) = mode_vol;

    if (dual)
    {
        SID2_REG(0x15u) = 0x00u;
        SID2_REG(0x16u) = 0x58u;
        SID2_REG(0x17u) = 0x17u;    /* gently filter SID2 echo/pad voices */
        SID2_REG(0x18u) = mode_vol;
    }

    if (!g_save.music_on)
    {
        sid_music_on = 0u;
        /* Silence music voices cleanly (gate off) */
        SID1_REG(4u)  &= 0xFEu;
        SID1_REG(11u) &= 0xFEu;
        if (!sid_v2_preempt) SID1_REG(18u) &= 0xFEu;
        if (dual)
        {
            SID2_REG(4u)  &= 0xFEu;
            SID2_REG(11u) &= 0xFEu;
            if (!sid_v5_preempt) SID2_REG(18u) &= 0xFEu;
        }
    }
    else if (cur_song_id != SONG_NONE)
    {
        sid_music_on = 1u;
    }
}

void sid_init(void)
{
    sid_music_on    = 0u;
    sid_need_refill = 0u;
    sid_sfx_req     = 0u;
    sid_sfx_timer   = 0u;
    sid_sfx_prio    = 0u;
    sid_v2_preempt  = 0u;
    sid_v5_preempt  = 0u;
    sid_is_ntsc     = sys_is_pal ? 0u : 1u;
    cur_song_id     = SONG_NONE;

    memset((void *)sid1_shadow, 0, sizeof(sid1_shadow));
    memset((void *)sid2_shadow, 0, sizeof(sid2_shadow));
    sid_clear_chip((volatile uint8_t *)0xD400u);
    if (g_save.dual_sid)
        sid_clear_chip((volatile uint8_t *)0xD420u);
    sid_apply_settings();
}

void sid_get_song_info(uint8_t song_id, tyr_song_entry_t *out)
{
    if (song_id >= TYR_SONG_COUNT)
        song_id = 0u;
    reu_read(out, TYR_SONGS_DIR_XRAM + (uint32_t)song_id * sizeof(tyr_song_entry_t),
             sizeof(tyr_song_entry_t));
}

static uint16_t advance_page(uint16_t pg)
{
    pg++;
    if (pg >= song_end_page)
        pg = song_loop_pg;
    return pg;
}

void sid_stop_song(void)
{
    sid_music_on    = 0u;
    sid_need_refill = 0u;
    cur_song_id     = SONG_NONE;
    SID1_REG(4u)  = 0u;
    SID1_REG(11u) = 0u;
    if (!sid_v2_preempt) SID1_REG(18u) = 0u;
    if (g_save.dual_sid)
    {
        SID2_REG(4u)  = 0u;
        SID2_REG(11u) = 0u;
        if (!sid_v5_preempt) SID2_REG(18u) = 0u;
    }
}

void sid_play_song(uint8_t song_id)
{
    if (song_id >= TYR_SONG_COUNT)
        return;
    if (song_id == cur_song_id && sid_music_on)
        return;

    sid_music_on = 0u;

    /* Silence voices briefly for clean track transition */
    SID1_REG(4u) = 0u; SID1_REG(11u) = 0u;
    if (!sid_v2_preempt) SID1_REG(18u) = 0u;
    if (g_save.dual_sid)
    {
        SID2_REG(4u) = 0u; SID2_REG(11u) = 0u;
        if (!sid_v5_preempt) SID2_REG(18u) = 0u;
    }

    tyr_song_entry_t info;
    sid_get_song_info(song_id, &info);
    if (info.end_page <= info.base_page)
        return;

    song_end_page = info.end_page;
    song_loop_pg  = info.loop_page;

    /* Pre-fetch first two 256-byte pages into $0600 and $0700 */
    uint16_t p0 = info.base_page;
    uint16_t p1 = advance_page(p0);
    prefetch_page = advance_page(p1);

    reu_read(sid_page0, (uint32_t)p0 << 8, 256u);
    reu_read(sid_page1, (uint32_t)p1 << 8, 256u);

    sid_cur_buf     = 0u;
    sid_pos         = 0u;
    sid_wait        = 0u;
    sid_need_refill = 0u;
    cur_song_id     = song_id;

    sid_apply_settings();
    if (g_save.music_on)
        sid_music_on = 1u;
}

void sid_service(void)
{
    if (!sid_need_refill || !sid_music_on)
        return;

    /* Fill the INACTIVE 256-byte page safely on the main thread */
    void *dst = (sid_cur_buf & 0x80u) ? (void *)sid_page0 : (void *)sid_page1;
    reu_read(dst, (uint32_t)prefetch_page << 8, 256u);
    prefetch_page = advance_page(prefetch_page);
    sid_need_refill = 0u;
}

void sid_play_sfx(uint8_t sfx_id)
{
    if (sfx_id == 0u || sfx_id > 29u || !g_save.sfx_on)
        return;

    uint8_t prio = sfx_prio_tab[sfx_id];
    if (sid_sfx_timer != 0u && prio < sid_sfx_prio)
        return;

    __asm__ volatile ("sei");
    sid_sfx_prio = prio;
    sid_sfx_req  = sfx_id;
    __asm__ volatile ("cli");
}

uint8_t sid_current_song(void)
{
    return cur_song_id;
}
