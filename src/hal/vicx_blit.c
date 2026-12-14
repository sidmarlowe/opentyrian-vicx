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

/* Descriptor staging buffer in $E600-$F3FF (256-byte aligned so no 32-byte
 * descriptor crosses a page boundary; KERNAL unmapped via $01 = $35).
 * Extra +2 slots hold the VRAM_DMA_DONE sentinel fill and VICX_DMA_NONE ($FF) terminator. */
__attribute__((section(".staging"), aligned(256)))
static vicx_dma_desc_t dma_stage[DMA_BATCH_MAX + 2u];

/* Dedicated 1 KB palette scratch so palette fades/filters never touch dma_stage */
__attribute__((section(".staging")))
static uint8_t pal_scratch[1024];
static uint8_t upload_seq = 0u;

/* Cached 40-byte Sprite2 presence bitmasks for active banks (0..3 enemy, 4..10 static) */
#define SPR2_MASK_SLOTS 11u
__attribute__((section(".staging")))
static uint8_t spr2_masks[SPR2_MASK_SLOTS][40];
static const uint8_t bit8_tbl[8] = { 1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u };

static uint8_t  dma_count = 0;
static uint8_t *dma_ptr = (uint8_t *)dma_stage;
static uint16_t frame_blit_total = 0;
static uint16_t last_frame_blits = 0;
static uint8_t  cur_back_buf = 0;
static uint32_t cur_back_vram = VRAM_PLAY_BUF0;
static uint16_t cur_clip_w = PLAY_W;
static uint8_t  cur_clip_h = PLAY_H;
static uint16_t cur_dst_stride = PLAY_STRIDE;
static uint8_t  cur_list_mid = (uint8_t)(VRAM_DMALIST >> 8);
static uint8_t  cur_list_hi  = (uint8_t)(VRAM_DMALIST >> 16);
static uint8_t  cur_batch_max = DMA_BATCH_MAX;
static uint8_t  cur_double_buf = 0; /* 0=single menu, 1=gameplay $00000/$0BE00, 2=menu $00000/$10000 */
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

/* ASCII (33..125) -> Tyrian font glyph index (matching fonthand.c) */
static const int8_t font_ascii_map[93] = {
    26,33,60,61,62,-1,32,64,65,63,84,29,83,28,80,
    79,70,71,72,73,74,75,76,77,78,31,30,-1,85,-1,27,
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
    15,16,17,18,19,20,21,22,23,24,25,68,82,69,-1,-1,
    -1,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,
    49,50,51,52,53,54,55,56,57,58,59,66,81,67
};

/* Pre-initialize C64 staging slots, VRAM_DMA_DONE sentinel, and target VRAM list(s). */
__attribute__((noinline))
static void init_dma_stage(void)
{
    dma_count = 0u;
    dma_ptr   = (uint8_t *)dma_stage;
    memset(dma_stage, 0, sizeof(dma_stage));
    uint8_t *p = &dma_stage[0].next;
    for (uint8_t i = 0; i <= (uint8_t)(DMA_BATCH_MAX + 1u); ++i, p += sizeof(vicx_dma_desc_t))
        *p = VICX_DMA_NONE;
    vicx_p0_set(VRAM_DMA_DONE, VICX_STEP_0);
    VICX_P0_DATA = 0u;
    vicx_list_pending = 0u;
    vicx_list_seq     = 0u;
    vicx_dma_fill_vram(cur_double_buf ? VRAM_DMALIST : VRAM_MENU_DMALIST,
                       cur_double_buf ? 0x2500u : 0x0600u,
                       VICX_DMA_NONE);
}

void vicx_mode_menu(void)
{
    vicx_wait_list_done();
    vicx_dma_wait();
    VICX_CTRL = 0;
    *(volatile uint8_t *)0xD020u = 0u;
    *(volatile uint8_t *)0xD021u = 0u;
    cur_double_buf = 0u;
    cur_back_buf = 0;
    cur_back_vram = VRAM_MENU_SCREEN;
    cur_clip_w = 320u;
    cur_clip_h = 200u;
    cur_dst_stride = 320u;
    cur_list_mid = (uint8_t)(VRAM_MENU_DMALIST >> 8);
    cur_list_hi  = (uint8_t)(VRAM_MENU_DMALIST >> 16);
    cur_batch_max = DMA_MENU_BATCH_MAX;
    init_dma_stage();

    vicx_set_layer0_bitmap8(VRAM_MENU_SCREEN, 320u);

    /* Priority: L0 Menu (3) > L1 (2) > SPR (1) > VIC-II (0, hidden behind L0) */
    vicx_p0_set(VICX_MIXSETUP, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)((3u << 0) | (2u << 2) | (0u << 4) | (1u << 6));
    VICX_CTRL = VICX_CTRL_L0;
}

