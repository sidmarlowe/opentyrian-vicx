/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_PLAY ($034000 -> runtime $4000): Phase 2 live Episode 1 Level 1
 * 3-layer parallax scrolling + sprite + writable Layer 1 HUD benchmark.
 */
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <stdint.h>

/* Cached E1L1 tile XRAM addresses (3 layers x 72 slots = 864 bytes in resident BSS) */
static uint32_t bg_tiles[3][72];

/* Sliding 9-row map strips in resident BSS (fetched from XRAM only when mapY steps) */
static uint8_t  map1_strip[9][14];
static uint8_t  map2_strip[9][14];
static uint8_t  map3_strip[9][15];

/* Cached sprite XRAM addresses for ships, shots, enemies, and explosions */
static uint32_t ship_spr[4];
static uint32_t shot_spr[4];
static uint32_t enemy_spr[4][4];
static uint32_t explo_spr[6];

static uint16_t map1_cached_row = 0xFFFFu;
static uint16_t map2_cached_row = 0xFFFFu;
static uint16_t map3_cached_row = 0xFFFFu;

SEC_OVL_PLAY static void fetch_map1_strip(uint16_t top_row)
{
    if (top_row == map1_cached_row)
        return;
    map1_cached_row = top_row;
    if (top_row + 9u <= 300u)
    {
        reu_read(map1_strip, TYR_E1L1_MAP1_XRAM + ((uint32_t)top_row * 14u), 9u * 14u);
    }
    else
    {
        for (uint8_t r = 0; r < 9u; ++r)
        {
            uint16_t rr = (uint16_t)((top_row + r) % 300u);
            reu_read(map1_strip[r], TYR_E1L1_MAP1_XRAM + ((uint32_t)rr * 14u), 14u);
        }
    }
}

SEC_OVL_PLAY static void fetch_map2_strip(uint16_t top_row)
{
    if (top_row == map2_cached_row)
        return;
    map2_cached_row = top_row;
    if (top_row + 9u <= 600u)
    {
        reu_read(map2_strip, TYR_E1L1_MAP2_XRAM + ((uint32_t)top_row * 14u), 9u * 14u);
    }
    else
    {
        for (uint8_t r = 0; r < 9u; ++r)
        {
            uint16_t rr = (uint16_t)((top_row + r) % 600u);
            reu_read(map2_strip[r], TYR_E1L1_MAP2_XRAM + ((uint32_t)rr * 14u), 14u);
        }
    }
}

SEC_OVL_PLAY static void fetch_map3_strip(uint16_t top_row)
{
    if (top_row == map3_cached_row)
        return;
    map3_cached_row = top_row;
    if (top_row + 9u <= 600u)
    {
        reu_read(map3_strip, TYR_E1L1_MAP3_XRAM + ((uint32_t)top_row * 15u), 9u * 15u);
    }
    else
    {
        for (uint8_t r = 0; r < 9u; ++r)
        {
            uint16_t rr = (uint16_t)((top_row + r) % 600u);
            reu_read(map3_strip[r], TYR_E1L1_MAP3_XRAM + ((uint32_t)rr * 15u), 15u);
        }
    }
}

SEC_OVL_PLAY static void draw_bg_layer(uint8_t layer, uint8_t cols, int16_t x_ofs, int16_t y_ofs)
{
    for (uint8_t r = 0; r < 8u; ++r)
    {
        int16_t py = (int16_t)(r * 28) - 28 + y_ofs;
        if (py >= PLAY_H)
            break;
        if (py + 28 <= 0)
            continue;

        for (uint8_t c = 0; c < cols; ++c)
        {
            int16_t px = (int16_t)(c * 24) - 24 + x_ofs;
            if (px >= PLAY_W)
                break;
            if (px + 24 <= 0)
                continue;

            uint8_t slot;
            if (layer == 0u)      slot = map1_strip[r][c];
            else if (layer == 1u) slot = map2_strip[r][c];
            else                  slot = map3_strip[r][c];

            if (slot >= 72u)
                continue;

            uint32_t addr = bg_tiles[layer][slot];
            if (addr == 0)
                continue;

            if (layer == 0u)
                blit_tile24x28_opaque(px, py, addr);
            else
                blit_tile24x28_masked(px, py, addr);
        }
    }
}

