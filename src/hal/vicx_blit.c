/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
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

static uint8_t  dma_count = 0;
static uint8_t *dma_ptr = (uint8_t *)dma_stage;
static uint16_t frame_blit_total = 0;
static uint16_t last_frame_blits = 0;
static uint8_t  cur_back_buf = 0;
static uint32_t cur_back_vram = VRAM_PLAY_BUF0;
static uint16_t cur_clip_w = PLAY_W;
static uint8_t  cur_clip_h = PLAY_H;
static uint16_t cur_dst_stride = PLAY_STRIDE;
static uint32_t cur_list_vram = VRAM_DMALIST;
static uint8_t  cur_batch_max = DMA_BATCH_MAX;
static bool     gameplay_active = false;
static uint16_t fps_start_irq = 0;
static uint8_t  fps_frames = 0;
static uint8_t  fps_last_shown = 0xFFu;

static const uint32_t pic_xram_tbl[13] = {
    TYR_PIC_01_XRAM, TYR_PIC_02_XRAM, TYR_PIC_03_XRAM, TYR_PIC_04_XRAM,
    TYR_PIC_05_XRAM, TYR_PIC_06_XRAM, TYR_PIC_07_XRAM, TYR_PIC_08_XRAM,
    TYR_PIC_09_XRAM, TYR_PIC_10_XRAM, TYR_PIC_11_XRAM, TYR_PIC_12_XRAM,
    TYR_PIC_13_XRAM
};

static const uint8_t pic_pal_tbl[13] = {
    TYR_PIC_01_PAL, TYR_PIC_02_PAL, TYR_PIC_03_PAL, TYR_PIC_04_PAL,
    TYR_PIC_05_PAL, TYR_PIC_06_PAL, TYR_PIC_07_PAL, TYR_PIC_08_PAL,
    TYR_PIC_09_PAL, TYR_PIC_10_PAL, TYR_PIC_11_PAL, TYR_PIC_12_PAL,
    TYR_PIC_13_PAL
};

/* ASCII (0..127) -> Tyrian font glyph index (matching fonthand.c) */
static const int8_t font_ascii_map[128] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,26,33,60,61,62,-1,32,64,65,63,84,29,83,28,80,
    79,70,71,72,73,74,75,76,77,78,31,30,-1,85,-1,27,
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
    15,16,17,18,19,20,21,22,23,24,25,68,82,69,-1,-1,
    -1,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,
    49,50,51,52,53,54,55,56,57,58,59,66,81,67,-1,-1
};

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

/* Pre-initialize VRAM DMA list slots once so bytes +19..+31 (trans=0, next=$FF,
 * +21..+31=0) stay permanently valid; blit_flush() then uploads only 19 bytes/desc. */
__attribute__((noinline))
static void init_vram_dmalist(uint32_t vram_addr, uint8_t max_descs)
{
    memset(dma_stage, 0, sizeof(dma_stage));
    uint8_t *p = &dma_stage[0].next;
    for (uint8_t i = 0; i <= max_descs; ++i, p += sizeof(vicx_dma_desc_t))
        *p = VICX_DMA_NONE;
    vicx_dma_run0(VICX_DMA_COPY, VICX_DMA_SRC_C64 | VICX_DMA_DST_VRAM,
                  (uint16_t)dma_stage, vram_addr,
                  (uint16_t)((uint16_t)(max_descs + 1u) << 5), 0);
}

void vicx_mode_menu(void)
{
    vicx_dma_wait();
    VICX_CTRL = 0;
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;
    gameplay_active = false;
    cur_back_buf = 0;
    cur_back_vram = VRAM_MENU_SCREEN;
    cur_clip_w = 320u;
    cur_clip_h = 200u;
    cur_dst_stride = 320u;
    cur_list_vram = VRAM_MENU_DMALIST;
    cur_batch_max = DMA_MENU_BATCH_MAX;
    dma_count = 0;
    dma_ptr = (uint8_t *)dma_stage;
    init_vram_dmalist(VRAM_MENU_DMALIST, DMA_MENU_BATCH_MAX);

    vicx_set_layer0_bitmap8(VRAM_MENU_SCREEN, 320u);

    /* Priority: L0 Menu (3) > L1 (2) > SPR (1) > VIC-II (0, hidden behind L0) */
    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((3u << 0) | (2u << 2) | (0u << 4) | (1u << 6));
    VICX_CTRL = VICX_CTRL_L0;
}

