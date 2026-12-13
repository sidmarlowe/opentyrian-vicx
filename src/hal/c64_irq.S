/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Low-level 6502 IRQ/NMI vectors and KERNAL unmapping ($01 = $35).
 * Saves only A so llvm-mos imaginary zero-page registers remain untouched.
 */

.bss
.global irq_frames
irq_frames:
    .word 0

.text

/* void sys_install_irq_asm(void)
 * Disables CIA IRQs, banks out BASIC + KERNAL ($01 = $35), installs native
 * NMI/IRQ vectors at $FFFA/$FFFE, enables VIC-X frame IRQ, and re-enables IRQ.
 */
.global sys_install_irq_asm
sys_install_irq_asm:
    sei
    lda #0x7F
    sta 0xDC0D          /* disable all CIA 1 IRQs */
    sta 0xDD0D          /* disable all CIA 2 NMIs */
    lda 0xDC0D          /* acknowledge pending */
    lda 0xDD0D
    lda #0x00
    sta 0xD01A          /* disable VIC-II raster/sprite IRQs */
    lda #0xFF
    sta 0xD019          /* clear VIC-II IRQ status */

    lda #0x35           /* RAM at $A000-$CFFF & $E000-$FFFF, I/O at $D000-$DFFF */
    sta 0x01

    lda #<nmi_stub
    sta 0xFFFA
    lda #>nmi_stub
    sta 0xFFFB

    lda #<vicx_irq_handler
    sta 0xFFFE
    lda #>vicx_irq_handler
    sta 0xFFFF

    lda #0x04           /* VICX_IRQ_FRAME */
    sta 0xD04A          /* clear any pending VIC-X frame IRQ */
    sta 0xD049          /* enable VIC-X frame IRQ */
    cli
    rts

nmi_stub:
    rti

vicx_irq_handler:
    pha
    lda 0xD04A          /* VICX_IRQ_STAT */
    and #0x04           /* VICX_IRQ_FRAME */
    beq 1f
    sta 0xD04A          /* write 1 to clear */
    inc irq_frames
    bne 2f
    inc irq_frames + 1
2:
    jsr sid_irq_tick
1:
    pla
    rti
