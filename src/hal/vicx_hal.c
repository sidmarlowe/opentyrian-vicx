/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Resident VIC-X v1, REU, screen diagnostic, and overlay loader HAL.
 */
#include "vicx.h"
#include "overlay.h"

#include <string.h>

static ovl_id_t active_overlay = OVL_ID_NONE;
static ovl_dir_entry_t ovl_dir_cache[OVL_ID_COUNT];
static bool ovl_dir_loaded = false;

bool vicx_detect(void)
{
    vicx_unlock();
    return (VICX_ID0 == 0x56 && VICX_ID1 == 0x58);
}

void vicx_p0_set(uint32_t addr, uint8_t step)
{
    VICX_P0_ADDRL = (uint8_t)(addr & 0xFFu);
    VICX_P0_ADDRM = (uint8_t)((addr >> 8) & 0xFFu);
    VICX_P0_ADDRH = (uint8_t)(((addr >> 16) & 0x03u) | step);
}

void vicx_dma_submit(uint8_t desc_idx, const vicx_dma_desc_t *desc)
{
    const uint8_t *p = (const uint8_t *)desc;
    vicx_dma_wait();
    vicx_p0_set(VICX_DMADESC + ((uint32_t)desc_idx << 5), VICX_STEP_1);
    for (uint8_t i = 0; i < 32; ++i)
        VICX_P0_DATA = p[i];
    VICX_DMA_CMD = desc_idx;
}

__attribute__((noinline))
void vicx_dma_run0(uint8_t op, uint8_t flags, uint32_t src, uint32_t dst,
                   uint16_t len, uint8_t fill)
{
    vicx_dma_desc_t d;
    memset(&d, 0, sizeof(d));
    d.op    = op;
    d.flags = flags;
    d.src   = src;
    d.dst   = dst;
    d.len   = len;
    d.fill  = fill;
    d.next  = VICX_DMA_NONE;
    vicx_dma_submit(0, &d);
    vicx_dma_wait();
}

void vicx_dma_copy_xram_to_vram(uint32_t xram_src, uint32_t vram_dst, uint16_t len)
{
    vicx_dma_run0(VICX_DMA_COPY, VICX_DMA_SRC_XRAM | VICX_DMA_DST_VRAM, xram_src, vram_dst, len, 0);
}

void vicx_dma_fill_vram(uint32_t vram_dst, uint16_t len, uint8_t value)
{
    vicx_dma_run0(VICX_DMA_FILL, VICX_DMA_DST_VRAM, 0, vram_dst, len, value);
}

void vicx_set_layer0_bitmap8(uint32_t vram_base, uint16_t stride)
{
    vicx_p0_set(VICX_LAYER0, VICX_STEP_1);
    VICX_P0_DATA = VICX_LMODE_BITMAP8;                 /* +0 mode */
    VICX_P0_DATA = 0;                                  /* +1 mapsize */
    VICX_P0_DATA = (uint8_t)(vram_base & 0xFFu);       /* +2 base lo */
    VICX_P0_DATA = (uint8_t)((vram_base >> 8) & 0xFFu);/* +3 base mid */
    VICX_P0_DATA = (uint8_t)((vram_base >> 16) & 0xFFu);/* +4 base hi */
    VICX_P0_DATA = 0;                                  /* +5 tilebase lo */
    VICX_P0_DATA = 0;                                  /* +6 tilebase mid */
    VICX_P0_DATA = 0;                                  /* +7 tilebase hi */
    VICX_P0_DATA = 0;                                  /* +8 scrollx lo */
    VICX_P0_DATA = 0;                                  /* +9 scrollx hi */
    VICX_P0_DATA = 0;                                  /* +10 scrolly lo */
    VICX_P0_DATA = 0;                                  /* +11 scrolly hi */
    VICX_P0_DATA = (uint8_t)(stride & 0xFFu);          /* +12 stride lo */
    VICX_P0_DATA = (uint8_t)((stride >> 8) & 0xFFu);   /* +13 stride hi */
    VICX_P0_DATA = 0;                                  /* +14 palbank */
}

void vicx_load_palette_c64(const uint8_t *rgba_256)
{
    vicx_p0_set(VICX_PALETTE, VICX_STEP_1);
    for (uint16_t i = 0; i < 1024; ++i)
        VICX_P0_DATA = rgba_256[i];
}

