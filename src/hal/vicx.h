/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Standalone VIC-X v1, REU, UCI, SID, and C64 Ultimate register definitions
 * and low-level HAL declarations.
 */
#ifndef HAL_VICX_H
#define HAL_VICX_H

#include <stdbool.h>
#include <stdint.h>

/* --- VIC-X v1 direct registers ($D040-$D06F, unlocked via "VX!" at $D06F) --- */
#define VICX_UNLOCK      (*(volatile uint8_t *)0xD06F)
#define VICX_KEY1        0x56 /* 'V' */
#define VICX_KEY2        0x58 /* 'X' */
#define VICX_KEY3        0x21 /* '!' */
#define VICX_RELOCK      0x00

#define VICX_ID0         (*(volatile uint8_t *)0xD040)
#define VICX_ID1         (*(volatile uint8_t *)0xD041)
#define VICX_VERSION     (*(volatile uint8_t *)0xD042)
#define VICX_CAP_VRAM    (*(volatile uint8_t *)0xD043) /* 8 KB units ($10 = 128 KB) */
#define VICX_CAP_XRAM    (*(volatile uint8_t *)0xD044) /* MB */
#define VICX_CAP_SPR     (*(volatile uint8_t *)0xD045)
#define VICX_CAP_SPRLINE (*(volatile uint8_t *)0xD046)
#define VICX_CAP_FEAT    (*(volatile uint8_t *)0xD047)
#define VICX_CTRL        (*(volatile uint8_t *)0xD048)
#define VICX_IRQ_EN      (*(volatile uint8_t *)0xD049)
#define VICX_IRQ_STAT    (*(volatile uint8_t *)0xD04A)
#define VICX_FRAME       (*(volatile uint8_t *)0xD04B)

#define VICX_P0_ADDRL    (*(volatile uint8_t *)0xD04C)
#define VICX_P0_ADDRM    (*(volatile uint8_t *)0xD04D)
#define VICX_P0_ADDRH    (*(volatile uint8_t *)0xD04E)
#define VICX_P0_DATA     (*(volatile uint8_t *)0xD04F)

#define VICX_P1_ADDRL    (*(volatile uint8_t *)0xD050)
#define VICX_P1_ADDRM    (*(volatile uint8_t *)0xD051)
#define VICX_P1_ADDRH    (*(volatile uint8_t *)0xD052)
#define VICX_P1_DATA     (*(volatile uint8_t *)0xD053)

#define VICX_DMA_CMD     (*(volatile uint8_t *)0xD05A)
#define VICX_CAP_BLIT    (*(volatile uint8_t *)0xD05B)

/* CTRL bits */
#define VICX_CTRL_L0      0x01
#define VICX_CTRL_L1      0x02
#define VICX_CTRL_SPR     0x04
#define VICX_CTRL_PALMAP  0x08
#define VICX_CTRL_BGTRANS 0x10

/* IRQ bits ($D049 / $D04A) */
#define VICX_IRQ_DMA      0x02
#define VICX_IRQ_FRAME    0x04
#define VICX_IRQ_FAULT    0x08

/* CAP_BLIT ($D05B) bits */
#define VICX_BLIT_FAULT   0x80

/* CAP_FEAT bits */
#define VICX_FEAT_TILES   0x01
#define VICX_FEAT_BITMAP  0x02
#define VICX_FEAT_SPRITES 0x04
#define VICX_FEAT_BLITTER 0x08
#define VICX_FEAT_WINDOWS 0x10

/* Port step codes (bits 3-7 of Px_ADDRH) */
#define VICX_STEP_0       (0u << 3)
#define VICX_STEP_1       (1u << 3)
#define VICX_STEP_2       (2u << 3)
#define VICX_STEP_4       (3u << 3)
#define VICX_STEP_8       (4u << 3)
#define VICX_STEP_32      (6u << 3)
#define VICX_STEP_BACK    0x80u

/* Port address space */
#define VICX_VRAM_BASE    0x00000UL
#define VICX_PALETTE      0x20000UL /* 256 x 4 bytes (R, G, B, 0) */
#define VICX_SPRITES      0x20400UL /* 128 x 8 bytes */
#define VICX_LAYER0       0x20800UL /* 32 bytes */
#define VICX_LAYER1       0x20820UL /* 32 bytes */
#define VICX_MIXSETUP     0x20840UL
#define VICX_DMALIST      0x2085CUL /* 3 bytes */
#define VICX_DMADESC      0x20880UL /* 4 x 32 bytes */

/* Layer modes */
#define VICX_LMODE_TILE4   0x00
#define VICX_LMODE_TILE8   0x01
#define VICX_LMODE_BITMAP4 0x02
#define VICX_LMODE_BITMAP8 0x03
#define VICX_LMODE_TILE16  0x04
#define VICX_LMODE_DOUBLE  0x08

/* Map sizes */
#define VICX_MAP_W32       0x00
#define VICX_MAP_W64       0x01
#define VICX_MAP_H32       0x00
#define VICX_MAP_H64       0x04