void vicx_menu_double_buf(bool enable)
{
    cur_double_buf = enable ? 2u : 0u;
    cur_back_buf   = enable ? 1u : 0u;
    cur_back_vram  = enable ? VRAM_MENU_BACKDROP : VRAM_MENU_SCREEN;
}

void vicx_enter_gameplay_state(void)
{
    cur_double_buf = 1u;
    cur_back_buf = 1;
    cur_back_vram = VRAM_PLAY_BUF1;
    cur_clip_w = PLAY_W;
    cur_clip_h = PLAY_H;
    cur_dst_stride = PLAY_STRIDE;
    cur_list_mid = (uint8_t)(VRAM_DMALIST >> 8);
    cur_list_hi  = (uint8_t)(VRAM_DMALIST >> 16);
    cur_batch_max = DMA_BATCH_MAX;
    /* Pre-fill both VRAM_DMALIST ($1C900) and VRAM_DMALIST1 ($1E000..$1EDFF) with $FF */
    init_dma_stage();
    fps_start_irq = irq_frames;
    fps_frames = 0;
    fps_last_shown = 0xFFu;
}

void vicx_menu_load_pic(uint8_t pic_id_1based, bool to_backdrop, bool load_pal)
{
    if (pic_id_1based < 1u || pic_id_1based > 13u)
        return;
    uint8_t idx = (uint8_t)(pic_id_1based - 1u);
    uint32_t dst = to_backdrop ? VRAM_MENU_BACKDROP : VRAM_MENU_SCREEN;
    vicx_dma_copy_xram_to_vram(pic_xram_tbl[idx], dst, 64000u);
    if (load_pal)
        vicx_load_palette_xram(TYR_PAL_BASE_XRAM + ((uint16_t)pic_pal_tbl[idx] << 10));
}

uint8_t vicx_cur_back_buf(void)
{
    return cur_back_buf;
}