SEC_OVL_PLAY static void draw_hud_bar(uint16_t x, uint16_t bottom_y, uint8_t val, uint8_t col_base)
{
    /* Draw segmented vertical bar matching Tyrian's JE_dBar3 aesthetic */
    for (uint8_t i = 0; i < val; ++i)
    {
        uint16_t y = (uint16_t)(bottom_y - (uint16_t)i * 2u);
        uint8_t c = (uint8_t)(col_base + 11u);
        hud_fill_rect(x, y, 8u, 1u, c);
    }
}

SEC_OVL_PLAY static void load_demo_sprites(void)
{
    spr2_bank_info_t bank;

    /* Player ship (USP Talon, center frame: 2x2 at indices 5, 6, 24, 25 in spriteSheet9) */
    asset_get_spr2_bank(TYR_BANK_SHIPS, &bank);
    ship_spr[0] = asset_get_spr2_addr(&bank, 5u);
    ship_spr[1] = asset_get_spr2_addr(&bank, 6u);
    ship_spr[2] = asset_get_spr2_addr(&bank, 24u);
    ship_spr[3] = asset_get_spr2_addr(&bank, 25u);

    /* Player vulcan / laser shots (spriteSheet8) */
    asset_get_spr2_bank(TYR_BANK_SHOTS1, &bank);
    shot_spr[0] = asset_get_spr2_addr(&bank, 1u);
    shot_spr[1] = asset_get_spr2_addr(&bank, 2u);
    shot_spr[2] = asset_get_spr2_addr(&bank, 16u);
    shot_spr[3] = asset_get_spr2_addr(&bank, 17u);

    /* Enemy ships from newsh2.shp (bank = TYR_BANK_NEWSH_BASE + 2) */
    asset_get_spr2_bank(TYR_BANK_NEWSH_BASE + 2u, &bank);
    static const uint16_t e_idx[4] = { 1u, 3u, 5u, 7u };
    for (uint8_t e = 0; e < 4u; ++e)
    {
        uint16_t idx = e_idx[e];
        enemy_spr[e][0] = asset_get_spr2_addr(&bank, idx);
        enemy_spr[e][1] = asset_get_spr2_addr(&bank, (uint16_t)(idx + 1u));
        enemy_spr[e][2] = asset_get_spr2_addr(&bank, (uint16_t)(idx + 19u));
        enemy_spr[e][3] = asset_get_spr2_addr(&bank, (uint16_t)(idx + 20u));
    }

    /* Explosions (newsh6.shp) */
    asset_get_spr2_bank(TYR_BANK_EXPLOSIONS, &bank);
    for (uint8_t i = 0; i < 6u; ++i)
        explo_spr[i] = asset_get_spr2_addr(&bank, (uint16_t)(1u + i));
}

