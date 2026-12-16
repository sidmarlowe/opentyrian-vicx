/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) The OpenTyrian Development Team
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * OVL_EXTRAS ($065000 -> runtime $5000):
 *   mode 0: Tyrian SID Jukebox (all 41 tracks, live Single/Dual-SID toggle, visualizer)
 *   mode 1: Scrolling Credits Viewer (decrypted tyrian.cdt)
 *   mode 2: Episode 3 Ending Animation (all 111 frames of tyrend.anm via VIC-X DMA)
 */
#include "game/tyr_data.h"
#include "hal/c64_io.h"
#include "hal/overlay.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"
#include "hal/vicx_blit.h"
#include "tyr_assets.h"

#include <string.h>

#define JUK_VISIBLE_ROWS 7u
#define CRD_VISIBLE_ROWS 14u

typedef struct __attribute__((packed)) {
    uint8_t style;     /* 0=silver, 1=gold, 2=blank */
    char    text[47];
} tyr_credit_line_t;

static tyr_song_entry_t juk_cache[JUK_VISIBLE_ROWS];
static uint8_t          juk_bar[6];

SEC_OVL_EXTRAS static void fmt_two_digits(char *dst, uint8_t v)
{
    uint8_t tens = 0u;
    while (v >= 10u) { v -= 10u; tens++; }
    dst[0] = (char)('0' + tens);
    dst[1] = (char)('0' + v);
}

SEC_OVL_EXTRAS static void load_visible_titles(uint8_t top)
{
    for (uint8_t i = 0; i < JUK_VISIBLE_ROWS; ++i)
    {
        uint8_t idx = (uint8_t)(top + i);
        if (idx < TYR_SONG_COUNT)
            sid_get_song_info(idx, &juk_cache[i]);
        else
            juk_cache[i].title[0] = '\0';
    }
}

SEC_OVL_EXTRAS static void update_visualizer(void)
{
    for (uint8_t v = 0; v < 6u; ++v)
    {
        const volatile uint8_t *sh = (v < 3u) ? &sid1_shadow[v * 7u] : &sid2_shadow[(v - 3u) * 7u];
        uint8_t ctrl = sh[4];
        uint8_t fhi  = sh[1];
        uint8_t target = 0u;
        if (ctrl & 0x01u)
        {
            uint8_t lvl = (uint8_t)(8u + ((fhi >= 48u) ? 12u : (fhi >> 2)));
            if (ctrl & 0x80u)
                lvl = 20u;
            target = (lvl > 22u) ? 22u : lvl;
        }
        if (target >= juk_bar[v])
            juk_bar[v] = target;
        else if (juk_bar[v] > 0u)
            juk_bar[v] = (uint8_t)(juk_bar[v] - 1u);
    }
}

SEC_OVL_EXTRAS static void draw_visualizer_bars(void)
{
    for (uint8_t v = 0; v < 6u; ++v)
    {
        int16_t bx = (int16_t)(38 + v * 42 + ((v >= 3u) ? 14 : 0));
        blit_fill_clip(bx, 150, 28u, 24u, 0x01u);

        uint8_t h = juk_bar[v];
        if (h > 0u)
        {
            uint8_t col;
            if (v < 3u)
                col = 0xFDu; /* bright yellow/gold on pal 8 */
            else
                col = g_save.dual_sid ? 0xBFu : 0x1Au; /* bright green when Dual-SID on, muted gray when off */
            blit_fill_clip((int16_t)(bx + 2), (int16_t)(173 - h), 24u, h, col);
        }
    }
}