void vicx_load_palette_xram(uint32_t xram_addr)
{
    vicx_dma_copy_xram_to_vram(xram_addr, VICX_PALETTE, 1024);
}

void reu_read(void *c64_dst, uint32_t xram_src, uint16_t len)
{
    /* Wait for any active VIC-X DMA list to fully finish across I/O cycles
     * before starting an REU transfer on the shared XRAM/SDRAM bus. */
    while ((VICX_DMA_CMD & VICX_DMA_BUSY) || (VICX_DMA_CMD & VICX_DMA_BUSY))
        ;
    uint16_t dst = (uint16_t)c64_dst;
    REU_C64_LO   = (uint8_t)(dst & 0xFFu);
    REU_C64_HI   = (uint8_t)(dst >> 8);
    REU_ADDR_LO  = (uint8_t)(xram_src & 0xFFu);
    REU_ADDR_MID = (uint8_t)((xram_src >> 8) & 0xFFu);
    REU_ADDR_HI  = (uint8_t)((xram_src >> 16) & 0xFFu);
    REU_LEN_LO   = (uint8_t)(len & 0xFFu);
    REU_LEN_HI   = (uint8_t)(len >> 8);
    REU_CTRL     = 0x00;
    REU_CMD      = REU_CMD_REU_TO_C64;
}

void reu_write(uint32_t xram_dst, const void *c64_src, uint16_t len)
{
    while ((VICX_DMA_CMD & VICX_DMA_BUSY) || (VICX_DMA_CMD & VICX_DMA_BUSY))
        ;
    uint16_t src = (uint16_t)c64_src;
    REU_C64_LO   = (uint8_t)(src & 0xFFu);
    REU_C64_HI   = (uint8_t)(src >> 8);
    REU_ADDR_LO  = (uint8_t)(xram_dst & 0xFFu);
    REU_ADDR_MID = (uint8_t)((xram_dst >> 8) & 0xFFu);
    REU_ADDR_HI  = (uint8_t)((xram_dst >> 16) & 0xFFu);
    REU_LEN_LO   = (uint8_t)(len & 0xFFu);
    REU_LEN_HI   = (uint8_t)(len >> 8);
    REU_CTRL     = 0x00;
    REU_CMD      = REU_CMD_C64_TO_REU;
}

bool reu_check_sig(const char *sig16)
{
    char buf[16];
    reu_read(buf, TYR_REU_SIG_ADDR, 16);
    return memcmp(buf, sig16, 16) == 0;
}

bool ovl_load(ovl_id_t id)
{
    if (id >= OVL_ID_COUNT)
        return false;
    if (active_overlay == id)
        return true;

    if (!ovl_dir_loaded)
    {
        reu_read(ovl_dir_cache, OVL_DIR_XRAM, sizeof(ovl_dir_cache));
        ovl_dir_loaded = true;
    }

    const ovl_dir_entry_t *e = &ovl_dir_cache[id];
    if (e->length == 0 || e->length > OVL_MAX_SIZE)
        return false;

    reu_read((void *)OVL_RUN_ADDR, e->xram_addr, e->length);
    active_overlay = id;
    return true;
}

ovl_id_t ovl_current(void)
{
    return active_overlay;
}

static uint8_t ascii_to_screencode(char c)
{
    if (c >= 'a' && c <= 'z')
        return (uint8_t)(c - 'a' + 1);
    if (c >= 'A' && c <= 'Z')
        return (uint8_t)(c - 'A' + 1);
    return (uint8_t)c;
}

void c64_cls(uint8_t bg, uint8_t fg)
{
    volatile uint8_t *scr = (volatile uint8_t *)0x0400;
    volatile uint8_t *col = (volatile uint8_t *)0xD800;
    VIC_BORDER = bg;
    VIC_BG = bg;
    for (uint16_t i = 0; i < 1000; ++i)
    {
        scr[i] = 0x20;
        col[i] = fg;
    }
}

void c64_print(uint8_t col_x, uint8_t row_y, const char *str)
{
    volatile uint8_t *scr = (volatile uint8_t *)0x0400 + ((uint16_t)row_y * 40u) + col_x;
    while (*str)
    {
        *scr++ = ascii_to_screencode(*str++);
    }
}