void vicx_mode_gameplay(uint32_t hud_map_xram, uint32_t hud_tiles_xram)
{
    vicx_dma_wait();
    VICX_CTRL = 0;
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;

    /* Clear both 264x184 double buffers in VRAM */
    vicx_dma_fill_vram(VRAM_PLAY_BUF0, PLAY_BUF_BYTES, 0);
    vicx_dma_fill_vram(VRAM_PLAY_BUF1, PLAY_BUF_BYTES, 0);

    /* Load Layer 1 HUD tilemap (4 KB) and writable HUD tiles (15.5 KB) */
    vicx_dma_copy_xram_to_vram(hud_map_xram, VRAM_HUD_MAP, 4096u);
    vicx_dma_copy_xram_to_vram(hud_tiles_xram, VRAM_HUD_TILES, 15488u);

    /* Layer 0 shows BUF0 initially; we draw into BUF1 */
    vicx_set_layer0_bitmap8(VRAM_PLAY_BUF0, PLAY_STRIDE);
    set_layer1_tile8(VRAM_HUD_MAP, VRAM_HUD_TILES);

    /* Priority: L1 HUD (3) > SPR (2) > L0 Playfield (1) > VIC-II (0) */
    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((1u << 0) | (3u << 2) | (0u << 4) | (2u << 6));

    gameplay_active = true;
    cur_back_buf = 1;
    cur_back_vram = VRAM_PLAY_BUF1;
    cur_clip_w = PLAY_W;
    cur_clip_h = PLAY_H;
    cur_dst_stride = PLAY_STRIDE;
    cur_list_vram = VRAM_DMALIST;
    cur_batch_max = DMA_BATCH_MAX;
    dma_count = 0;
    dma_ptr = (uint8_t *)dma_stage;
    init_vram_dmalist(VRAM_DMALIST, DMA_BATCH_MAX);
    fps_start_irq = irq_frames;
    fps_frames = 0;
    fps_last_shown = 0xFFu;

    VICX_CTRL = VICX_CTRL_L0 | VICX_CTRL_L1;
}

void vicx_menu_load_pic(uint8_t pic_id_1based, bool to_backdrop, bool load_pal)
{
    if (pic_id_1based < 1u || pic_id_1based > 13u)
        return;
    uint8_t idx = (uint8_t)(pic_id_1based - 1u);
    uint32_t dst = to_backdrop ? VRAM_MENU_BACKDROP : VRAM_MENU_SCREEN;
    vicx_dma_copy_xram_to_vram(pic_xram_tbl[idx], dst, 64000u);
    if (load_pal)
        vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint32_t)pic_pal_tbl[idx] * 1024UL));
}

void vicx_fade_palette_xram(uint32_t pal_xram, uint8_t steps, bool fade_in)
{
    uint8_t *src = (uint8_t *)dma_stage;
    reu_read(src, pal_xram, 1024u);
    (void)steps;

    for (uint8_t s = 0; s <= 16u; s += 2u)
    {
        uint8_t lvl = fade_in ? s : (uint8_t)(16u - s);
        sys_wait_frame();
        vicx_p0_set(VICX_PALETTE, VICX_STEP_1);
        for (uint16_t i = 0; i < 1024u; i += 4u)
        {
            VICX_P0_DATA = (uint8_t)(((uint16_t)src[i + 0u] * lvl) >> 4);
            VICX_P0_DATA = (uint8_t)(((uint16_t)src[i + 1u] * lvl) >> 4);
            VICX_P0_DATA = (uint8_t)(((uint16_t)src[i + 2u] * lvl) >> 4);
            VICX_P0_DATA = 0u;
        }
    }
}