SEC_OVL_EXTRAS static uint8_t run_jukebox(void)
{
    vicx_mode_menu();
    vicx_menu_load_pic(4u, true, true); /* pic #4: Tyrian planet + pal 8 */

    uint8_t playing = sid_current_song();
    if (playing >= TYR_SONG_COUNT)
    {
        playing = SONG_TITLE;
        sid_play_song(playing);
    }

    uint8_t sel = playing;
    uint8_t top = (sel > 3u) ? (uint8_t)(sel - 3u) : 0u;
    if (top + JUK_VISIBLE_ROWS > TYR_SONG_COUNT)
        top = (uint8_t)(TYR_SONG_COUNT - JUK_VISIBLE_ROWS);
    uint8_t cached_top = 0xFFu;
    bool    dirty = true;

    memset(juk_bar, 0, sizeof(juk_bar));

    for (;;)
    {
        if (top != cached_top)
        {
            cached_top = top;
            load_visible_titles(top);
            dirty = true;
        }

        update_visualizer();

        if (dirty)
        {
            dirty = false;
            vicx_menu_copy_backdrop_to_screen();
            blit_begin_frame();

            tyr_draw_text_center(160, 4, TYR_FONT_LARGE, TYR_STYLE_GOLD, true, "TYRIAN JUKEBOX");

            char hdr[40] = "TRACK 00/41   ";
            fmt_two_digits(&hdr[6], (uint8_t)(playing + 1u));
            const char *mode_s = g_save.dual_sid ? "DUAL-SID $D400+$D420" : "SINGLE-SID $D400";
            uint8_t p = 14u;
            while (*mode_s && p < 39u)
                hdr[p++] = *mode_s++;
            hdr[p] = '\0';
            tyr_draw_text_center(160, 26, TYR_FONT_TINY, TYR_STYLE_GOLD, true, hdr);

            for (uint8_t i = 0; i < JUK_VISIBLE_ROWS; ++i)
            {
                uint8_t idx = (uint8_t)(top + i);
                if (idx >= TYR_SONG_COUNT)
                    break;

                int16_t y = (int16_t)(38 + i * 15);
                uint8_t st = (idx == sel) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;

                char row[32];
                row[0] = (idx == playing) ? '>' : ' ';
                fmt_two_digits(&row[1], (uint8_t)(idx + 1u));
                row[3] = ' ';
                uint8_t k = 0u;
                while (juk_cache[i].title[k] && k < 24u)
                {
                    row[4u + k] = juk_cache[i].title[k];
                    k++;
                }
                row[4u + k] = '\0';

                tyr_draw_text(10, y, TYR_FONT_SMALL, st, true, row);
            }

            static const char *const v_lbl[6] = { "V1", "V2", "V3", "V4", "V5", "V6" };
            for (uint8_t v = 0; v < 6u; ++v)
            {
                int16_t bx = (int16_t)(38 + v * 42 + ((v >= 3u) ? 14 : 0));
                tyr_draw_text((int16_t)(bx + 8), 176, TYR_FONT_TINY,
                              (v < 3u || g_save.dual_sid) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER,
                              true, v_lbl[v]);
            }
            tyr_draw_text_center(160, 189, TYR_FONT_TINY, TYR_STYLE_GOLD, true,
                                 "UP/DN:TRACK  FIRE:PLAY  L/R:CHIP  STOP:EXIT");
            draw_visualizer_bars();
            blit_end_frame_flip();
        }
        else
        {
            /* Fast per-frame equalizer bar refresh (12 DMA fills, 1 flush) */
            blit_begin_frame();
            draw_visualizer_bars();
            blit_end_frame_flip();
        }

        sys_wait_frame();
        uint8_t nav = ui_poll_nav();
        if (nav & UI_UP)
        {
            sel = (sel == 0u) ? (uint8_t)(TYR_SONG_COUNT - 1u) : (uint8_t)(sel - 1u);
            if (sel < top)
                top = sel;
            else if (sel >= top + JUK_VISIBLE_ROWS)
                top = (uint8_t)(sel - JUK_VISIBLE_ROWS + 1u);
            sid_play_sfx(SFX_CURSOR);
            dirty = true;
        }
        else if (nav & UI_DOWN)
        {
            sel = (uint8_t)((sel + 1u) % TYR_SONG_COUNT);
            if (sel < top)
                top = sel;
            else if (sel >= top + JUK_VISIBLE_ROWS)
                top = (uint8_t)(sel - JUK_VISIBLE_ROWS + 1u);
            sid_play_sfx(SFX_CURSOR);
            dirty = true;
        }
        else if (nav & (UI_LEFT | UI_RIGHT))
        {
            g_save.dual_sid ^= 1u;
            sid_apply_settings();
            sid_play_sfx(SFX_CLICK);
            dirty = true;
        }
        else if (nav & UI_OK)
        {
            playing = sel;
            sid_play_song(playing);
            dirty = true;
        }
        else if (nav & UI_CANCEL)
        {
            (void)tyr_save_commit();
            sid_play_sfx(SFX_SPRING);
            return APP_MENU;
        }
    }
}

