/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_LOADER ($044000 -> runtime $4000): Dynamic level & player setup for
 * any level across all 4 episodes (tyrian1..4.lvl + tyrian.hdt / Ep 4 DB).
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

SEC_OVL_LOADER static void init_default_player(tyr_player_t *p, uint8_t ship_id,
                                               uint8_t front_port, uint8_t rear_port)
{
    tyr_ship_t   ship;
    tyr_shield_t shld;
    tyr_power_t  pwr;

    memset(p, 0, sizeof(*p));
    tyr_get_ship(ship_id, &ship);
    tyr_get_shield(1u, &shld); /* Structural Field */
    tyr_get_power(1u, &pwr);   /* Standard Generator */

    p->x            = 120;
    p->y            = 140;
    p->last_x       = 120;
    p->last_y       = 140;
    p->armor_max    = ship.dmg;
    p->armor        = ship.dmg;
    p->shield_max   = (uint8_t)(shld.mpwr * 2u);
    if (p->shield_max > 28u) p->shield_max = 28u;
    if (p->shield_max < 10u) p->shield_max = 10u;
    p->shield       = p->shield_max;
    p->is_alive     = 1u;
    p->ship_id      = ship_id;
    p->ship_gr      = ship.shipgraphic;
    p->shield_id    = 1u;
    p->power_id     = 1u;
    p->front_port   = front_port;
    p->front_power  = 1u;
    p->rear_port    = rear_port;
    p->rear_power   = 1u;
    p->power_max    = 60u;
    p->power_level  = 60u;
    p->power_speed  = (pwr.speed > 0) ? (uint8_t)pwr.speed : 2u;
    p->cash         = 0;
    p->score        = 0;
    p->lives        = 3u;
}

SEC_OVL_LOADER static void init_sidekick(uint8_t idx, uint8_t opt_id, const tyr_player_t *p)
{
    g_state.sk.option[idx]   = 0u;
    g_state.sk.wport[idx]    = 0u;
    g_state.sk.repeat[idx]   = 0u;
    g_state.sk.multipos[idx] = 0u;
    g_state.sk.ani_cur[idx]  = 0u;
    if (opt_id == 0u)
        return;

    tyr_option_t opt;
    tyr_get_option(opt_id, &opt);
    g_state.sk.option[idx]   = opt.option;
    g_state.sk.style[idx]    = opt.tr;
    memcpy(&g_state.sk.gr[idx ? 20u : 0u], opt.gr, sizeof(opt.gr));
    g_state.sk.ani[idx]      = (opt.ani > 0u && opt.ani <= 20u) ? opt.ani : 1u;
    g_state.sk.wport[idx]    = opt.wport;
    g_state.sk.wpnum[idx]    = opt.wpnum;
    g_state.sk.x[idx]        = (uint8_t)(p->x + (idx ? 24 : -12));
    g_state.sk.y[idx]        = (uint8_t)(p->y + 8);
}

#define TYR_SAVE_XRAM_FALLBACK 0xFE0000UL

#define UCI_CTRL (*(volatile uint8_t *)0xDF1C)
#define UCI_CMD  (*(volatile uint8_t *)0xDF1D)
#define UCI_RESP (*(volatile uint8_t *)0xDF1E)
#define UCI_STAT (*(volatile uint8_t *)0xDF1F)

SEC_OVL_LOADER static bool loader_uci_load_file(const char *filename, void *data, uint16_t len)
{
    if (!uci_present())
        return false;
    UCI_CTRL = 0x0C;
    if (!uci_open_read(filename))
        return false;

    uint8_t *dst = (uint8_t *)data;
    uint16_t got = 0u;
    while (got < len)
    {
        uint16_t chunk = (uint16_t)((len - got > 256u) ? 256u : (len - got));
        UCI_CMD = 0x01;
        UCI_CMD = 0x04; /* READ_DATA */
        UCI_CMD = (uint8_t)(chunk & 0xFFu);
        UCI_CMD = (uint8_t)(chunk >> 8);
        UCI_CTRL = 0x01;

        uint8_t p = 64u;
        uint16_t spins = 0u;
        for (;;)
        {
            uint8_t st = UCI_CTRL;
            if ((st & 0x31u) != 0x10u && (st & 0x01u) == 0u)
                break;
            if (++spins == 0u && --p == 0u)
            {
                UCI_CTRL = 0x04;
                goto fail_close;
            }
        }
        uint16_t read_now = 0u;
        while ((UCI_CTRL & 0x80u) && got < len)
        {
            dst[got++] = UCI_RESP;
            read_now++;
        }
        while (UCI_CTRL & 0x80u) (void)UCI_RESP;
        while (UCI_CTRL & 0x40u) (void)UCI_STAT;
        if (UCI_CTRL & 0x30u) UCI_CTRL = 0x02;
        if (read_now == 0u)
            break;
    }

fail_close:
    uci_close();
    return got == len;
}