void vicx_fade_palette_xram(uint32_t pal_xram, uint8_t steps, bool fade_in)
{
    uint8_t *src = pal_scratch;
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

    /* Cache base palette into dedicated scratch (never touches dma_stage) */
    uint8_t *base = pal_scratch;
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

    /* Wait for any prior async DMA list via VRAM_DMA_DONE sentinel BEFORE updating seq.
     * Also re-enables VICX_IRQ_EN ($04) while blitter is idle so any latched 60 Hz tick runs. */
    vicx_wait_list_done();

    /* Append 1-byte linear VRAM fill writing vicx_list_seq -> VRAM_DMA_DONE ($1FFF0),
     * followed by VICX_DMA_NONE ($FF) list terminator + last-byte upload sentinel. */
    if (++vicx_list_seq == 0u) vicx_list_seq = 1u;
    if (++upload_seq == 0u)    upload_seq = 1u;
    uint8_t *p = dma_ptr;
    for (uint8_t k = 2u; k < 18u; ++k)
        p[k] = 0u;
    p[0]  = VICX_DMA_FILL;
    p[1]  = VICX_DMA_DST_VRAM;
    p[6]  = (uint8_t)(VRAM_DMA_DONE & 0xFFu);
    p[7]  = (uint8_t)((VRAM_DMA_DONE >> 8) & 0xFFu);
    p[8]  = (uint8_t)((VRAM_DMA_DONE >> 16) & 0xFFu);
    p[10] = 1u;
    p[18] = vicx_list_seq;
    p[32] = VICX_DMA_NONE;
    p[63] = upload_seq; /* very last byte of (dma_count + 2) * 32 linear upload */

    /* Linear 32-byte/desc C64->VRAM upload + VRAM readback of the very last byte so
     * VICX_DMA_LIST never starts before the $FF terminator has physically landed in VRAM. */
    uint16_t bytes = (uint16_t)((uint16_t)(dma_count + 2u) << 5);
    uint32_t dst_vram = ((uint32_t)cur_list_hi << 16) | ((uint16_t)cur_list_mid << 8);
    vicx_dma_run0(VICX_DMA_COPY, VICX_DMA_SRC_C64 | VICX_DMA_DST_VRAM,
                  (uint16_t)dma_stage, dst_vram, bytes, 0u);
    VICX_IRQ_EN = 0u;
    uint16_t last = (uint16_t)(((uint16_t)(dma_count + 2u) << 5) - 1u);
    vicx_wait_vram_eq((uint8_t)last, (uint8_t)(cur_list_mid + (uint8_t)(last >> 8)),
                      cur_list_hi, upload_seq);

    /* Point VICX_DMALIST ($2085C) at cur_list_vram. In gameplay, launch asynchronously
     * on alternating VRAM lists ($1C900 / $1E000) with VICX_IRQ_EN = 0 kept masked until
     * vicx_wait_list_done() confirms VRAM_DMA_DONE has retired, overlapping CPU + blitter! */
    vicx_p0_set(VICX_DMALIST, VICX_STEP_1);
    VICX_P0_DATA = 0u;
    VICX_P0_DATA = cur_list_mid;
    VICX_P0_DATA = cur_list_hi;
    vicx_list_pending = 1u;
    VICX_DMA_CMD = VICX_DMA_LIST;
    if (cur_double_buf == 1u)
        cur_list_mid ^= (uint8_t)((VRAM_DMALIST ^ VRAM_DMALIST1) >> 8);
    else
        vicx_wait_list_done();

    frame_blit_total += dma_count;
    dma_count = 0;
    dma_ptr = (uint8_t *)dma_stage;
}

void blit_end_frame_finish(void)
{
    blit_flush();
    vicx_wait_list_done();
    vicx_dma_wait();
    last_frame_blits = frame_blit_total;
}

void blit_flip_front(void)
{
    if (cur_double_buf == 0u)
        return;

    /* Flip Layer 0 base cleanly to the freshly drawn buffer (call right at VBlank) */
    vicx_p0_set(VICX_LAYER0 + 2u, VICX_STEP_1);
    VICX_P0_DATA = (uint8_t)(cur_back_vram & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 8) & 0xFFu);
    VICX_P0_DATA = (uint8_t)((cur_back_vram >> 16) & 0xFFu);

    cur_back_buf ^= 1u;
    cur_back_vram = cur_back_buf
        ? ((cur_double_buf == 1u) ? VRAM_PLAY_BUF1 : VRAM_MENU_BACKDROP)
        : 0UL;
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
    bool is_fill = (op == VICX_DMA_FILL);
    if (!is_fill && xram_src == 0)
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
        if (!is_fill)
        {
            xram_src += sx;
            if (sy != 0)
                xram_src += (uint16_t)((uint16_t)sy * src_stride);
        }
    }

    if (dma_count >= cur_batch_max)
        blit_flush();

    uint16_t ofs = (uint16_t)(dst_row_ofs((uint8_t)y) + (uint16_t)x);
    uint8_t d1 = (uint8_t)(ofs >> 8);
    uint8_t d2 = 0u;
    if (cur_back_buf)
    {
        if (cur_double_buf == 1u)
        {
            uint16_t hi = (uint16_t)d1 + 0xBEu; /* VRAM_PLAY_BUF1 = 0x0BE00 */
            d1 = (uint8_t)hi;
            d2 = (uint8_t)(hi >> 8);
        }
        else
        {
            d2 = 1u; /* VRAM_MENU_BACKDROP = 0x10000 */
        }
    }

    uint8_t *p = dma_ptr;
    p[0]  = op;
    p[1]  = is_fill ? (VICX_DMA_DST_VRAM | VICX_DMA_2D)
                    : (VICX_DMA_SRC_XRAM | VICX_DMA_DST_VRAM | VICX_DMA_2D);
    p[2]  = is_fill ? 0u : (uint8_t)xram_src;
    p[3]  = is_fill ? 0u : (uint8_t)(xram_src >> 8);
    p[4]  = is_fill ? 0u : (uint8_t)(xram_src >> 16);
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
    p[18] = is_fill ? (uint8_t)xram_src : 0u;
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
    emit_2d_blit(VICX_DMA_FILL, x, y, w, (uint8_t)h, color, 0u);
}

