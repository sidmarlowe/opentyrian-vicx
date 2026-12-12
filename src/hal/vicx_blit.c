/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 [Author]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Staged C64-RAM DMA descriptor builder + single-scatter VRAM DMA list runner,
 * double-buffered 264x184 gameplay mode, and Layer 1 TILE8 HUD updater.
 */
#include "hal/vicx_blit.h"
#include "hal/c64_io.h"
#include "tyr_assets.h"

#include <string.h>

/* Descriptor staging buffer in $E000-$FBFF (KERNAL unmapped via $01 = $35).
 * Extra +1 slot holds the VICX_DMA_NONE ($FF) list terminator. */
__attribute__((section(".staging")))
static vicx_dma_desc_t dma_stage[DMA_BATCH_MAX + 1u];

static uint16_t dma_count = 0;
static uint16_t frame_blit_total = 0;
static uint16_t last_frame_blits = 0;
static uint8_t  cur_back_buf = 0;
static uint32_t cur_back_vram = VRAM_PLAY_BUF0;
static uint16_t cur_clip_w = PLAY_W;
static uint16_t cur_clip_h = PLAY_H;
static uint16_t cur_dst_stride = PLAY_STRIDE;
static uint32_t cur_list_vram = VRAM_DMALIST;
static bool     gameplay_active = false;

static void set_layer1_tile8(uint32_t map_vram, uint32_t tile_vram)
{
    vicx_p0_set(VICX_LAYER1, VICX_STEP_1);
    VICX_P0_DATA = VICX_LMODE_TILE8;                        /* +0 mode */
    VICX_P0_DATA = VICX_MAP_W64 | VICX_MAP_H32;             /* +1 mapsize (40x25 fits in 64x32) */
    VICX_P0_DATA = (uint8_t)(map_vram & 0xFFu);             /* +2 map base lo */
    VICX_P0_DATA = (uint8_t)((map_vram >> 8) & 0xFFu);      /* +3 map base mid */
    VICX_P0_DATA = (uint8_t)((map_vram >> 16) & 0xFFu);     /* +4 map base hi */
    VICX_P0_DATA = (uint8_t)(tile_vram & 0xFFu);            /* +5 tile base lo */
    VICX_P0_DATA = (uint8_t)((tile_vram >> 8) & 0xFFu);     /* +6 tile base mid */
    VICX_P0_DATA = (uint8_t)((tile_vram >> 16) & 0xFFu);    /* +7 tile base hi */
    VICX_P0_DATA = 0;                                       /* +8 scrollx lo */
    VICX_P0_DATA = 0;                                       /* +9 scrollx hi */
    VICX_P0_DATA = 0;                                       /* +10 scrolly lo */
    VICX_P0_DATA = 0;                                       /* +11 scrolly hi */
    VICX_P0_DATA = 0;                                       /* +12 stride lo */
    VICX_P0_DATA = 0;                                       /* +13 stride hi */
    VICX_P0_DATA = 0;                                       /* +14 palbank */
}

void vicx_mode_menu(void)
{
    vicx_dma_wait();
    VICX_CTRL = 0;
    gameplay_active = false;
    cur_back_buf = 0;
    cur_back_vram = VRAM_MENU_SCREEN;
    cur_clip_w = 320u;
    cur_clip_h = 200u;
    cur_dst_stride = 320u;
    cur_list_vram = VRAM_MENU_DMALIST;
    dma_count = 0;

    vicx_set_layer0_bitmap8(VRAM_MENU_SCREEN, 320u);

    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((1u << 0) | (0u << 2) | (3u << 4) | (2u << 6));
    VICX_CTRL = VICX_CTRL_L0 | VICX_CTRL_BGTRANS;
}

