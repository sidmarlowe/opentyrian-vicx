/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * 50 Hz IRQ-driven SID music streamer + 29-patch synthesized SFX engine.
 * Uses $0600 (page 0) and $0700 (page 1) as double-buffered 256-byte music
 * stream pages (reusing unused lower VIC-II text RAM once VIC-X is active).
 * Never touches REU, VIC-X, $D418 digis, or compiler zero-page (__rc0..__rc31).
 */

.equ SID1_BASE,      0xD400
.equ SID2_BASE,      0xD420

.section .staging,"aw",@nobits
.p2align 8
.global sid_page0
.global sid_page1
sid_page0:       .space 256
sid_page1:       .space 256

.bss
.global sid_is_ntsc
.global sid_music_on
.global sid_dual_flag
.global sid_cur_buf
.global sid_pos
.global sid_wait
.global sid_need_refill
.global sid_sfx_req
.global sid_sfx_pend
.global sid_sfx_prio
.global sid_sfx_timer
.global sid_v2_preempt
.global sid_v5_preempt
.global sid1_shadow
.global sid2_shadow

sid_is_ntsc:     .byte 0
sid_ntsc_div:    .byte 0
sid_music_on:    .byte 0
sid_dual_flag:   .byte 0   /* 0x00 = Single-SID, 0x80 = Dual-SID ($D400+$D420) */
sid_cur_buf:     .byte 0   /* 0x00 = $0600, 0x80 = $0700 */
sid_pos:         .byte 0
sid_wait:        .byte 0
sid_need_refill: .byte 0

sid_sfx_req:     .byte 0
sid_sfx_pend:    .byte 0
sid_sfx_prio:    .byte 0
sid_sfx_timer:   .byte 0
sid_sfx_fhi:     .byte 0
sid_sfx_delta:   .byte 0
sid_sfx_wave:    .byte 0
sid_sfx_flags:   .byte 0
sid_v2_preempt:  .byte 0   /* 0x80 while SFX owns SID1 Voice 2 */
sid_v5_preempt:  .byte 0   /* 0x80 while SFX owns SID2 Voice 2 */

sid1_shadow:     .space 21
sid2_shadow:     .space 21

.text

/* Helper: read next byte from active 256-byte stream page at Y, increment Y.
 * Refreshes N/Z flags from A after INY so callers can branch directly on A. */
sid_read_byte:
    bit sid_cur_buf
    bmi 1f
    lda sid_page0,y
    iny
    ora #0
    rts
1:
    lda sid_page1,y
    iny
    ora #0
    rts

/* Helper: write A to SFX target Voice 2 register X (0..6) on SID1 or SID2. */
sfx_write_reg:
    bit sid_dual_flag
    bmi 1f
    sta SID1_BASE + 14,x
    rts
1:
    sta SID2_BASE + 14,x
    rts

/* void sid_irq_tick(void)
 * Called from vicx_irq_handler (A already saved on stack). Preserves X and Y.
 */
.global sid_irq_tick
sid_irq_tick:
    txa
    pha
    tya
    pha

    /* Normalize NTSC 60 Hz -> 50 Hz by skipping 1 of every 6 frames */
    lda sid_is_ntsc
    beq .Ltick_50hz
    inc sid_ntsc_div
    lda sid_ntsc_div
    cmp #6
    bne .Ltick_50hz
    lda #0
    sta sid_ntsc_div
    jmp .Ldone

.Ltick_50hz:
    /* --- Music Streamer --- */
    lda sid_music_on
    beq .Ldo_sfx

    lda sid_wait
    beq .Lstream_run
    dec sid_wait
    jmp .Ldo_sfx

.Lstream_run:
    ldy sid_pos

.Lread_loop:
    jsr sid_read_byte
    bpl .Lend_frame         /* 0x00..0x7F: frame end + wait count */
    cmp #0xFE
    beq .Lnext_page
    cmp #0xC0
    bcs .Lsid2_write

    /* 0x80..0x9F: SID1 ($D400) register write */
    and #0x1F
    tax
    jsr sid_read_byte
    cpx #21
    bcs .Lsid1_store
    sta sid1_shadow,x
    cpx #14
    bcc .Lsid1_store
    bit sid_v2_preempt
    bmi .Lread_loop         /* SFX owns SID1 Voice 2 right now */
.Lsid1_store:
    sta SID1_BASE,x
    jmp .Lread_loop

.Lsid2_write:
    /* 0xC0..0xDF: SID2 ($D420) register write */
    and #0x1F
    tax
    jsr sid_read_byte
    cpx #21
    bcs .Lsid2_chk
    sta sid2_shadow,x
