/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * High-speed VIC-X 2D DMA blitter, descriptor list staging, gameplay/menu
 * video modes, and writable Layer 1 TILE8 HUD helpers.
 */
#ifndef HAL_VICX_BLIT_H
#define HAL_VICX_BLIT_H

#include "hal/vicx.h"

#include <stdbool.h>
#include <stdint.h>

/* Playfield dimensions (exact Tyrian 1:1 viewport) */
#define PLAY_W             264
#define PLAY_H             184
#define PLAY_STRIDE        264u
#define PLAY_BUF_BYTES     48576u /* 264 * 184 */

/* Gameplay Mode 128 KB VRAM layout */
#define VRAM_PLAY_BUF0     0x00000UL /* 48,576 B ($00000-$0BDBF) */
#define VRAM_PLAY_BUF1     0x0BE00UL /* 48,576 B ($0BE00-$17BBF) */
#define VRAM_HUD_MAP       0x17C00UL /*  4,096 B ($17C00-$18BFF, 64x32x2) */
#define VRAM_HUD_TILES     0x18C00UL /* 15,488 B ($18C00-$1C87F, 242x64) */
#define VRAM_DMALIST       0x1C900UL /*  3,584 B ($1C900-$1D6FF, batch A, 112 descs) */
#define VRAM_DMALIST1      0x1E000UL /*  3,584 B ($1E000-$1EDFF, batch B, 112 descs) */

/* Menu/Shop Mode 128 KB VRAM layout */
#define VRAM_MENU_SCREEN   0x00000UL /* 64,000 B ($00000-$0F9FF, 320x200) */
#define VRAM_MENU_BACKDROP 0x10000UL /* 64,000 B ($10000-$1F9FF, VGAScreen2) */
#define VRAM_MENU_DMALIST  0x0FA00UL /*  1,536 B (48 descs per batch; auto-flushes!) */

/* Font IDs (matching tyrian.shp tables 0..2) and pre-baked color styles */
#define TYR_FONT_LARGE     0u
#define TYR_FONT_SMALL     1u
#define TYR_FONT_TINY      2u

#define TYR_STYLE_SILVER   0u
#define TYR_STYLE_GOLD     1u
#define TYR_STYLE_SHADOW   2u

/* Sprite1 table IDs (matching tyrian.shp tables 0..6) */
#define TYR_SPR1_PLANETS   3u
#define TYR_SPR1_FACES     4u
#define TYR_SPR1_OPTIONS   5u
#define TYR_SPR1_WEAPONS   6u

/* Maximum user descriptors staged in C64 RAM ($E600, 256-B aligned) before flush.
 * +2 extra slots hold the 1-byte VRAM_DMA_DONE sentinel fill and VICX_DMA_NONE terminator. */
#define DMA_BATCH_MAX      110u
#define DMA_MENU_BATCH_MAX 45u

/* Opaque dark-black index used for HUD wells on Layer 1 TILE8 */
#define HUD_OPAQUE_BLACK   0x01u

/* Runtime Sprite2 bank directory entry in XRAM */
typedef struct __attribute__((packed)) {
    uint32_t table_xram;
    uint16_t count;
    uint16_t reserved;
} spr2_bank_info_t;

/* Runtime Sprite1 / Font glyph directory entry in XRAM */
typedef struct __attribute__((packed)) {
    uint32_t xram_addr;
    uint16_t width;
    uint16_t height;
} spr1_info_t;

/* Mode switching & menu picture helpers */
void     vicx_mode_menu(void);
void     vicx_menu_double_buf(bool enable);
void     vicx_enter_gameplay_state(void);
void     vicx_menu_load_pic(uint8_t pic_id_1based, bool to_backdrop, bool load_pal);
void     vicx_menu_copy_backdrop_to_screen(void);
uint8_t  vicx_cur_back_buf(void);
void     vicx_fade_palette_xram(uint32_t pal_xram, uint8_t steps, bool fade_in);
void     vicx_pal_filter(uint32_t pal_xram, int8_t hue, int8_t bright);

/* Frame & batch lifecycle */
void     blit_begin_frame(void);
void     blit_flush(void);
void     blit_end_frame_finish(void);
void     blit_flip_front(void);
void     blit_end_frame_flip(void);
uint16_t blit_last_frame_count(void);

/* Clipped 2D DMA emitters (zero VIC-X register writes per call) */
void     blit_rect_copy_clip(int16_t x, int16_t y, uint8_t w, uint8_t h,
                             uint32_t xram_src, uint16_t src_stride);
void     blit_rect_masked_clip(int16_t x, int16_t y, uint8_t w, uint8_t h,
                               uint32_t xram_src, uint16_t src_stride);
void     blit_fill_clip(int16_t x, int16_t y, uint16_t w, uint16_t h, uint8_t color);

/* Tyrian-specific fast blitters */
void     blit_tile24x28_opaque(int16_t x, int16_t y, uint32_t xram_src);
void     blit_tile24x28_masked(int16_t x, int16_t y, uint32_t xram_src);
void     blit_sprite2(int16_t x, int16_t y, uint32_t xram_src);
void     blit_sprite2x2_step(int16_t x, int16_t y,
                             const spr2_bank_info_t *bank, uint16_t gr_1based, int8_t cstep);
void     blit_sprite2x2_bank(int16_t x, int16_t y,
                             const spr2_bank_info_t *bank, uint16_t gr_1based);
void     blit_spr1(int16_t x, int16_t y, uint8_t table, uint8_t index);
void     blit_glyph_masked(int16_t x, int16_t y, const spr1_info_t *g);

/* Tyrian bitmap font renderer (DMA-accelerated) */
uint16_t tyr_text_width(uint8_t font, const char *s);
void     tyr_draw_text(int16_t x, int16_t y, uint8_t font, uint8_t style,
                       bool shadow, const char *s);
void     tyr_draw_text_center(int16_t cx, int16_t y, uint8_t font, uint8_t style,
                              bool shadow, const char *s);
void     tyr_draw_u32(int16_t x, int16_t y, uint8_t font, uint8_t style, uint32_t val);

/* Layer 1 writable HUD helpers (coordinates in 320x200 screen space) */
void     hud_fill_rect(uint16_t x, uint8_t y, uint16_t w, uint8_t h, uint8_t color);
void     hud_draw_vbar(uint16_t x, uint8_t bottom_y, uint8_t val, uint8_t max_val, uint8_t col_base);
void     hud_update_power(uint8_t cur, uint8_t prev);
void     hud_draw_boss_bar(uint8_t cur_hp, uint8_t max_hp);
void     hud_draw_tiny_glyph(uint16_t x, uint8_t y, uint8_t gid);
void     hud_draw_u32(uint16_t x, uint8_t y, uint32_t val);
void     hud_update_fps(void);

/* XRAM directory fetchers */
void     asset_get_spr2_bank(uint8_t bank_id, spr2_bank_info_t *out);
void     asset_cache_spr2_mask(uint8_t slot, spr2_bank_info_t *bank);
uint32_t asset_get_spr2_addr(const spr2_bank_info_t *bank, uint16_t index_1based);

#endif /* HAL_VICX_BLIT_H */