void vicx_mode_gameplay(uint32_t hud_map_xram, uint32_t hud_tiles_xram)
{
    vicx_dma_wait();
    VICX_CTRL = 0;

    /* Clear both 264x184 double buffers in VRAM */
    vicx_dma_fill_vram(VRAM_PLAY_BUF0, PLAY_BUF_BYTES, 0);
    vicx_dma_fill_vram(VRAM_PLAY_BUF1, PLAY_BUF_BYTES, 0);

    /* Load Layer 1 HUD tilemap (4 KB) and writable HUD tiles (15.5 KB) */
    vicx_dma_copy_xram_to_vram(hud_map_xram, VRAM_HUD_MAP, 4096u);
    vicx_dma_copy_xram_to_vram(hud_tiles_xram, VRAM_HUD_TILES, 15488u);

    /* Layer 0 shows BUF0 initially; we draw into BUF1 */
    vicx_set_layer0_bitmap8(VRAM_PLAY_BUF0, PLAY_STRIDE);
    set_layer1_tile8(VRAM_HUD_MAP, VRAM_HUD_TILES);

    /* Priority: VIC (3) > L1 HUD (2) > SPR (1) > L0 Playfield (0) */
    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((0u << 0) | (2u << 2) | (3u << 4) | (1u << 6));

    gameplay_active = true;
    cur_back_buf = 1;
    cur_back_vram = VRAM_PLAY_BUF1;
    cur_clip_w = PLAY_W;
    cur_clip_h = PLAY_H;
    cur_dst_stride = PLAY_STRIDE;
    cur_list_vram = VRAM_DMALIST;
    dma_count = 0;

    VICX_CTRL = VICX_CTRL_L0 | VICX_CTRL_L1 | VICX_CTRL_BGTRANS;
}

void vicx_menu_copy_backdrop_to_screen(void)
{
    vicx_dma_desc_t d;
    memset(&d, 0, sizeof(d));
    d.op    = VICX_DMA_COPY;
    d.flags = VICX_DMA_SRC_VRAM | VICX_DMA_DST_VRAM;
    d.src   = VRAM_MENU_BACKDROP;
    d.dst   = VRAM_MENU_SCREEN;
    d.len   = 64000u;
    d.next  = VICX_DMA_NONE;
    vicx_dma_submit(0, &d);
    vicx_dma_wait();
}

void blit_begin_frame(void)
{
    dma_count = 0;
    frame_blit_total = 0;
}

void blit_flush(void)
{
    if (dma_count == 0)
        return;

    /* Append terminator descriptor (op = $FF stops VICX_DMA_LIST) */
    dma_stage[dma_count].op = VICX_DMA_NONE;

    uint16_t bytes = (uint16_t)((dma_count + 1u) << 5);

    /* Ensure any previous DMA list has finished before overwriting VRAM_DMALIST */
    vicx_dma_wait();

    /* Copy staged descriptors from C64 RAM ($E000) -> VRAM_DMALIST via Descriptor 0 */
    vicx_p0_set(VICX_DMADESC, VICX_STEP_1);
    VICX_P0_DATA = VICX_DMA_COPY;                           /* +0 op */
    VICX_P0_DATA = VICX_DMA_SRC_C64 | VICX_DMA_DST_VRAM;    /* +1 flags */
    VICX_P0_DATA = (uint8_t)((uint16_t)dma_stage & 0xFFu);  /* +2 src lo */
    VICX_P0_DATA = (uint8_t)((uint16_t)dma_stage >> 8);     /* +3 src mid */
    VICX_P0_DATA = 0;                                       /* +4 src hi */
    VICX_P0_DATA = 0;                                       /* +5 src b3 */
    VICX_P0_DATA = (uint8_t)(cur_list_vram & 0xFFu);        /* +6 dst lo */
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 8) & 0xFFu); /* +7 dst mid */
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 16) & 0xFFu);/* +8 dst hi */
    VICX_P0_DATA = 0;                                       /* +9 dst b3 */
    VICX_P0_DATA = (uint8_t)(bytes & 0xFFu);                /* +10 len lo */
    VICX_P0_DATA = (uint8_t)(bytes >> 8);                   /* +11 len hi */
    VICX_P0_DATA = 0; VICX_P0_DATA = 0;                     /* +12..13 height */
    VICX_P0_DATA = 0; VICX_P0_DATA = 0;                     /* +14..15 sstride */
    VICX_P0_DATA = 0; VICX_P0_DATA = 0;                     /* +16..17 dstride */
    VICX_P0_DATA = 0;                                       /* +18 fill */
    VICX_P0_DATA = 0;                                       /* +19 trans */
    VICX_P0_DATA = VICX_DMA_NONE;                           /* +20 next */

    VICX_DMA_CMD = 0;
    vicx_dma_wait();

    /* Point VICX_DMALIST ($2085C) at cur_list_vram and run the VRAM list */
    vicx_p0_set(VICX_DMALIST, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)(cur_list_vram & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 16) & 0xFFu);
    VICX_DMA_CMD = VICX_DMA_LIST;

    frame_blit_total += dma_count;
    dma_count = 0;
}