void blit_glyph_masked(int16_t x, int16_t y, const spr1_info_t *g)
{
    if (g->xram_addr != 0 && g->width != 0 && g->height != 0)
        emit_2d_blit(VICX_DMA_MASKED, x, y,
                     g->width, (uint8_t)g->height, g->xram_addr, g->width);
}

void blit_spr1(int16_t x, int16_t y, uint8_t table, uint8_t index)
{
    if (table >= 7u || index >= 151u)
        return;
    static const uint16_t tbl151[7] = { 0u, 151u, 302u, 453u, 604u, 755u, 906u };
    spr1_info_t info;
    uint16_t ofs = (uint16_t)((tbl151[table] + index) << 3);
    reu_read(&info, TYR_SPR1_DIR_XRAM + ofs, sizeof(info));
    blit_glyph_masked(x, y, &info);
}

static bool get_font_glyph(uint8_t font, uint8_t style, char ch, spr1_info_t *out)
{
    uint8_t uc = (uint8_t)ch;
    if (font >= 3u || style >= 3u || uc < 33u || uc > 125u)
        return false;
    int8_t gid = font_ascii_map[uc - 33u];
    if (gid < 0)
        return false;
    uint16_t idx = (uint16_t)(((uint16_t)((font << 1) + font + style) << 7) + (uint8_t)gid);
    reu_read(out, TYR_FONT_DIR_XRAM + (uint16_t)(idx << 3), sizeof(*out));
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
                blit_glyph_masked((int16_t)(x + 1), (int16_t)(y + 1), &gs);
            blit_glyph_masked(x, y, &g);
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

__attribute__((noinline))
static uint8_t *spr2_mask_ptr(uint8_t slot)
{
    /* slot * 40 = (slot << 5) + (slot << 3), zero multiply */
    uint16_t ofs = (uint16_t)(((uint16_t)slot << 5) + ((uint16_t)slot << 3));
    return &spr2_masks[0][0] + ofs;
}

void blit_sprite2x2_step(int16_t x, int16_t y,
                         const spr2_bank_info_t *bank, uint16_t gr_1based, int8_t cstep)
{
    for (uint8_t r = 0; r < 2u; ++r, gr_1based += 19u, y += 14)
    {
        blit_sprite2(x, y, asset_get_spr2_addr(bank, gr_1based));
        blit_sprite2((int16_t)(x + 12), y,
                     asset_get_spr2_addr(bank, (uint16_t)(gr_1based + cstep)));
    }
}

void blit_sprite2x2_bank(int16_t x, int16_t y,
                         const spr2_bank_info_t *bank, uint16_t gr_1based)
{
    blit_sprite2x2_step(x, y, bank, gr_1based, 1);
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
        return (uint16_t)((((uint16_t)row << 3) - row) + (uint8_t)(col - 32u));
    }
    return (uint16_t)((row == 23u ? 162u : 202u) + col);
}

__attribute__((noinline))
static uint16_t hud_p0_tile_row(uint8_t col, uint8_t row, uint8_t ty, uint8_t tx)
{
    uint16_t tid = hud_tile_id(col, row);
    if (tid != 0u)
        vicx_p0_set(VRAM_HUD_TILES + ((uint32_t)tid << 6) + ((uint16_t)ty << 3) + tx, VICX_STEP_1);
    return tid;
}

void hud_fill_rect(uint16_t x, uint8_t y, uint16_t w, uint8_t h, uint8_t color)
{
    uint8_t c = (color == 0) ? HUD_OPAQUE_BLACK : color;
    uint16_t ye16 = (uint16_t)y + h;
    uint8_t y_end = (ye16 > 200u) ? 200u : (uint8_t)ye16;
    uint16_t x_end = x + w;
    if (x_end > 320u)
        x_end = 320u;
    for (uint8_t py = y; py < y_end; ++py)
    {
        uint8_t row = (uint8_t)(py >> 3);
        uint8_t ty  = (uint8_t)(py & 7u);
        uint16_t px = x;
        while (px < x_end)
        {
            uint8_t tx   = (uint8_t)(px & 7u);
            uint8_t span = (uint8_t)(8u - tx);
            if ((uint16_t)(px + span) > x_end)
                span = (uint8_t)(x_end - px);
            if (hud_p0_tile_row((uint8_t)(px >> 3), row, ty, tx) != 0u)
            {
                for (uint8_t i = 0; i < span; ++i)
                    VICX_P0_DATA = c;
            }
            px += span;
        }
    }
}