/* Local ASCII (33..125) -> Tyrian glyph ID table (placed in .ovl_extras by linker script) */
static const int8_t crd_ascii_map[93] = {
    26,33,60,61,62,-1,32,64,65,63,84,29,83,28,80,
    79,70,71,72,73,74,75,76,77,78,31,30,-1,85,-1,27,
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
    15,16,17,18,19,20,21,22,23,24,25,68,82,69,-1,-1,
    -1,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,
    49,50,51,52,53,54,55,56,57,58,59,66,81,67
};

SEC_OVL_EXTRAS static void crd_draw_line_cached(int16_t x, int16_t y, uint8_t style,
                                                const char *s, const spr1_info_t *fdir)
{
    const spr1_info_t *fg_tbl = fdir + ((uint16_t)style << 7);
    const spr1_info_t *sh_tbl = fdir + 256u;
    while (*s)
    {
        uint8_t uc = (uint8_t)*s++;
        if (uc == ' ')
        {
            x += 6;
            continue;
        }
        if (uc < 33u || uc > 125u)
            continue;
        int8_t gid = crd_ascii_map[uc - 33u];
        if (gid < 0)
            continue;
        const spr1_info_t *g = &fg_tbl[(uint8_t)gid];
        if (g->xram_addr == 0 || g->width == 0 || g->height == 0)
            continue;
        blit_glyph_masked((int16_t)(x + 1), (int16_t)(y + 1), &sh_tbl[(uint8_t)gid]);
        blit_glyph_masked(x, y, g);
        x += (int16_t)(g->width + 1u);
    }
}