/* Authentic Tyrian 16-hue x 16-value screen filter in VIC-X hardware palette:
 *   hue    : -99 = keep original hue, 0..15 = remap all pixels to hue ramp
 *   bright : -99 or 0 = normal, -15..+15 = shift value nibble (dark fade / flash) */
void vicx_pal_filter(uint32_t pal_xram, int8_t hue, int8_t bright)
{
    uint8_t fix_h = (hue >= 0 && hue < 16) ? (uint8_t)(hue << 4) : 0xFFu;
    if (bright == -99)
        bright = 0;
    if (fix_h == 0xFFu && bright == 0)
    {
        vicx_load_palette_xram(pal_xram);
        return;
    }

    /* Cache base palette into dma_stage scratch (safe: called during VBlank after flush) */
    uint8_t *base = (uint8_t *)dma_stage;
    reu_read(base, pal_xram, 1024u);

    vicx_p0_set(VICX_PALETTE, VICX_STEP_1);
    VICX_P0_DATA = 0u; VICX_P0_DATA = 0u; VICX_P0_DATA = 0u; VICX_P0_DATA = 0u;
    uint8_t i = 1u;
    do {
        uint8_t h = (fix_h != 0xFFu) ? fix_h : (uint8_t)(i & 0xF0u);
        int8_t  v = (int8_t)(i & 15u) + bright;
        if (v < 0)  v = 0;
        if (v > 15) v = 15;
        const uint8_t *src = base + ((uint16_t)(h | (uint8_t)v) << 2);
        VICX_P0_DATA = src[0];
        VICX_P0_DATA = src[1];
        VICX_P0_DATA = src[2];
        VICX_P0_DATA = 0u;
    } while (++i != 0u);
}

void vicx_menu_copy_backdrop_to_screen(void)
{
    vicx_dma_run0(VICX_DMA_COPY, VICX_DMA_SRC_VRAM | VICX_DMA_DST_VRAM,
                  VRAM_MENU_BACKDROP, VRAM_MENU_SCREEN, 64000u, 0);
}

void blit_begin_frame(void)
{
    dma_count = 0;
    dma_ptr = (uint8_t *)dma_stage;
    frame_blit_total = 0;
}

void blit_flush(void)
{
    if (dma_count == 0)
        return;

    /* Append terminator descriptor (op = $FF stops VICX_DMA_LIST) */
    *dma_ptr = VICX_DMA_NONE;

    /* Ensure any previous DMA list has finished before overwriting VRAM_DMALIST */
    vicx_dma_wait();

    /* 2D copy ONLY bytes +0..+18 (19 B/desc, stride 32) from C64 RAM -> VRAM_DMALIST.
     * Bytes +19..+31 (trans=0, next=$FF, +21..+31=0) were pre-initialized once.
     * Cuts 1-MHz C64-bus stall time by 41% vs full 32-byte linear copy. */
    vicx_p0_set(VICX_DMADESC, VICX_STEP_1);
    VICX_P0_DATA = VICX_DMA_COPY;                                      /* +0 op */
    VICX_P0_DATA = VICX_DMA_SRC_C64 | VICX_DMA_DST_VRAM | VICX_DMA_2D; /* +1 flags */
    VICX_P0_DATA = (uint8_t)((uint16_t)dma_stage & 0xFFu);             /* +2 src lo */
    VICX_P0_DATA = (uint8_t)((uint16_t)dma_stage >> 8);                /* +3 src mid */
    VICX_P0_DATA = 0;                                                  /* +4 src hi */
    VICX_P0_DATA = 0;                                                  /* +5 src b3 */
    VICX_P0_DATA = (uint8_t)(cur_list_vram & 0xFFu);                   /* +6 dst lo */
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 8) & 0xFFu);            /* +7 dst mid */
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 16) & 0xFFu);           /* +8 dst hi */
    VICX_P0_DATA = 0;                                                  /* +9 dst b3 */
    VICX_P0_DATA = 19u;                                                /* +10 len lo */
    VICX_P0_DATA = 0u;                                                 /* +11 len hi */
    VICX_P0_DATA = (uint8_t)(dma_count + 1u);                          /* +12 height lo */
    VICX_P0_DATA = 0u;                                                 /* +13 height hi */
    VICX_P0_DATA = 32u; VICX_P0_DATA = 0u;                             /* +14..15 sstride */
    VICX_P0_DATA = 32u; VICX_P0_DATA = 0u;                             /* +16..17 dstride */
    VICX_P0_DATA = 0;                                                  /* +18 fill */
    VICX_P0_DATA = 0;                                                  /* +19 trans */
    VICX_P0_DATA = VICX_DMA_NONE;                                      /* +20 next */

    VICX_DMA_CMD = 0;
    vicx_dma_wait();

    /* Point VICX_DMALIST ($2085C) at cur_list_vram and run asynchronously.
     * reu_read()/reu_write() and blit_end_frame_finish() call vicx_dma_wait(). */
    vicx_p0_set(VICX_DMALIST, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)(cur_list_vram & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_list_vram >> 16) & 0xFFu);
    VICX_DMA_CMD = VICX_DMA_LIST;
    if (!gameplay_active)
        vicx_dma_wait();

    frame_blit_total += dma_count;
    dma_count = 0;
    dma_ptr = (uint8_t *)dma_stage;
}