/* Detect a genuine second SID mapped at $D420 (UltiSID2 / 6581 / 8580 / VICE) via
 * Voice 3 ENV3 ($D41C vs $D43C) attack/release transitions. Immune to 8580/UltiSID
 * OSC3 waveform-latch behavior, $D400 mirroring, and unmapped static open bus. */
__attribute__((noinline))
SEC_OVL_LOADER static bool detect_dual_sid_d420(void)
{
    volatile uint8_t *s1 = (volatile uint8_t *)0xD400u;
    volatile uint8_t *s2 = (volatile uint8_t *)0xD420u;

    s2[0x18u] = 0u;
    s1[0x18u] = 0u;

    /* Release both Voice 3 envelopes cleanly to $00 (AD=$00, SR=$00, gate=0) */
    s1[0x13u] = 0x00u; s1[0x14u] = 0x00u; s1[0x12u] = 0x00u;
    s2[0x13u] = 0x00u; s2[0x14u] = 0x00u; s2[0x12u] = 0x00u;
    sys_wait_frame();
    sys_wait_frame();

    /* Gate ON only SID2 Voice 3: instant attack (2 ms) + max sustain ($FF) */
    s2[0x13u] = 0x00u;
    s2[0x14u] = 0xF0u;
    s2[0x12u] = 0x11u;
    sys_wait_frame();
    sys_wait_frame();
    uint8_t e1_on = s1[0x1Cu]; /* SID1 ENV3 ($D41C): stays $00 if independent */
    uint8_t e2_on = s2[0x1Cu]; /* SID2 ENV3 ($D43C): rises to $FF on real SID2 */

    /* Gate OFF SID2 Voice 3: instant release (6 ms) -> must drop back to $00 */
    s2[0x14u] = 0x00u;
    s2[0x12u] = 0x00u;
    sys_wait_frame();
    sys_wait_frame();
    uint8_t e2_off = s2[0x1Cu];

    return (e1_on < 0x10u && e2_on >= 0xE0u && e2_off < 0x10u);
}