.Lsid2_chk:
    bit sid_dual_flag
    bpl .Lread_loop         /* Dual-SID off -> skip hardware write */
    cpx #14
    bcc .Lsid2_store
    cpx #21
    bcs .Lsid2_store
    bit sid_v5_preempt
    bmi .Lread_loop         /* SFX owns SID2 Voice 2 right now */
.Lsid2_store:
    sta SID2_BASE,x
    jmp .Lread_loop

.Lnext_page:
    lda sid_cur_buf
    eor #0x80
    sta sid_cur_buf
    ldy #0
    lda #1
    sta sid_need_refill
    jmp .Lread_loop

.Lend_frame:
    sta sid_wait
    sty sid_pos

    /* --- 29-Patch Synthesized SFX Engine (with 1-tick ADSR hard-restart) --- */
.Ldo_sfx:
    ldy sid_sfx_req
    beq .Lsfx_check_pend
    sty sid_sfx_pend
    lda #0
    sta sid_sfx_req
    sta sid_sfx_timer

    /* Claim SFX voice preemption flag */
    lda #0x80
    bit sid_dual_flag
    bmi 1f
    sta sid_v2_preempt
    lda #0
    sta sid_v5_preempt
    beq 2f
1:
    sta sid_v5_preempt
    lda #0
    sta sid_v2_preempt
2:
    /* 1-tick SID hard-restart: zero AD/SR and gate off so envelope resets cleanly to 0 */
    lda #0
    ldx #5
    jsr sfx_write_reg
    ldx #6
    jsr sfx_write_reg
    ldx #4
    jsr sfx_write_reg
    jmp .Ldone

.Lsfx_check_pend:
    ldy sid_sfx_pend
    beq .Lsfx_tick
    lda #0
    sta sid_sfx_pend

    lda sfx_dur_tab,y
    sta sid_sfx_timer
    lda sfx_fhi_tab,y
    sta sid_sfx_fhi
    lda sfx_delta_tab,y
    sta sid_sfx_delta
    lda sfx_wave_tab,y
    sta sid_sfx_wave
    lda sfx_flags_tab,y
    sta sid_sfx_flags

    /* Program Voice 2: f_lo=0, f_hi, pw_lo=0, pw_hi, AD, SR, ctrl(gate=1) */
    lda #0
    ldx #0
    jsr sfx_write_reg
    lda sid_sfx_fhi
    ldx #1
    jsr sfx_write_reg
    lda #0
    ldx #2
    jsr sfx_write_reg
    lda sfx_pw_tab,y
    ldx #3
    jsr sfx_write_reg
    lda sfx_ad_tab,y
    ldx #5
    jsr sfx_write_reg
    lda sfx_sr_tab,y
    ldx #6
    jsr sfx_write_reg
    lda sid_sfx_wave
    ora #0x01
    ldx #4
    jsr sfx_write_reg
    jmp .Ldone

.Lsfx_tick:
    lda sid_sfx_timer
    bne 1f
    jmp .Ldone
1:
    dec sid_sfx_timer
    bne 2f
    jmp .Lsfx_finish
2:

    /* Sweep frequency hi with signed delta, clamped to [0x04..0xF8] */
    lda sid_sfx_delta
    beq .Lsfx_special
    bmi .Lsfx_neg
    clc
    adc sid_sfx_fhi
    bcc 1f
    lda #0xF8
1:
    cmp #0xF8
    bcc .Lsfx_set_f
    lda #0xF8
    bne .Lsfx_set_f

.Lsfx_neg:
    clc
    adc sid_sfx_fhi
    bcs 2f
    lda #0x04
2:
    cmp #0x04
    bcs .Lsfx_set_f
    lda #0x04

.Lsfx_set_f:
    sta sid_sfx_fhi

.Lsfx_special:
    /* Flags bit 0: two-tone / rising chime step every 2 frames */
    lda sid_sfx_flags
    and #0x01
    beq .Lsfx_chk_klaxon
    lda sid_sfx_timer
    and #0x03
    bne .Lsfx_chk_klaxon
    lda sid_sfx_fhi
    clc
    adc #0x16
    bcc 3f
    lda #0xF0
3:
    sta sid_sfx_fhi

.Lsfx_chk_klaxon:
    /* Flags bit 1: warning klaxon toggle every 4 frames */
    lda sid_sfx_flags
    and #0x02
    beq .Lsfx_write_f
    lda sid_sfx_timer
    and #0x03
    bne .Lsfx_write_f
    lda sid_sfx_fhi
    eor #0x18
    sta sid_sfx_fhi

