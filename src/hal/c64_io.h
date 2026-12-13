/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * System initialization ($01 = $35, VIC-X frame IRQ), PAL/NTSC 35 Hz tick
 * timing, CIA 1 cycle probes, joystick/keyboard input, and UCI REU loader.
 */
#ifndef HAL_C64_IO_H
#define HAL_C64_IO_H

#include <stdbool.h>
#include <stdint.h>

/* Joystick bitmasks (active-high after inversion) */
#define JOY_UP     0x01u
#define JOY_DOWN   0x02u
#define JOY_LEFT   0x04u
#define JOY_RIGHT  0x08u
#define JOY_FIRE   0x10u

/* CIA 1 / 2 registers */
#define CIA1_PRA   (*(volatile uint8_t *)0xDC00)
#define CIA1_PRB   (*(volatile uint8_t *)0xDC01)
#define CIA1_DDRA  (*(volatile uint8_t *)0xDC02)
#define CIA1_DDRB  (*(volatile uint8_t *)0xDC03)
#define CIA1_TALO  (*(volatile uint8_t *)0xDC04)
#define CIA1_TAHI  (*(volatile uint8_t *)0xDC05)
#define CIA1_ICR   (*(volatile uint8_t *)0xDC0D)
#define CIA1_CRA   (*(volatile uint8_t *)0xDC0E)
#define CIA2_ICR   (*(volatile uint8_t *)0xDD0D)

/* Ultimate Command Interface registers ($DF1C-$DF1F) */
#define UCI_CTRL   (*(volatile uint8_t *)0xDF1C)
#define UCI_CMD    (*(volatile uint8_t *)0xDF1D)
#define UCI_RESP   (*(volatile uint8_t *)0xDF1E)
#define UCI_STAT   (*(volatile uint8_t *)0xDF1F)
#define UCI_ID     0xC9u

/* Frame counter updated by VIC-X frame IRQ (no race on VICX_FRAME) */
extern volatile uint16_t irq_frames;
extern uint8_t           sys_is_pal; /* 1 = PAL (50 Hz), 0 = NTSC (60 Hz) */

/* CIA 1 Timer A cycle probes (up to 6 stage marks per frame) */
#define PROBE_STAGES 6u
extern uint16_t probe_cycles[PROBE_STAGES];

void     sys_init(void);
void     sys_wait_frame(void);
void     sys_wait_tyrian_tick(void);

/* Cycle probes (counts down from $FFFF at 1 MHz phi2 ticks) */
void     probe_begin(void);
void     probe_mark(uint8_t stage);

/* Input */
uint8_t  joy_read(uint8_t port); /* port = 1 or 2 */
void     key_poll(void);
bool     key_down(uint8_t row, uint8_t col);

/* Convenience key checks (valid after key_poll()) */
#define key_space()   key_down(7, 4)
#define key_return()  key_down(0, 1)
#define key_runstop() key_down(7, 7)
#define key_f1()      key_down(0, 4)
#define key_f3()      key_down(0, 5)
#define key_f5()      key_down(0, 6)
#define key_f7()      key_down(0, 3)

/* UI navigation bitmask (debounced edge-triggered) */
#define UI_UP      0x01u
#define UI_DOWN    0x02u
#define UI_LEFT    0x04u
#define UI_RIGHT   0x08u
#define UI_OK      0x10u
#define UI_CANCEL  0x20u

uint8_t  ui_poll_nav(void);

/* UCI REU auto-loader & persistent file I/O (TYRIAN.SAV on SD/USB) */
bool     uci_present(void);
bool     uci_open_read(const char *filename);
void     uci_close(void);
bool     uci_load_reu(const char *filename, const char *expected_sig16);
bool     uci_save_file(const char *filename, const void *data, uint16_t len);

/* Small numeric debug helper (prints 4-digit hex or 5-digit decimal on $0400) */
void     c64_print_u16(uint8_t col, uint8_t row, uint16_t val);

#endif /* HAL_C64_IO_H */