void blit_end_frame_flip(void)
{
    blit_flush();
    vicx_dma_wait();
    last_frame_blits = frame_blit_total;

    if (!gameplay_active)
        return;

    /* Flip Layer 0 base cleanly to the freshly drawn buffer */
    vicx_p0_set(VICX_LAYER0 + 2u, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)(cur_back_vram & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 16) & 0xFFu);

    cur_back_buf ^= 1u;
    cur_back_vram = cur_back_buf ? VRAM_PLAY_BUF1 : VRAM_PLAY_BUF0;
}

uint16_t blit_last_frame_count(void)
{
    return last_frame_blits;
}

static void emit_2d_blit(uint8_t op, int16_t x, int16_t y, uint8_t w, uint8_t h,
                         uint32_t xram_src, uint16_t src_stride)
{
    if (xram_src == 0)
        return;

    int16_t sx = 0, sy = 0;
    int16_t cw = (int16_t)w;
    int16_t ch = (int16_t)h;

    if (x < 0)
    {
        sx = -x;
        cw += x;
        x = 0;
    }
    if (y < 0)
    {
        sy = -y;
        ch += y;
        y = 0;
    }
    if (x + cw > (int16_t)cur_clip_w)
        cw = (int16_t)cur_clip_w - x;
    if (y + ch > (int16_t)cur_clip_h)
        ch = (int16_t)cur_clip_h - y;

    if (cw <= 0 || ch <= 0)
        return;

    if (dma_count >= DMA_BATCH_MAX)
        blit_flush();

    vicx_dma_desc_t *d = &dma_stage[dma_count++];
    d->op      = op;
    d->flags   = VICX_DMA_SRC_XRAM | VICX_DMA_DST_VRAM | VICX_DMA_2D;
    d->src     = xram_src + (uint32_t)((uint16_t)sy * src_stride + (uint16_t)sx);
    d->dst     = cur_back_vram + ((uint32_t)(uint16_t)y * cur_dst_stride) + (uint16_t)x;
    d->len     = (uint16_t)cw;
    d->height  = (uint16_t)ch;
    d->sstride = src_stride;
    d->dstride = cur_dst_stride;
    d->fill    = 0;
    d->trans   = 0;
    d->next    = VICX_DMA_NONE;
}

void blit_rect_copy_clip(int16_t x, int16_t y, uint8_t w, uint8_t h,
                         uint32_t xram_src, uint16_t src_stride)
{
    emit_2d_blit(VICX_DMA_COPY, x, y, w, h, xram_src, src_stride);
}

void blit_rect_masked_clip(int16_t x, int16_t y, uint8_t w, uint8_t h,
                           uint32_t xram_src, uint16_t src_stride)
{
    emit_2d_blit(VICX_DMA_MASKED, x, y, w, h, xram_src, src_stride);
}

void blit_fill_clip(int16_t x, int16_t y, uint8_t w, uint8_t h, uint8_t color)
{
    int16_t cw = (int16_t)w;
    int16_t ch = (int16_t)h;
    if (x < 0) { cw += x; x = 0; }
    if (y < 0) { ch += y; y = 0; }
    if (x + cw > (int16_t)cur_clip_w) cw = (int16_t)cur_clip_w - x;
    if (y + ch > (int16_t)cur_clip_h) ch = (int16_t)cur_clip_h - y;
    if (cw <= 0 || ch <= 0)
        return;

    if (dma_count >= DMA_BATCH_MAX)
        blit_flush();

    vicx_dma_desc_t *d = &dma_stage[dma_count++];
    d->op      = VICX_DMA_FILL;
    d->flags   = VICX_DMA_DST_VRAM | VICX_DMA_2D;
    d->src     = 0;
    d->dst     = cur_back_vram + ((uint32_t)(uint16_t)y * cur_dst_stride) + (uint16_t)x;
    d->len     = (uint16_t)cw;
    d->height  = (uint16_t)ch;
    d->sstride = 0;
    d->dstride = cur_dst_stride;
    d->fill    = color;
    d->trans   = 0;
    d->next    = VICX_DMA_NONE;
}