void hud_draw_vbar(uint16_t x, uint8_t bottom_y, uint8_t val, uint8_t max_val, uint8_t col_base)
{
    if (val > 28u) val = 28u;
    if (max_val > 28u) max_val = 28u;
    uint8_t y = bottom_y;
    for (uint8_t i = 0; i < 28u; ++i, y -= 2u)
    {
        uint8_t c = (i < val) ? (uint8_t)(col_base + 11u) : HUD_OPAQUE_BLACK;
        hud_fill_rect(x, y, 8u, 1u, c);
    }
    if (val < max_val)
    {
        uint8_t cap_y = (uint8_t)(bottom_y - (uint8_t)(max_val << 1));
        hud_fill_rect(x, cap_y, 8u, 1u, (uint8_t)(col_base + 6u));
    }
}

void hud_update_power(uint8_t cur, uint8_t prev)
{
    if (cur > 90u) cur = 90u;
    if (prev == 0xFFu)
    {
        if (cur < 90u) hud_fill_rect(269u, 14u, 8u, (uint8_t)(90u - cur), HUD_OPAQUE_BLACK);
        if (cur > 0u)  hud_fill_rect(269u, (uint8_t)(104u - cur), 8u, cur, 118u);
    }
    else if (cur > prev)
    {
        hud_fill_rect(269u, (uint8_t)(104u - cur), 8u, (uint8_t)(cur - prev), 118u);
    }
    else if (cur < prev)
    {
        hud_fill_rect(269u, (uint8_t)(104u - prev), 8u, (uint8_t)(prev - cur), HUD_OPAQUE_BLACK);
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
        uint8_t py   = (uint8_t)(y + r);
        uint16_t px  = x;
        uint16_t tid = 0u;
        for (uint8_t c = 0; c < 4u; ++c, ++px)
        {
            if (c == 0u || (px & 7u) == 0u)
                tid = hud_p0_tile_row((uint8_t)(px >> 3), (uint8_t)(py >> 3),
                                      (uint8_t)(py & 7u), (uint8_t)(px & 7u));
            if (tid != 0u)
                VICX_P0_DATA = (bits & 8u) ? 205u : HUD_OPAQUE_BLACK;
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
        uint16_t gx = 275u;
        for (uint8_t k = 10u; k < 13u; ++k, gx += 5u)
            hud_draw_tiny_glyph(gx, 120u, k);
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
    out->reserved = 0xFFFFu;
}

void asset_cache_spr2_mask(uint8_t slot, spr2_bank_info_t *bank)
{
    if (!bank || bank->table_xram == 0 || slot >= SPR2_MASK_SLOTS)
        return;
    reu_read(spr2_mask_ptr(slot), bank->table_xram - 40UL, 38u);
    bank->reserved = slot;
}

uint32_t asset_get_spr2_addr(const spr2_bank_info_t *bank, uint16_t index_1based)
{
    if (!bank || bank->table_xram == 0 || index_1based == 0 || index_1based > bank->count)
        return 0;
    uint16_t i = (uint16_t)(index_1based - 1u);
    if (bank->reserved < SPR2_MASK_SLOTS)
    {
        const uint8_t *m = spr2_mask_ptr((uint8_t)bank->reserved);
        if ((m[i >> 3] & bit8_tbl[i & 7u]) == 0u)
            return 0;
    }
    /* i * 168 = (((i * 5) * 4) + i) * 8 (max 303 * 168 = 50,904, fits uint16_t!) */
    uint16_t t = (uint16_t)((i << 2) + i);
    uint16_t ofs = (uint16_t)(((t << 2) + i) << 3);
    return bank->table_xram + ofs;
}