void blit_end_frame_finish(void)
{
    blit_flush();
    vicx_dma_wait();
    last_frame_blits = frame_blit_total;
}

void blit_flip_front(void)
{
    if (!gameplay_active)
        return;

    /* Flip Layer 0 base cleanly to the freshly drawn buffer (call right at VBlank) */
    vicx_p0_set(VICX_LAYER0 + 2u, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)(cur_back_vram & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 16) & 0xFFu);

    cur_back_buf ^= 1u;
    cur_back_vram = cur_back_buf ? VRAM_PLAY_BUF1 : VRAM_PLAY_BUF0;
}

void blit_end_frame_flip(void)
{
    blit_end_frame_finish();
    blit_flip_front();
}

uint16_t blit_last_frame_count(void)
{
    return last_frame_blits;
}

__attribute__((noinline))
static uint16_t dst_row_ofs(uint8_t y)
{
    /* Fast shift-add for both 264 (playfield: 256+8) and 320 (menu: 256+64) */
    uint16_t hi = (uint16_t)y << 8;
    if (cur_dst_stride == PLAY_STRIDE)
        return (uint16_t)(hi + ((uint16_t)y << 3));
    return (uint16_t)(hi + ((uint16_t)y << 6));
}

__attribute__((noinline))
static void emit_2d_blit(uint8_t op, int16_t x, int16_t y, uint16_t w, uint8_t h,
                         uint32_t xram_src, uint16_t src_stride)
{
    if (xram_src == 0)
        return;

    uint16_t cw = w;
    uint8_t  ch = h;

    /* Fast path: ~85% of tiles & sprites lie completely inside the viewport */
    if ((uint16_t)x > (uint16_t)(cur_clip_w - w) ||
        (uint16_t)y > (uint16_t)(cur_clip_h - h))
    {
        int16_t icw = (int16_t)w;
        int16_t ich = h;
        uint16_t sx = 0;
        uint8_t  sy = 0;
        if (x < 0) { sx = (uint16_t)(-x); icw += x; x = 0; }
        if (y < 0) { sy = (uint8_t)(-y); ich += y; y = 0; }
        if (x + icw > (int16_t)cur_clip_w) icw = (int16_t)cur_clip_w - x;
        if (y + ich > (int16_t)cur_clip_h) ich = (int16_t)cur_clip_h - y;
        if (icw <= 0 || ich <= 0)
            return;
        cw = (uint16_t)icw;
        ch = (uint8_t)ich;
        xram_src += sx;
        if (sy != 0)
            xram_src += (uint16_t)((uint16_t)sy * src_stride);
    }

    if (dma_count >= cur_batch_max)
        blit_flush();

    uint16_t ofs = (uint16_t)(dst_row_ofs((uint8_t)y) + (uint16_t)x);
    uint8_t d1 = (uint8_t)(ofs >> 8);
    uint8_t d2 = 0u;
    if (cur_back_buf)
    {
        uint16_t hi = (uint16_t)d1 + 0xBEu; /* VRAM_PLAY_BUF1 = 0x0BE00 */
        d1 = (uint8_t)hi;
        d2 = (uint8_t)(hi >> 8);
    }

    uint8_t *p = dma_ptr;
    p[0]  = op;
    p[1]  = VICX_DMA_SRC_XRAM | VICX_DMA_DST_VRAM | VICX_DMA_2D;
    p[2]  = (uint8_t)xram_src;
    p[3]  = (uint8_t)(xram_src >> 8);
    p[4]  = (uint8_t)(xram_src >> 16);
    p[5]  = 0u;
    p[6]  = (uint8_t)ofs;
    p[7]  = d1;
    p[8]  = d2;
    p[9]  = 0u;
    p[10] = (uint8_t)cw;
    p[11] = (uint8_t)(cw >> 8);
    p[12] = ch;
    p[13] = 0u;
    p[14] = (uint8_t)src_stride;
    p[15] = (uint8_t)(src_stride >> 8);
    p[16] = (uint8_t)cur_dst_stride;
    p[17] = (uint8_t)(cur_dst_stride >> 8);
    p[18] = 0u;
    dma_ptr = p + 32u;
    dma_count++;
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

void blit_fill_clip(int16_t x, int16_t y, uint16_t w, uint16_t h, uint8_t color)
{
    int16_t cw = (int16_t)w;
    int16_t ch = (int16_t)h;
    if (x < 0) { cw += x; x = 0; }
    if (y < 0) { ch += y; y = 0; }
    if (x + cw > (int16_t)cur_clip_w) cw = (int16_t)cur_clip_w - x;
    if (y + ch > (int16_t)cur_clip_h) ch = (int16_t)cur_clip_h - y;
    if (cw <= 0 || ch <= 0)
        return;

    if (dma_count >= cur_batch_max)
        blit_flush();

    uint16_t ofs = (uint16_t)(dst_row_ofs((uint8_t)y) + (uint16_t)x);
    uint8_t d1 = (uint8_t)(ofs >> 8);
    uint8_t d2 = 0u;
    if (cur_back_buf)
    {
        uint16_t hi = (uint16_t)d1 + 0xBEu;
        d1 = (uint8_t)hi;
        d2 = (uint8_t)(hi >> 8);
    }

    uint8_t *p = dma_ptr;
    p[0]  = VICX_DMA_FILL;
    p[1]  = VICX_DMA_DST_VRAM | VICX_DMA_2D;
    p[2]  = 0u; p[3]  = 0u; p[4]  = 0u; p[5]  = 0u;
    p[6]  = (uint8_t)ofs;
    p[7]  = d1;
    p[8]  = d2;
    p[9]  = 0u;
    p[10] = (uint8_t)cw;
    p[11] = (uint8_t)((uint16_t)cw >> 8);
    p[12] = (uint8_t)ch;
    p[13] = 0u;
    p[14] = 0u; p[15] = 0u;
    p[16] = (uint8_t)cur_dst_stride;
    p[17] = (uint8_t)(cur_dst_stride >> 8);
    p[18] = color;
    dma_ptr = p + 32u;
    dma_count++;
}

void blit_spr1(int16_t x, int16_t y, uint8_t table, uint8_t index)
{
    if (table >= 7u || index >= 151u)
        return;
    spr1_info_t info;
    uint32_t ofs = ((uint32_t)table * 151u + index) * sizeof(spr1_info_t);
    reu_read(&info, TYR_SPR1_DIR_XRAM + ofs, sizeof(info));
    if (info.xram_addr == 0 || info.width == 0 || info.height == 0)
        return;
    emit_2d_blit(VICX_DMA_MASKED, x, y, info.width, (uint8_t)info.height,
                 info.xram_addr, info.width);
}

static bool get_font_glyph(uint8_t font, uint8_t style, char ch, spr1_info_t *out)
{
    uint8_t uc = (uint8_t)ch;
    if (font >= 3u || style >= 3u || uc >= 128u)
        return false;
    int8_t gid = font_ascii_map[uc];
    if (gid < 0)
        return false;
    uint32_t idx = (((uint32_t)font * 3u + style) * 128u) + (uint32_t)(uint8_t)gid;
    reu_read(out, TYR_FONT_DIR_XRAM + idx * sizeof(spr1_info_t), sizeof(*out));
    return out->xram_addr != 0 && out->width > 0 && out->height > 0;
}

uint16_t tyr_text_width(uint8_t font, const char *s)
{
    uint16_t w = 0;
    spr1_info_t g;
    while (*s)
    {
        char c = *s++;
        if (c == ' ')
            w += (font == TYR_FONT_TINY) ? 4u : 6u;
        else if (get_font_glyph(font, TYR_STYLE_SILVER, c, &g))
            w += (uint16_t)(g.width + 1u);
    }
    return w;
}

void tyr_draw_text(int16_t x, int16_t y, uint8_t font, uint8_t style,
                   bool shadow, const char *s)
{
    spr1_info_t g, gs;
    while (*s)
    {
        char c = *s++;
        if (c == ' ')
        {
            x += (font == TYR_FONT_TINY) ? 4 : 6;
            continue;
        }
        if (get_font_glyph(font, style, c, &g))
        {
            if (shadow && get_font_glyph(font, TYR_STYLE_SHADOW, c, &gs))
                emit_2d_blit(VICX_DMA_MASKED, (int16_t)(x + 1), (int16_t)(y + 1),
                             (uint8_t)gs.width, (uint8_t)gs.height, gs.xram_addr, (uint8_t)gs.width);
            emit_2d_blit(VICX_DMA_MASKED, x, y,
                         (uint8_t)g.width, (uint8_t)g.height, g.xram_addr, (uint8_t)g.width);
            x += (int16_t)(g.width + 1);
        }
    }
}

void tyr_draw_text_center(int16_t cx, int16_t y, uint8_t font, uint8_t style,
                          bool shadow, const char *s)
{
    uint16_t w = tyr_text_width(font, s);
    tyr_draw_text((int16_t)(cx - (int16_t)(w >> 1)), y, font, style, shadow, s);
}

static const uint32_t dec_p10[8] = {
    10000000UL, 1000000UL, 100000UL, 10000UL, 1000UL, 100UL, 10UL, 1UL
};

__attribute__((noinline))
static void fmt_u32_str(char *buf, uint32_t val, uint8_t start_i)
{
    uint8_t n = 0u;
    bool started = (start_i != 0u);
    for (uint8_t i = start_i; i < 8u; ++i)
    {
        uint8_t d = 0u;
        uint32_t sub = dec_p10[i];
        while (val >= sub)
        {
            val -= sub;
            d++;
        }
        if (d > 0u || started || i == 7u)
        {
            started = true;
            buf[n++] = (char)('0' + d);
        }
    }
    buf[n] = '\0';
}

void tyr_draw_u32(int16_t x, int16_t y, uint8_t font, uint8_t style, uint32_t val)
{
    char buf[9];
    fmt_u32_str(buf, val, 0u);
    tyr_draw_text(x, y, font, style, true, buf);
}

void blit_tile24x28_opaque(int16_t x, int16_t y, uint32_t xram_src)
{
    emit_2d_blit(VICX_DMA_COPY, x, y, 24u, 28u, xram_src, 24u);
}

void blit_tile24x28_masked(int16_t x, int16_t y, uint32_t xram_src)
{
    /* Bit 31 marks 100%-opaque BG2/BG3 tiles -> faster VICX_DMA_COPY */
    uint8_t op = ((uint8_t)(xram_src >> 24) >= 0x80u) ? VICX_DMA_COPY : VICX_DMA_MASKED;
    emit_2d_blit(op, x, y, 24u, 28u, xram_src & 0x00FFFFFFUL, 24u);
}

void blit_sprite2(int16_t x, int16_t y, uint32_t xram_src)
{
    emit_2d_blit(VICX_DMA_MASKED, x, y, 12u, 14u, xram_src, 12u);
}

static uint32_t spr2_pair[2];

void blit_sprite2x2_bank(int16_t x, int16_t y,
                         const spr2_bank_info_t *bank, uint16_t gr_1based)
{
    if (!bank || bank->table_xram == 0 || gr_1based == 0)
        return;
    for (uint8_t r = 0; r < 2u; ++r)
    {
        if (gr_1based > bank->count)
            break;
        spr2_pair[1] = 0;
        reu_read(spr2_pair, bank->table_xram + ((uint32_t)(gr_1based - 1u) << 2),
                 (gr_1based < bank->count) ? 8u : 4u);
        blit_sprite2(x,                 y, spr2_pair[0]);
        blit_sprite2((int16_t)(x + 12), y, spr2_pair[1]);
        gr_1based += 19u;
        y += 14;
    }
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

void hud_draw_vbar(uint16_t x, uint16_t bottom_y, uint8_t val, uint8_t max_val, uint8_t col_base)
{
    if (val > 28u) val = 28u;
    if (max_val > 28u) max_val = 28u;
    uint16_t y = bottom_y;
    for (uint8_t i = 0; i < 28u; ++i, y -= 2u)
    {
        uint8_t c = (i < val) ? (uint8_t)(col_base + 11u) : HUD_OPAQUE_BLACK;
        hud_fill_rect(x, y, 8u, 1u, c);
    }
    if (val < max_val)
    {
        uint16_t cap_y = (uint16_t)(bottom_y - (uint16_t)max_val * 2u);
        hud_fill_rect(x, cap_y, 8u, 1u, (uint8_t)(col_base + 6u));
    }
}

void hud_update_power(uint8_t cur, uint8_t prev)
{
    if (cur > 90u) cur = 90u;
    if (prev == 0xFFu)
    {
        if (cur < 90u) hud_fill_rect(269u, 14u, 8u, (uint16_t)(90u - cur), HUD_OPAQUE_BLACK);
        if (cur > 0u)  hud_fill_rect(269u, (uint16_t)(104u - cur), 8u, cur, 118u);
    }
    else if (cur > prev)
    {
        hud_fill_rect(269u, (uint16_t)(104u - cur), 8u, (uint16_t)(cur - prev), 118u);
    }
    else if (cur < prev)
    {
        hud_fill_rect(269u, (uint16_t)(104u - prev), 8u, (uint16_t)(prev - cur), HUD_OPAQUE_BLACK);
    }
}

void hud_draw_boss_bar(uint8_t cur_hp, uint8_t max_hp)
{
    uint8_t bw = 0u;
    if (max_hp > 0u)
        bw = (uint8_t)(((uint16_t)cur_hp * 120u) / max_hp);
    hud_fill_rect(120u, 189u, 120u, 5u, HUD_OPAQUE_BLACK);
    if (bw > 0u)
        hud_fill_rect(120u, 189u, bw, 5u, 60u);
}

/* Compact 4x5 HUD glyphs: 0..9, 10='F', 11='P', 12='S', 13='L' (4 bits/row in bits 3..0) */
static const uint8_t hud_tiny_glyph[14][5] = {
    { 0x6, 0x9, 0x9, 0x9, 0x6 }, /* 0 */
    { 0x2, 0x6, 0x2, 0x2, 0x7 }, /* 1 */
    { 0xE, 0x1, 0x6, 0x8, 0xF }, /* 2 */
    { 0xE, 0x1, 0x6, 0x1, 0xE }, /* 3 */
    { 0x9, 0x9, 0xF, 0x1, 0x1 }, /* 4 */
    { 0xF, 0x8, 0xE, 0x1, 0xE }, /* 5 */
    { 0x7, 0x8, 0xE, 0x9, 0x6 }, /* 6 */
    { 0xF, 0x1, 0x2, 0x4, 0x4 }, /* 7 */
    { 0x6, 0x9, 0x6, 0x9, 0x6 }, /* 8 */
    { 0x6, 0x9, 0x7, 0x1, 0xE }, /* 9 */
    { 0xF, 0x8, 0xE, 0x8, 0x8 }, /* F */
    { 0xE, 0x9, 0xE, 0x8, 0x8 }, /* P */
    { 0x7, 0x8, 0x6, 0x1, 0xE }, /* S */
    { 0x8, 0x8, 0x8, 0x8, 0xF }, /* L */
};

__attribute__((noinline))
void hud_draw_tiny_glyph(uint16_t x, uint8_t y, uint8_t gid)
{
    for (uint8_t r = 0; r < 5u; ++r)
    {
        uint8_t bits = hud_tiny_glyph[gid][r];
        uint8_t py = (uint8_t)(y + r);
        for (uint8_t c = 0; c < 4u; ++c)
        {
            hud_fill_rect((uint16_t)(x + c), py, 1u, 1u,
                          (bits & 8u) ? 205u : HUD_OPAQUE_BLACK);
            bits <<= 1;
        }
    }
}

__attribute__((noinline))
void hud_draw_u32(uint16_t x, uint8_t y, uint32_t val)
{
    char buf[9];
    if (val > 9999999UL) val = 9999999UL;
    fmt_u32_str(buf, val, 1u);
    for (uint8_t i = 0; buf[i]; ++i, x += 5u)
        hud_draw_tiny_glyph(x, y, (uint8_t)(buf[i] - '0'));
}

void hud_update_fps(void)
{
    fps_frames++;
    uint16_t now = irq_frames;
    uint16_t hz = sys_is_pal ? 50u : 60u;
    if ((uint16_t)(now - fps_start_irq) < hz)
        return;

    uint8_t fps = fps_frames;
    fps_start_irq = now;
    fps_frames = 0;
    if (fps > 99u)
        fps = 99u;
    if (fps == fps_last_shown)
        return;

    if (fps_last_shown == 0xFFu)
    {
        /* Draw static "FPS" label once inside the HUD sidebar well (x=268..314, y=118..126) */
        hud_fill_rect(270u, 119u, 43u, 7u, HUD_OPAQUE_BLACK);
        for (uint8_t k = 0; k < 3u; ++k)
            hud_draw_tiny_glyph((uint16_t)(275u + (uint16_t)k * 5u), 120u, (uint8_t)(10u + k));
    }
    fps_last_shown = fps;

    uint8_t tens = 0u;
    while (fps >= 10u)
    {
        fps -= 10u;
        tens++;
    }
    hud_draw_tiny_glyph(295u, 120u, tens);
    hud_draw_tiny_glyph(300u, 120u, fps);
}

void asset_get_spr2_bank(uint8_t bank_id, spr2_bank_info_t *out)
{
    reu_read(out, TYR_SPR2_DIR_XRAM + ((uint32_t)bank_id << 3), sizeof(*out));
}

uint32_t asset_get_spr2_addr(const spr2_bank_info_t *bank, uint16_t index_1based)
{
    if (!bank || bank->table_xram == 0 || index_1based == 0 || index_1based > bank->count)
        return 0;
    uint32_t addr = 0;
    reu_read(&addr, bank->table_xram + ((uint32_t)(index_1based - 1u) << 2), 4u);
    return addr;
}