SEC_OVL_EXTRAS static void run_credits(void)
{
    vicx_mode_menu();
    vicx_menu_load_pic(4u, false, true); /* pic #4: Tyrian planet on Front ($00000) + pal 8 */
    vicx_menu_double_buf(true);          /* True double-buffer ($00000 <-> $10000): zero flicker! */
    sid_play_song(SONG_END_LEVEL);

    /* Use g_enemies scratch: [0..767] = 16-line window; [1024..4095] = ALL 3 styles of
     * TYR_FONT_SMALL directory (3*128*8 = 3072 B) so Credits performs ZERO reu_read()
     * during rendering (eliminates REU/DMA bus contention & glyph flicker completely!). */
    tyr_credit_line_t *win = (tyr_credit_line_t *)g_enemies;
    spr1_info_t *fdir      = (spr1_info_t *)((uint8_t *)g_enemies + 1024u);
    reu_read(fdir, TYR_FONT_DIR_XRAM + 3072u, 3072u);

    int16_t line_x[CRD_VISIBLE_ROWS + 2u];
    uint16_t total_px = (uint16_t)(TYR_CREDITS_COUNT * 16u + 216u);
    uint16_t cached_top = 0xFFFFu;

    for (uint16_t step = 0; step < total_px; ++step)
    {
        uint16_t top_line = (step >= 200u) ? (uint16_t)((step - 200u) / 16u) : 0u;
        if (top_line != cached_top)
        {
            cached_top = top_line;
            uint16_t n = CRD_VISIBLE_ROWS + 2u;
            if (top_line + n > TYR_CREDITS_COUNT)
                n = (top_line < TYR_CREDITS_COUNT) ? (uint16_t)(TYR_CREDITS_COUNT - top_line) : 0u;
            if (n > 0u)
                reu_read(win, TYR_CREDITS_XRAM + (uint32_t)top_line * sizeof(tyr_credit_line_t),
                         (uint16_t)(n * sizeof(tyr_credit_line_t)));
            /* Precompute centered X from RAM-cached font directory (zero REU reads!) */
            for (uint8_t i = 0; i < (uint8_t)n; ++i)
            {
                if (win[i].style == 2u || win[i].text[0] == '\0')
                {
                    line_x[i] = 160;
                    continue;
                }
                uint16_t w = 0u;
                for (const char *p = win[i].text; *p; ++p)
                {
                    uint8_t uc = (uint8_t)*p;
                    if (uc == ' ') { w += 6u; continue; }
                    if (uc >= 33u && uc <= 125u)
                    {
                        int8_t gid = crd_ascii_map[uc - 33u];
                        if (gid >= 0 && fdir[(uint8_t)gid].width > 0u)
                            w += (uint16_t)(fdir[(uint8_t)gid].width + 1u);
                    }
                }
                line_x[i] = (int16_t)(160 - (int16_t)(w >> 1));
            }
        }

        /* Draw entire frame onto the OFF-SCREEN VRAM buffer, then atomically flip at VBlank */
        vicx_menu_load_pic(4u, vicx_cur_back_buf() != 0u, false);
        blit_begin_frame();
        for (uint8_t i = 0; i < CRD_VISIBLE_ROWS + 2u; ++i)
        {
            uint16_t idx = (uint16_t)(top_line + i);
            if (idx >= TYR_CREDITS_COUNT)
                break;
            int16_t py = (int16_t)(200 + (int16_t)(idx * 16u) - (int16_t)step);
            if (py < -16 || py >= 200)
                continue;
            if (win[i].style == 2u || win[i].text[0] == '\0')
                continue;
            uint8_t st = (win[i].style == 1u) ? TYR_STYLE_GOLD : TYR_STYLE_SILVER;
            crd_draw_line_cached(line_x[i], py, st, win[i].text, fdir);
        }
        blit_end_frame_finish();
        sys_wait_frame();
        blit_flip_front();

        uint8_t nav = ui_poll_nav();
        if (nav & (UI_OK | UI_CANCEL))
        {
            sid_play_sfx(SFX_CLICK);
            break;
        }
        sys_wait_frame();
        if (ui_poll_nav() & (UI_OK | UI_CANCEL))
        {
            sid_play_sfx(SFX_CLICK);
            break;
        }
    }
    vicx_menu_double_buf(false);
}

SEC_OVL_EXTRAS static void run_ending_fmv(void)
{
    vicx_mode_menu();
    vicx_dma_fill_vram(VRAM_MENU_SCREEN, 64000u, 0u);
    vicx_load_palette_xram(TYR_END_PAL_XRAM);
    sid_play_song(SONG_END_LEVEL);

    bool skipped = false;
    for (uint16_t f = 0; f < TYR_END_FRAME_COUNT && !skipped; ++f)
    {
        uint32_t src = TYR_END_FRAMES_XRAM + ((uint32_t)f * 64000UL);
        vicx_dma_copy_xram_to_vram(src, VRAM_MENU_SCREEN, 64000u);

        /* ~17-20 fps DeluxePaint animation pacing */
        for (uint8_t w = 0; w < 3u; ++w)
        {
            sys_wait_frame();
            uint8_t nav = ui_poll_nav();
            if (nav & (UI_OK | UI_CANCEL))
            {
                skipped = true;
                break;
            }
        }
    }

    if (!skipped)
    {
        /* Brief hold on final frame before transitioning to scrolling credits */
        for (uint8_t w = 0; w < 45u; ++w)
        {
            sys_wait_frame();
            if (ui_poll_nav() & (UI_OK | UI_CANCEL))
                break;
        }
        run_credits();
    }
}

SEC_OVL_EXTRAS_ENTRY uint8_t ovl_extras_run(uint8_t mode)
{
    if (mode == 1u)
    {
        run_credits();
        return APP_MENU;
    }
    if (mode == 2u)
    {
        run_ending_fmv();
        return APP_MENU;
    }
    return run_jukebox();
}