SEC_OVL_LOADER_ENTRY bool ovl_loader_load_level(uint8_t episode, uint8_t lvl_num, bool reset_player)
{
    /* Special mode: episode == 0xFF initializes persistent save/options at boot */
    if (episode == 0xFFu)
    {
        memset(&g_save, 0, sizeof(g_save));
        if (loader_uci_load_file("TYRIAN.SAV", &g_save, sizeof(g_save)) && g_save.magic == TYR_SAVE_MAGIC)
            return true;
        reu_read(&g_save, TYR_SAVE_XRAM_FALLBACK, sizeof(g_save));
        if (g_save.magic == TYR_SAVE_MAGIC)
            return true;

        memset(&g_save, 0, sizeof(g_save));
        g_save.magic          = TYR_SAVE_MAGIC;
        g_save.music_on       = 1u;
        g_save.sfx_on         = 1u;
        g_save.dual_sid       = detect_dual_sid_d420() ? 1u : 0u;
        g_save.detail_level   = 2u;
        g_save.show_fps       = 1u;
        g_save.high_scores[0] = 50000UL;
        g_save.high_scores[1] = 40000UL;
        g_save.high_scores[2] = 30000UL;
        g_save.high_scores[3] = 20000UL;
        strcpy(g_save.high_names[0], "The Prime");
        strcpy(g_save.high_names[1], "Transon");
        strcpy(g_save.high_names[2], "Javi");
        strcpy(g_save.high_names[3], "Mantori");
        g_state.joy_all_weapons = 1u;
        return true;
    }

    /* Special mode: episode == 0 loads authentic demo.1..5 (lvl_num = 1..5) */
    if (episode == 0u)
    {
        static const uint32_t demo_xram[5] = {
            TYR_FILE_DEMO_1_XRAM, TYR_FILE_DEMO_2_XRAM, TYR_FILE_DEMO_3_XRAM,
            TYR_FILE_DEMO_4_XRAM, TYR_FILE_DEMO_5_XRAM
        };
        static const uint16_t demo_len[5] = {
            (uint16_t)TYR_FILE_DEMO_1_LEN, (uint16_t)TYR_FILE_DEMO_2_LEN,
            (uint16_t)TYR_FILE_DEMO_3_LEN, (uint16_t)TYR_FILE_DEMO_4_LEN,
            (uint16_t)TYR_FILE_DEMO_5_LEN
        };
        uint8_t di = (lvl_num >= 1u && lvl_num <= 5u) ? (uint8_t)(lvl_num - 1u) : 0u;
        uint8_t hdr[30];
        reu_read(hdr, demo_xram[di], 30u);

        episode = hdr[0];
        lvl_num = hdr[11];
        reset_player = false;

        memset(&g_player[0], 0, sizeof(g_player[0]));
        g_player[0].front_port  = hdr[12];
        g_player[0].rear_port   = hdr[13];
        g_player[0].opt_left    = hdr[15];
        g_player[0].opt_right   = hdr[16];
        g_player[0].power_id    = hdr[17] ? hdr[17] : 1u;
        g_player[0].shield_id   = hdr[21] ? hdr[21] : 1u;
        g_player[0].ship_id     = hdr[23] ? hdr[23] : 1u;
        g_player[0].front_power = hdr[24] ? hdr[24] : 1u;
        g_player[0].rear_power  = hdr[25] ? hdr[25] : 1u;
        g_player[0].is_alive    = 1u;

        g_state.two_player = 0u;
        g_state.game_mode  = GMODE_ARCADE_1P;
        g_state.demo_mode  = 1u;
        g_state.demo_song  = (hdr[29] > 0u) ? (uint8_t)(hdr[29] - 1u) : 0u;
        tyr_srand(0x1995u);
        g_demo_pos  = demo_xram[di] + 30u;
        g_demo_rem  = (uint16_t)(demo_len[di] - 30u);
        g_demo_keys = 0u;
        g_demo_wait = 0u;
        if (g_demo_rem >= 2u)
        {
            uint8_t w[2];
            reu_read(w, g_demo_pos, 2u);
            g_demo_pos += 2u;
            g_demo_rem -= 2u;
            g_demo_wait = (uint16_t)(((uint16_t)w[0] << 8) | w[1]);
        }
    }
    else
    {
        g_state.demo_mode = 0u;
    }

    tyr_level_dir_entry_t lv;
    if (episode < 1u || episode > 4u || lvl_num < 1u || lvl_num > TYR_LEVELS_PER_EP)
        return false;
    {
        uint16_t flat = (uint16_t)((uint16_t)(episode - 1u) * TYR_LEVELS_PER_EP + (uint8_t)(lvl_num - 1u));
        reu_read(&lv, TYR_LEVEL_DIR_XRAM + (uint32_t)flat * sizeof(lv), sizeof(lv));
    }
    if (!lv.valid)
        return false;

    /* Preserve player across levels unless reset_player is true */
    g_state.episode   = episode;
    g_state.level_num = lvl_num;
    g_state.difficulty = 2u; /* Normal */
    g_state.lvl       = lv;

    /* Load this level's 3x72 resolved background tile XRAM addresses (864 B),
     * then classify BG2 & BG3 tiles using g_enemies as a 672-byte scratch buffer:
     *   bit 31 = 100% opaque (use VICX_DMA_COPY & occlude covered BG1 tiles)
     *   addr=0 = 100% transparent (skip blitting completely) */
    reu_read(g_bg_tiles, lv.tiles_xram, sizeof(g_bg_tiles));
    memset(g_bg2_opaque, 0, sizeof(g_bg2_opaque));
    memset(g_bg3_opaque, 0, sizeof(g_bg3_opaque));
    {
        uint8_t *scratch = (uint8_t *)g_enemies;
        for (uint8_t layer = 1u; layer <= 2u; ++layer)
        {
            for (uint8_t slot = 0; slot < 72u; ++slot)
            {
                uint32_t addr = g_bg_tiles[layer][slot];
                if (addr == 0)
                    continue;
                reu_read(scratch, addr, 672u);
                bool has_zero = false;
                bool has_nonzero = false;
                for (uint16_t k = 0; k < 672u; ++k)
                {
                    if (scratch[k] == 0u) has_zero = true;
                    else                  has_nonzero = true;
                    if (has_zero && has_nonzero)
                        break;
                }
                if (!has_nonzero)
                    g_bg_tiles[layer][slot] = 0u;
                else
                {
                    uint8_t fl = 1u; /* bit 0: non-empty; bit 1: 100% opaque */
                    if (!has_zero)
                    {
                        g_bg_tiles[layer][slot] = addr | 0x80000000UL;
                        fl = 3u;
                    }
                    if (layer == 1u) g_bg2_opaque[slot] = fl;
                    else             g_bg3_opaque[slot] = fl;
                }
            }
        }
    }

    /* Reset entity pools */
    memset(g_enemy_avail, 1, sizeof(g_enemy_avail)); /* 1 = slot available (OpenTyrian convention) */
    memset(g_enemies, 0, sizeof(g_enemies));
    memset(g_pshot_avail, 0, sizeof(g_pshot_avail));
    memset(g_eshot_avail, 0, sizeof(g_eshot_avail));
    memset(g_explosions, 0, sizeof(g_explosions));

    /* Load static Sprite2 bank directories & cache presence bitmasks (zero reu_read in gameplay!) */
    asset_get_spr2_bank(TYR_BANK_SHOTS1,     &g_state.bank_shots1);
    asset_get_spr2_bank(TYR_BANK_SHIPS,      &g_state.bank_ships);
    asset_get_spr2_bank(TYR_BANK_POWERUPS,   &g_state.bank_powerups);
    asset_get_spr2_bank(TYR_BANK_COINS,      &g_state.bank_coins);
    asset_get_spr2_bank(TYR_BANK_SHOTS2,      &g_state.bank_shots2);
    asset_get_spr2_bank(TYR_BANK_EXPLOSIONS,  &g_state.bank_explosions);
    asset_get_spr2_bank(TYR_BANK_SHIP_SHADOW, &g_state.bank_ship_shadow);
    asset_cache_spr2_mask(4u,  &g_state.bank_shots1);
    asset_cache_spr2_mask(5u,  &g_state.bank_ships);
    asset_cache_spr2_mask(6u,  &g_state.bank_powerups);
    asset_cache_spr2_mask(7u,  &g_state.bank_coins);
    asset_cache_spr2_mask(8u,  &g_state.bank_shots2);
    asset_cache_spr2_mask(9u,  &g_state.bank_explosions);
    asset_cache_spr2_mask(10u, &g_state.bank_ship_shadow);

    for (uint8_t i = 0; i < 4u; ++i)
    {
        g_state.enemy_bank_ids[i] = 0;
        g_state.enemy_banks[i].table_xram = 0;
        g_state.enemy_banks[i].count = 0;
    }

    /* Initialize scroll positions (Tyrian starts at bottom of maps and scrolls up!) */
    g_state.cur_loc       = 0;
    g_state.event_loc     = 0;
    g_state.map_y         = 292u;
    g_state.map_y2        = 592u;
    g_state.map_y3        = 592u;
    g_state.back_pos      = 0;
    g_state.back_pos2     = 0;
    g_state.back_pos3     = 0;
    g_state.back_move     = 1u;
    g_state.back_move2    = 2u;
    g_state.back_move3    = 3u;
    g_state.map1_delay    = 1u;
    g_state.map1_delay_max = 1u;
    g_state.map2_delay    = 1u;
    g_state.map2_delay_max = 1u;
    g_state.bg2_over      = 1u; /* Authentic Tyrian default (tyrian2.c:757): clouds over ground enemies */
    g_state.bg3_over      = 0u;
    g_state.stop_bg       = 0u;
    g_state.stop_bg_num   = 0u;
    g_state.star_active   = 0u;
    g_state.star_speed    = 1;
    g_state.map_x_ofs     = 0;

    g_state.enemies_active     = 1u;
    g_state.force_events       = 0u;
    g_state.small_enemy_adjust = 0u;
    g_state.end_level          = 0u;
    g_state.really_end_level   = 0u;
    g_state.level_end_timer    = 0u;
    g_state.return_loc         = 0u;
    memset(g_state.global_flags, 0, sizeof(g_state.global_flags));
    g_state.boss_link          = 0u;
    g_state.boss_max_hp        = 0u;
    g_state.boss_cur_hp        = 0u;
    g_state.total_enemies      = 0u;
    g_state.enemies_killed     = 0u;

    tyr_event_win_reset();

    if (reset_player)
    {
        /* Ship 1 = USP Talon, Port 1 = Pulse-Cannon, Port 0 = none */
        init_default_player(&g_player[0], 1u, 1u, 0u);
        g_player[1].is_alive = 0u;
    }
    else
    {
        tyr_apply_player_loadout(&g_player[0]);
        g_player[0].x = g_state.two_player ? 88 : 120;
        g_player[0].y = 140;
        g_player[0].is_alive = 1u;
        g_player[0].exploding_ticks = 0u;
        g_player[0].invuln = 60u;
        g_player[0].shield_flash = 0u;
        if (g_player[0].lives == 0u)
            g_player[0].lives = (g_state.game_mode == GMODE_STORY) ? 1u : 3u;
        if (g_state.two_player)
        {
            tyr_apply_player_loadout(&g_player[1]);
            g_player[1].x = 152;
            g_player[1].y = 140;
            g_player[1].is_alive = 1u;
            g_player[1].exploding_ticks = 0u;
            g_player[1].invuln = 60u;
            g_player[1].shield_flash = 0u;
            if (g_player[1].lives == 0u)
                g_player[1].lives = 3u;
        }
        else
        {
            g_player[1].is_alive = 0u;
            g_player[1].exploding_ticks = 0u;
        }
    }

    /* Cache live sidekick definitions for Player 1 */
    init_sidekick(0u, g_player[0].opt_left,  &g_player[0]);
    init_sidekick(1u, g_player[0].opt_right, &g_player[0]);

    /* Configure Gameplay VRAM mode (double-buffered 264x184 + Layer 1 TILE8 HUD)
     * and load authentic gameplay/HUD Palette 5 (TYR_PIC_03_PAL). */
    vicx_dma_wait();
    VICX_CTRL = 0;
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;
    vicx_dma_fill_vram(VRAM_PLAY_BUF0, PLAY_BUF_BYTES, 0);
    vicx_dma_fill_vram(VRAM_PLAY_BUF1, PLAY_BUF_BYTES, 0);
    vicx_dma_copy_xram_to_vram(TYR_HUD_MAP_XRAM, VRAM_HUD_MAP, 4096u);
    vicx_dma_copy_xram_to_vram(TYR_HUD_TILES_XRAM, VRAM_HUD_TILES, 15488u);
    vicx_set_layer0_bitmap8(VRAM_PLAY_BUF0, PLAY_STRIDE);

    vicx_p0_set(VICX_LAYER1, VICX_STEP_1);
    VICX_P0_DATA = VICX_LMODE_TILE8;
    VICX_P0_DATA = VICX_MAP_W64 | VICX_MAP_H32;
    VICX_P0_DATA = (uint8_t)(VRAM_HUD_MAP & 0xFFu);
    VICX_P0_DATA = (uint8_t)((VRAM_HUD_MAP >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((VRAM_HUD_MAP >> 16) & 0xFFu);
    VICX_P0_DATA = (uint8_t)(VRAM_HUD_TILES & 0xFFu);
    VICX_P0_DATA = (uint8_t)((VRAM_HUD_TILES >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((VRAM_HUD_TILES >> 16) & 0xFFu);
    for (uint8_t z = 0; z < 7u; ++z) VICX_P0_DATA = 0u;

    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((1u << 0) | (3u << 2) | (0u << 4) | (2u << 6));
    vicx_enter_gameplay_state();
    VICX_CTRL = VICX_CTRL_L0 | VICX_CTRL_L1;
    vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint32_t)TYR_PIC_03_PAL * 1024UL));

    return true;
}