SEC_OVL_PLAY_ENTRY void ovl_play_e1l1_bench(void)
{
    /* Switch to 264x184 double-buffered BITMAP8 + Layer 1 TILE8 HUD */
    vicx_mode_gameplay(TYR_HUD_MAP_XRAM, TYR_HUD_TILES_XRAM);

    /* Load Tyrian gameplay palette 0 */
    vicx_load_palette_xram(TYR_PAL_BASE_XRAM);

    /* Load E1L1's 3x72 tile XRAM addresses (864 B) and sprite pointers */
    reu_read(bg_tiles, TYR_E1L1_TILES_XRAM, sizeof(bg_tiles));
    load_demo_sprites();

    /* Draw initial Shield (cyan-blue 144), Armor (green 224), and Power bars in HUD */
    draw_hud_bar(270u, 194u, 20u, 144u); /* Shield */
    draw_hud_bar(307u, 194u, 24u, 224u); /* Armor */
    hud_fill_rect(269u, 36u, 8u, 64u, 118u); /* Generator energy */
    hud_fill_rect(285u, 44u, 8u, 4u, 236u);  /* Rear mode LED */

    /* Clear VIC-II text overlay so only row 24 bottom status shows if needed */
    c64_cls(0, 1);

    /* Start near bottom of E1L1 and scroll upward just like Tyrian */
    uint16_t y1 = 270u * 28u;
    uint16_t y2 = 540u * 28u;
    uint16_t y3 = 540u * 28u;

    int16_t px = 120;
    int16_t py = 136;
    uint16_t frame = 0;

    for (;;)
    {
        probe_begin();

        /* Read Port 2 joystick; gentle auto-pilot weave when idle */
        uint8_t joy = joy_read(2u);
        if (joy & JOY_LEFT)  px -= 3;
        if (joy & JOY_RIGHT) px += 3;
        if (joy & JOY_UP)    py -= 3;
        if (joy & JOY_DOWN)  py += 3;
        if (joy == 0u)
        {
            int8_t wave = (int8_t)((frame & 63u) < 32u ? (int8_t)(frame & 31u) - 16
                                                       : 16 - (int8_t)(frame & 31u));
            px = (int16_t)(120 + wave * 4);
        }
        if (px < 4)   px = 4;
        if (px > 236) px = 236;
        if (py < 8)   py = 8;
        if (py > 152) py = 152;

        /* Horizontal parallax pan following player X (authentic Tyrian feel) */
        int16_t pan1 = (int16_t)((120 - px) >> 2);
        int16_t pan2 = (int16_t)((120 - px) >> 1);

        /* Advance 3-layer scroll upward (back1 = 1px, back2 = 2px, back3 = 3px) */
        y1 = (y1 >= 1u) ? (uint16_t)(y1 - 1u) : (uint16_t)(280u * 28u);
        y2 = (y2 >= 2u) ? (uint16_t)(y2 - 2u) : (uint16_t)(560u * 28u);
        y3 = (y3 >= 3u) ? (uint16_t)(y3 - 3u) : (uint16_t)(560u * 28u);

        uint16_t row1 = (uint16_t)(y1 / 28u);
        uint16_t ofs1 = (uint16_t)(27u - (y1 % 28u));
        uint16_t row2 = (uint16_t)(y2 / 28u);
        uint16_t ofs2 = (uint16_t)(27u - (y2 % 28u));
        uint16_t row3 = (uint16_t)(y3 / 28u);
        uint16_t ofs3 = (uint16_t)(27u - (y3 % 28u));

        fetch_map1_strip(row1);
        fetch_map2_strip(row2);
        fetch_map3_strip(row3);

        blit_begin_frame();

        /* Background Layer 1 (opaque 24x28 tiles) */
        draw_bg_layer(0u, 14u, (int16_t)(12 + pan1), (int16_t)ofs1);
        probe_mark(0u);

        /* Background Layer 2 (masked parallax structures/asteroids) */
        draw_bg_layer(1u, 14u, (int16_t)(12 + pan2), (int16_t)ofs2);

        /* Background Layer 3 (masked foreground clouds/overhangs) */
        draw_bg_layer(2u, 15u, (int16_t)(12 + pan2), (int16_t)ofs3);
        probe_mark(1u);

        /* Enemy formation (8 x 24x28 ships = 32 Sprite2 blits) */
        for (uint8_t i = 0; i < 8u; ++i)
        {
            int16_t ex = (int16_t)(16 + ((i * 31u + frame) % 216u));
            int16_t ey = (int16_t)(((i * 23u + frame * 2u) % 160u) - 12);
            uint8_t et = (uint8_t)(i & 3u);
            blit_sprite2x2(ex, ey,
                           enemy_spr[et][0], enemy_spr[et][1],
                           enemy_spr[et][2], enemy_spr[et][3]);
        }

        /* Player shots (12 twin vulcan + laser bolts) */
        for (uint8_t s = 0; s < 6u; ++s)
        {
            int16_t sy = (int16_t)(py - 12 - (int16_t)(((frame * 5u + s * 22u) % 140u)));
            blit_sprite2(px - 2, sy, shot_spr[0]);
            blit_sprite2(px + 14, sy, shot_spr[1]);
        }

        /* Player ship (USP Talon 24x28) */
        blit_sprite2x2(px, py, ship_spr[0], ship_spr[1], ship_spr[2], ship_spr[3]);

        /* Animated explosions (6 x 12x14) */
        for (uint8_t k = 0; k < 6u; ++k)
        {
            int16_t kx = (int16_t)(28 + k * 38);
            int16_t ky = (int16_t)(24 + ((k * 29 + frame) % 96));
            blit_sprite2(kx, ky, explo_spr[(frame + k) % 6u]);
        }
        probe_mark(2u);

        /* Flush VRAM DMA list, wait for completion, and flip double buffer */
        blit_end_frame_flip();
        probe_mark(3u);

        /* Update cycle probe telemetry every 8 frames on bottom text row */
        if ((frame & 7u) == 0u)
        {
            uint16_t cpu_cyc = (uint16_t)(probe_cycles[0] + probe_cycles[1] + probe_cycles[2]);
            c64_print(2, 24, "BLT:");
            c64_print_u16(6, 24, blit_last_frame_count());
            c64_print(12, 24, "CPU:");
            c64_print_u16(16, 24, cpu_cyc);
            c64_print(22, 24, "DMA:");
            c64_print_u16(26, 24, probe_cycles[3]);
        }

        frame++;
        sys_wait_tyrian_tick();
    }
}