void blit_tile24x28_opaque(int16_t x, int16_t y, uint32_t xram_src)
{
    emit_2d_blit(VICX_DMA_COPY, x, y, 24u, 28u, xram_src, 24u);
}

void blit_tile24x28_masked(int16_t x, int16_t y, uint32_t xram_src)
{
    emit_2d_blit(VICX_DMA_MASKED, x, y, 24u, 28u, xram_src, 24u);
}

void blit_sprite2(int16_t x, int16_t y, uint32_t xram_src)
{
    emit_2d_blit(VICX_DMA_MASKED, x, y, 12u, 14u, xram_src, 12u);
}

void blit_sprite2x2(int16_t x, int16_t y,
                    uint32_t tl, uint32_t tr, uint32_t bl, uint32_t br)
{
    emit_2d_blit(VICX_DMA_MASKED, x,      y,      12u, 14u, tl, 12u);
    emit_2d_blit(VICX_DMA_MASKED, x + 12, y,      12u, 14u, tr, 12u);
    emit_2d_blit(VICX_DMA_MASKED, x,      y + 14, 12u, 14u, bl, 12u);
    emit_2d_blit(VICX_DMA_MASKED, x + 12, y + 14, 12u, 14u, br, 12u);
}

/* Map HUD pixel coordinate (x, y) in 320x200 -> unique tile ID (1..241) in Layer 1.
 * Matches build_hud_tile8() ordering in tools/tyr_pack.py:
 *   rows 0..22: cols 33..39 -> 7 tiles per row
 *   rows 23..24: cols 0..39 -> 40 tiles per row
 */
static uint16_t hud_tile_id(uint8_t col, uint8_t row)
{
    if (row < 23u)
    {
        if (col < 33u)
            return 0u;
        return (uint16_t)(1u + (uint16_t)row * 7u + (uint16_t)(col - 33u));
    }
    return (uint16_t)(1u + 23u * 7u + (uint16_t)(row - 23u) * 40u + (uint16_t)col);
}

void hud_put_pixel(uint16_t x, uint16_t y, uint8_t color)
{
    if (x >= 320u || y >= 200u)
        return;
    uint16_t tid = hud_tile_id((uint8_t)(x >> 3), (uint8_t)(y >> 3));
    if (tid == 0)
        return;
    uint32_t addr = VRAM_HUD_TILES + ((uint32_t)tid << 6) + (((y & 7u) << 3) | (x & 7u));
    vicx_p0_set(addr, VICX_STEP_0);
    VICX_P0_DATA = (color == 0) ? HUD_OPAQUE_BLACK : color;
}

void hud_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t color)
{
    uint8_t c = (color == 0) ? HUD_OPAQUE_BLACK : color;
    for (uint16_t py = y; py < y + h && py < 200u; ++py)
    {
        uint8_t row = (uint8_t)(py >> 3);
        uint8_t ty  = (uint8_t)(py & 7u);
        uint16_t px = x;
        uint16_t x_end = x + w;
        if (x_end > 320u)
            x_end = 320u;
        while (px < x_end)
        {
            uint8_t col = (uint8_t)(px >> 3);
            uint8_t tx  = (uint8_t)(px & 7u);
            uint8_t span = (uint8_t)(8u - tx);
            if ((uint16_t)(px + span) > x_end)
                span = (uint8_t)(x_end - px);
            uint16_t tid = hud_tile_id(col, row);
            if (tid != 0)
            {
                uint32_t addr = VRAM_HUD_TILES + ((uint32_t)tid << 6) + ((uint16_t)ty << 3) + tx;
                vicx_p0_set(addr, VICX_STEP_1);
                for (uint8_t i = 0; i < span; ++i)
                    VICX_P0_DATA = c;
            }
            px += span;
        }
    }
}

void asset_get_spr2_bank(uint8_t bank_id, spr2_bank_info_t *out)
{
    reu_read(out, TYR_SPR2_DIR_XRAM + ((uint32_t)bank_id << 3), sizeof(*out));
}

uint32_t asset_get_spr2_addr(const spr2_bank_info_t *bank, uint16_t index_1based)
{
    if (index_1based == 0 || index_1based > bank->count)
        return 0;
    uint32_t addr = 0;
    reu_read(&addr, bank->table_xram + ((uint32_t)(index_1based - 1u) << 2), 4u);
    return addr;
}
