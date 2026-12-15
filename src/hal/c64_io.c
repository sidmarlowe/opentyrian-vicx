/*
 * OpenTyrian for C64 Ultimate / VIC-X
 * Copyright (C) 2026 Sid Marlowe
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * System initialization, PAL/NTSC 35 Hz logical tick timer, CIA 1 cycle
 * probes, joystick & keyboard matrix input, and UCI REU auto-loader.
 */
#include "hal/c64_io.h"
#include "hal/sid_audio.h"
#include "hal/vicx.h"

#include <string.h>

extern void sys_install_irq_asm(void);

uint8_t  sys_is_pal = 1;
uint16_t probe_cycles[PROBE_STAGES];

static uint16_t probe_last_t = 0;
static uint16_t last_irq_frame = 0;
static uint16_t tick_accum = 0;
static uint8_t  key_matrix[8];

/* Read free-running CIA 1 Timer A (counts down from $FFFF) tear-free */
static uint16_t cia_timer_read(void)
{
    uint8_t hi1, lo, hi2;
    do {
        hi1 = CIA1_TAHI;
        lo  = CIA1_TALO;
        hi2 = CIA1_TAHI;
    } while (hi1 != hi2);
    return (uint16_t)(((uint16_t)hi1 << 8) | lo);
}

void sys_init(void)
{
    /* Read KERNAL PAL/NTSC flag ($02A6: 1 = PAL 50 Hz, 0 = NTSC 60 Hz)
     * before unmapping KERNAL. */
    sys_is_pal = (*(volatile uint8_t *)0x02A6) ? 1u : 0u;

    /* Start CIA 1 Timer A as a free-running 16-bit phi2 cycle counter */
    CIA1_CRA  = 0x00;
    CIA1_TALO = 0xFF;
    CIA1_TAHI = 0xFF;
    CIA1_CRA  = 0x11; /* load + continuous start */

    /* Configure CIA 1 ports for joystick reads by default */
    CIA1_DDRA = 0x00;
    CIA1_DDRB = 0x00;

    /* Unmap KERNAL ($01 = $35) and enable VIC-X frame IRQ */
    sys_install_irq_asm();

    last_irq_frame = irq_frames;
    tick_accum = 0;
}

void sys_wait_frame(void)
{
    uint16_t f = irq_frames;
    while (irq_frames == f)
        ;
    last_irq_frame = irq_frames;
    sid_service();
}

__attribute__((noinline))
static void credit_vblanks(uint16_t now)
{
    uint16_t elapsed = (uint16_t)(now - last_irq_frame);
    last_irq_frame = now;
    if (elapsed > 4u)
        elapsed = 4u;
    tick_accum += (uint16_t)(elapsed * 35u);
}

/* Fixed-point accumulator pacing logic to ~35 Hz on both PAL (50 Hz) and NTSC (60 Hz).
 * Each display frame adds 35; when accum >= hz (50 or 60), one Tyrian tick fires. */
void sys_wait_tyrian_tick(void)
{
    const uint16_t hz = sys_is_pal ? 50u : 60u;
    uint16_t entry_f = irq_frames;

    /* Credit any VBlanks that occurred while rendering the current frame */
    if (entry_f != last_irq_frame)
        credit_vblanks(entry_f);

    /* Always wait for a fresh VBlank edge (and until tick_accum >= hz) so
     * blit_flip_front() always runs inside VBlank with zero screen tearing. */
    do {
        sid_service();
        uint16_t now = irq_frames;
        if (now != last_irq_frame)
            credit_vblanks(now);
    } while (last_irq_frame == entry_f || tick_accum < hz);

    tick_accum -= hz;
    if (tick_accum >= hz)
        tick_accum = (uint16_t)(hz - 1u);
}

void probe_begin(void)
{
    probe_last_t = cia_timer_read();
}

void probe_mark(uint8_t stage)
{
    uint16_t now = cia_timer_read();
    probe_cycles[stage] = (uint16_t)(probe_last_t - now);
    probe_last_t = now;
}

uint8_t joy_read(uint8_t port)
{
    CIA1_DDRA = 0x00;
    CIA1_DDRB = 0x00;
    uint8_t raw = (port == 1u) ? CIA1_PRB : CIA1_PRA;
    return (uint8_t)((~raw) & 0x1Fu);
}

void key_poll(void)
{
    CIA1_DDRA = 0xFF;
    CIA1_DDRB = 0x00;
    uint8_t mask = 1u;
    for (uint8_t r = 0; r < 8u; ++r, mask <<= 1)
    {
        CIA1_PRA = (uint8_t)(~mask);
        key_matrix[r] = (uint8_t)(~CIA1_PRB);
    }
    CIA1_PRA = 0xFF;
    CIA1_DDRA = 0x00;
}

bool key_down(uint8_t row, uint8_t col)
{
    if (row >= 8u || col >= 8u)
        return false;
    return (key_matrix[row] & (uint8_t)(1u << col)) != 0;
}

static uint8_t ui_prev_raw = 0u;
static uint8_t ui_hold_cnt = 0u;