/* DMA operations & flags */
#define VICX_DMA_COPY      0
#define VICX_DMA_FILL      1
#define VICX_DMA_MASKED    2
#define VICX_DMA_EXPAND    3
#define VICX_DMA_REMAP     5
#define VICX_DMA_SCALED    6

#define VICX_DMA_SRC_C64   0x00
#define VICX_DMA_SRC_VRAM  0x01
#define VICX_DMA_SRC_XRAM  0x02
#define VICX_DMA_DST_C64   0x00
#define VICX_DMA_DST_VRAM  0x04
#define VICX_DMA_DST_XRAM  0x08
#define VICX_DMA_2D        0x10
#define VICX_DMA_IRQ       0x20
#define VICX_DMA_MIRROR    0x40
#define VICX_DMA_BACKWARD  0x80
#define VICX_DMA_NONE      0xFF
#define VICX_DMA_BUSY      0x80
#define VICX_DMA_LIST      0x04
#define VICX_DMA_PROTECT   0x08

/* --- REU registers ($DF00-$DF0A) --- */
#define REU_STATUS         (*(volatile uint8_t *)0xDF00)
#define REU_CMD            (*(volatile uint8_t *)0xDF01)
#define REU_C64_LO         (*(volatile uint8_t *)0xDF02)
#define REU_C64_HI         (*(volatile uint8_t *)0xDF03)
#define REU_ADDR_LO        (*(volatile uint8_t *)0xDF04)
#define REU_ADDR_MID       (*(volatile uint8_t *)0xDF05)
#define REU_ADDR_HI        (*(volatile uint8_t *)0xDF06)
#define REU_LEN_LO         (*(volatile uint8_t *)0xDF07)
#define REU_LEN_HI         (*(volatile uint8_t *)0xDF08)
#define REU_IRQ            (*(volatile uint8_t *)0xDF09)
#define REU_CTRL           (*(volatile uint8_t *)0xDF0A)

/* Use REU autoload (bit 5 = 1: $B0/$B1) to avoid C64U turbo 1-byte post-buffer clobber */
#define REU_CMD_C64_TO_REU 0xB0
#define REU_CMD_REU_TO_C64 0xB1

/* --- C64 Ultimate turbo registers --- */
#define U64_TURBO_EN       (*(volatile uint8_t *)0xD030)
#define U64_TURBO_SPEED    (*(volatile uint8_t *)0xD031)

/* --- VIC-II & CIA registers --- */
#define VIC_RASTER         (*(volatile uint8_t *)0xD012)
#define VIC_CTRL1          (*(volatile uint8_t *)0xD011)
#define VIC_BORDER         (*(volatile uint8_t *)0xD020)
#define VIC_BG             (*(volatile uint8_t *)0xD021)

/* 32-byte VIC-X DMA descriptor layout */
typedef struct __attribute__((packed)) {
    uint8_t  op;
    uint8_t  flags;
    uint32_t src;
    uint32_t dst;
    uint16_t len;
    uint16_t height;
    uint16_t sstride;
    uint16_t dstride;
    uint8_t  fill;
    uint8_t  trans;
    uint8_t  next;
    uint8_t  remap_lo;
    uint8_t  remap_mid;
    uint8_t  remap_hi;
    uint16_t xstep;
    uint16_t ystep;
    uint8_t  yfrac;
    uint8_t  xfrac;
    uint8_t  reserved[2];
} vicx_dma_desc_t;

/* REU signature at end of 16 MB XRAM ($FFFFF0) */
#define TYR_REU_SIZE       0x1000000UL
#define TYR_REU_SIG_ADDR   0x0FFFFF0UL

/* Command byte for starting DMA lists ($0C protected on 0.1.3+, $04 on older cores) */
extern uint8_t vicx_dma_list_cmd;

/* HAL functions (implemented in src/hal/vicx_hal.S & src/hal/vicx_hal.c) */
void     vicx_unlock(void);
void     vicx_lock(void);
bool     vicx_detect(void);
void     c64u_turbo_enable(void);

void     vicx_p0_set(uint32_t addr, uint8_t step);
void     vicx_dma_wait(void);
void     vicx_dma_submit(uint8_t desc_idx, const vicx_dma_desc_t *desc);
void     vicx_dma_run0(uint8_t op, uint8_t flags, uint32_t src, uint32_t dst,
                       uint16_t len, uint8_t fill);
void     vicx_dma_copy_xram_to_vram(uint32_t xram_src, uint32_t vram_dst, uint16_t len);
void     vicx_dma_fill_vram(uint32_t vram_dst, uint16_t len, uint8_t value);
void     vicx_set_layer0_bitmap8(uint32_t vram_base, uint16_t stride);
void     vicx_load_palette_c64(const uint8_t *rgba_256);
void     vicx_load_palette_xram(uint32_t xram_addr);

void     reu_read(void *c64_dst, uint32_t xram_src, uint16_t len);
void     reu_write(uint32_t xram_dst, const void *c64_src, uint16_t len);
bool     reu_check_sig(const char *sig16);

void     c64_cls(uint8_t bg, uint8_t fg);
void     c64_print(uint8_t col, uint8_t row, const char *str);
void     vicx_wait_vblank(void);

#endif /* HAL_VICX_H */