.Lsfx_write_f:
    lda sid_sfx_fhi
    ldx #1
    jsr sfx_write_reg

    /* Flags bit 2: release gate 2 ticks early for crisp staccato */
    lda sid_sfx_flags
    and #0x04
    beq .Ldone
    lda sid_sfx_timer
    cmp #2
    bne .Ldone
    lda sid_sfx_wave
    ldx #4
    jsr sfx_write_reg
    jmp .Ldone

.Lsfx_finish:
    lda #0
    sta sid_sfx_prio
    sta sid_v2_preempt
    sta sid_v5_preempt
    /* Gate off and restore music shadow parameters (with gate=0) */
    ldx #6
.Lsfx_rest_loop:
    bit sid_dual_flag
    bmi 1f
    lda sid1_shadow + 14,x
    jmp 2f
1:
    lda sid2_shadow + 14,x
2:
    cpx #4
    bne 3f
    and #0xFE
3:
    jsr sfx_write_reg
    dex
    bpl .Lsfx_rest_loop

.Ldone:
    pla
    tay
    pla
    tax
    rts

/* ---------------------------------------------------------------------------
 * 29 Synthesized SID SFX Patch Tables (index 0 unused, 1..29 = sndmast.h)
 * Flags: 0x01 = rising chime step, 0x02 = klaxon toggle, 0x04 = early release
 * --------------------------------------------------------------------------- */
.rodata
.global sfx_prio_tab

/*               0  W1   W2  HIT  EX4   W5   W6   W7  SEL  EX9  W10 EX11 EX12  W13  W14  W15  SPR WARN ITEM HULL  MG  ZING EX22 CLNK CLCK  W25  W26  SHD  CUR  PWR */
sfx_wave_tab:
    .byte     0x00,0x40,0x80,0x40,0x80,0x20,0x40,0x80,0x80,0x80,0x40,0x80,0x80,0x20,0x40,0x20,0x10,0x40,0x10,0x80,0x80,0x20,0x80,0x10,0x40,0x40,0x80,0x10,0x40,0x40
sfx_ad_tab:
    .byte     0x00,0x03,0x02,0x02,0x09,0x05,0x04,0x07,0x05,0x0B,0x03,0x0A,0x09,0x06,0x04,0x08,0x05,0x04,0x04,0x07,0x01,0x29,0x0C,0x03,0x01,0x05,0x04,0x04,0x01,0x06
sfx_sr_tab:
    .byte     0x00,0x22,0x01,0x21,0x48,0x33,0x32,0x45,0x34,0x6A,0x22,0x58,0x57,0x44,0x32,0x65,0x43,0xA4,0x64,0x45,0x01,0x87,0x7B,0x33,0x01,0x43,0x22,0x43,0x01,0x85
sfx_fhi_tab:
    .byte     0x00,0x68,0x90,0x34,0x2A,0x52,0x84,0x40,0x38,0x22,0x98,0x32,0x26,0x70,0x60,0x3E,0x18,0x48,0x38,0x4A,0xB0,0x24,0x1E,0xB8,0x78,0x74,0x80,0x88,0x64,0x30
sfx_delta_tab:
    .byte     0x00,0xF2,0xEE,0xFA,0xFE,0xF4,0xF0,0xFA,0xFC,0xFF,0xEE,0xFD,0xFE,0xF6,0xF4,0xF8,0x0E,0x00,0x04,0xF6,0xE8,0x06,0xFF,0xFC,0xF0,0xF2,0xF0,0xEC,0xF8,0x06
sfx_pw_tab:
    .byte     0x00,0x04,0x08,0x03,0x08,0x08,0x05,0x08,0x06,0x08,0x03,0x08,0x08,0x08,0x04,0x08,0x08,0x07,0x08,0x08,0x08,0x08,0x08,0x08,0x04,0x05,0x08,0x08,0x03,0x06
sfx_dur_tab:
    .byte     0x00,0x05,0x04,0x04,0x0E,0x07,0x06,0x09,0x07,0x16,0x05,0x10,0x12,0x08,0x06,0x0C,0x0A,0x10,0x0C,0x0A,0x03,0x14,0x1A,0x05,0x03,0x07,0x05,0x06,0x03,0x0E
sfx_flags_tab:
    .byte     0x00,0x04,0x04,0x04,0x00,0x04,0x04,0x00,0x04,0x00,0x04,0x00,0x00,0x04,0x04,0x00,0x00,0x02,0x01,0x00,0x04,0x00,0x00,0x04,0x04,0x04,0x04,0x04,0x04,0x01
sfx_prio_tab:
    .byte     0x00,0x03,0x02,0x04,0x0A,0x04,0x04,0x05,0x08,0x0D,0x03,0x0B,0x0C,0x05,0x04,0x06,0x07,0x0E,0x0C,0x0B,0x02,0x09,0x0F,0x06,0x07,0x04,0x03,0x09,0x06,0x0E