uint8_t ui_poll_nav(void)
{
    uint8_t joy = joy_read(2u);
    key_poll();

    uint8_t cur = 0u;
    if ((joy & JOY_UP)    || key_down(1, 1)) cur |= UI_UP;     /* W */
    if ((joy & JOY_DOWN)  || key_down(1, 5)) cur |= UI_DOWN;   /* S */
    if ((joy & JOY_LEFT)  || key_down(1, 2)) cur |= UI_LEFT;   /* A */
    if ((joy & JOY_RIGHT) || key_down(2, 2)) cur |= UI_RIGHT;  /* D */
    if ((joy & JOY_FIRE)  || key_space() || key_return()) cur |= UI_OK;
    if (key_runstop()) cur |= UI_CANCEL;

    uint8_t edges = (uint8_t)(cur & (uint8_t)(~ui_prev_raw));
    if (cur == ui_prev_raw && (cur & (UI_UP | UI_DOWN | UI_LEFT | UI_RIGHT)))
    {
        if (++ui_hold_cnt >= 12u)
        {
            ui_hold_cnt = 8u;
            edges |= (uint8_t)(cur & (UI_UP | UI_DOWN | UI_LEFT | UI_RIGHT));
        }
    }
    else
    {
        ui_hold_cnt = 0u;
    }
    ui_prev_raw = cur;
    return edges;
}

/* --- Ultimate Command Interface (UCI) REU auto-loader --- */

bool uci_present(void)
{
    return UCI_CMD == UCI_ID;
}

static bool uci_exec(void)
{
    UCI_CTRL = 0x01; /* push command */

    /* Wait until command completes (busy bit 0 clear & not state $10 processing) */
    uint8_t p = 255u;
    uint16_t spins = 0;
    for (;;)
    {
        uint8_t st = UCI_CTRL;
        if ((st & 0x31u) != 0x10u && (st & 0x01u) == 0u)
            break;
        if (++spins == 0u)
        {
            if (--p == 0u)
            {
                UCI_CTRL = 0x04; /* abort on timeout */
                return false;
            }
        }
    }

    /* Drain response data (not needed) */
    while (UCI_CTRL & 0x80u)
        (void)UCI_RESP;

    /* Read status string (first 2 bytes must be "00") */
    uint8_t s0 = 0, s1 = 0;
    uint8_t idx = 0;
    while (UCI_CTRL & 0x40u)
    {
        uint8_t b = UCI_STAT;
        if (idx == 0) s0 = b;
        else if (idx == 1) s1 = b;
        idx++;
    }

    uint8_t ctrl = UCI_CTRL;
    if (ctrl & 0x30u)
        UCI_CTRL = 0x02; /* acknowledge data state */
    if (ctrl & 0x08u)
    {
        UCI_CTRL = 0x08; /* clear error */
        return false;
    }

    uint8_t wait = 0;
    while ((UCI_CTRL & 0x02u) && ++wait)
        ;

    return (s0 == '0' && s1 == '0');
}

__attribute__((noinline))
void uci_close(void)
{
    UCI_CMD = 0x01;
    UCI_CMD = 0x03; /* CLOSE_FILE */
    (void)uci_exec();
}

__attribute__((noinline))
static bool uci_open_mode(uint8_t mode, const char *filename)
{
    for (uint8_t attempt = 0u; attempt < 3u; ++attempt)
    {
        if (attempt != 0u)
        {
            UCI_CMD = 0x01;
            UCI_CMD = (attempt == 1u) ? 0x17u : 0x11u; /* COPY_HOME_PATH, then CHANGE_DIR "/SD" */
            if (attempt == 2u)
            {
                UCI_CMD = '/';
                UCI_CMD = 'S';
                UCI_CMD = 'D';
            }
            (void)uci_exec();
        }
        UCI_CMD = 0x01; /* DOS1 target */
        UCI_CMD = 0x02; /* OPEN_FILE */
        UCI_CMD = mode;
        for (const char *p = filename; *p; ++p)
            UCI_CMD = (uint8_t)*p;
        if (uci_exec())
            return true;
    }
    return false;
}

bool uci_open_read(const char *filename)
{
    return uci_open_mode(0x01u, filename);
}

bool uci_load_reu(const char *filename, const char *expected_sig16)
{
    if (!uci_present())
        return false;

    UCI_CTRL = 0x0C; /* abort pending + clear error */

    if (!uci_open_read(filename))
        return false;

    /* DOS1 LOAD_REU: dest = 0, length = 16 MB ($01000000) */
    UCI_CMD = 0x01;
    UCI_CMD = 0x21;
    for (uint8_t z = 0; z < 7u; ++z)
        UCI_CMD = 0x00;
    UCI_CMD = 0x01;
    bool ok = uci_exec();

    uci_close();

    if (!ok)
        return false;
    return reu_check_sig(expected_sig16);
}

bool uci_save_file(const char *filename, const void *data, uint16_t len)
{
    if (!uci_present())
        return false;

    UCI_CTRL = 0x0C;
    if (!uci_open_mode(0x0Au, filename)) /* FA_WRITE | FA_CREATE_ALWAYS */
        return false;

    const uint8_t *p = (const uint8_t *)data;
    uint16_t rem = len;
    bool ok = true;
    while (rem > 0u && ok)
    {
        uint16_t chunk = (rem > 256u) ? 256u : rem;
        UCI_CMD = 0x01;
        UCI_CMD = 0x05; /* WRITE_DATA */
        UCI_CMD = 0x00;
        UCI_CMD = 0x00;
        for (uint16_t i = 0; i < chunk; ++i)
            UCI_CMD = p[i];
        ok = uci_exec();
        p += chunk;
        rem -= chunk;
    }

    uci_close();
    return ok;
}

void c64_print_u16(uint8_t col, uint8_t row, uint16_t val)
{
    char buf[6];
    buf[5] = '\0';
    for (int8_t i = 4; i >= 0; --i)
    {
        buf[i] = (char)('0' + (val % 10u));
        val /= 10u;
    }
    c64_print(col, row, buf);
}
