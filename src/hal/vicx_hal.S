/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Core 6502 assembly primitives for VIC-X unlock, REU DMA, and C64U Turbo.
 */

.text

/* void vicx_unlock(void) */
.global vicx_unlock
vicx_unlock:
    sei
    lda #0x56
    sta 0xD06F
    lda #0x58
    sta 0xD06F
    lda #0x21
    sta 0xD06F
    rts

/* void vicx_lock(void) */
.global vicx_lock
vicx_lock:
    lda #0x00
    sta 0xD06F
    rts

/* void c64u_turbo_enable(void)
 * Enables C64 Ultimate turbo registers ($D031 / $D030) when available.
 * Bit 7 of $D031 disables badline CPU stalls; low nibble $0F selects max speed.
 */
.global c64u_turbo_enable
c64u_turbo_enable:
    lda #0x01
    sta 0xD030
    lda #0x8F
    sta 0xD031
    rts

/* void vicx_dma_wait(void)
 * Require 128 consecutive non-busy $D05A reads (~24 us at 48 MHz, ~128 us at 1 MHz)
 * so a turbo CPU never slips through an inter-descriptor or SDRAM refresh gap. */
.global vicx_dma_wait
vicx_dma_wait:
1:
    ldx #128
2:
    lda 0xD05A
    bmi 1b
    dex
    bne 2b
    rts

/* void vicx_wait_vblank(void)
 * Waits for raster line 251 (start of lower border / VBlank).
 */
.global vicx_wait_vblank
vicx_wait_vblank:
1:
    lda 0xD011
    bmi 1b
2:
    lda 0xD012
    cmp #251
    bne 2b
    rts
