#!/usr/bin/env python3
"""
OpenTyrian for C64 Ultimate / VIC-X
Copyright (C) The OpenTyrian Development Team
Copyright (C) 2026 Sid Marlowe

SPDX-License-Identifier: GPL-2.0-or-later

Offline Loudness (LDS / OPL2) to C64 SID register-stream converter.
Parses Tyrian 2.1's `music.mus` (41 songs), runs the authentic 69.5 Hz LDS
sequencer, samples OPL2 channel state at 50 Hz (PAL SID frame rate), detects
delay/echo channels (routed exclusively to Dual-SID voices 3-5 so Single-SID
voices 0-2 stay clean), tracks per-channel OPL2 envelope decay, applies
1-frame lookahead SID hard-restart for crisp note articulation, and emits
256-byte page-aligned delta streams.

Stream opcodes (per 256-byte page):
  0x00..0x7F : End of frame; wait (byte + 1) ticks at 50 Hz.
  0x80..0x98 : Write SID1 ($D400 + (op & 0x1F)) with next byte.
  0xC0..0xD8 : Write SID2 ($D420 + (op & 0x1F)) with next byte (Dual-SID).
  0xFE       : Advance to next pre-fetched 256-byte page (loops cleanly at end).
"""
from __future__ import annotations

import math
import struct
import sys
from pathlib import Path

OP_TABLE = (0x00, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x10, 0x11, 0x12)

OPL_MULT = (0.5, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0,
            8.0, 9.0, 10.0, 10.0, 12.0, 12.0, 15.0, 15.0)

LDS_FREQ = (
    343, 344, 345, 347, 348, 349, 350, 352, 353, 354, 356, 357, 358,
    359, 361, 362, 363, 365, 366, 367, 369, 370, 371, 373, 374, 375,
    377, 378, 379, 381, 382, 384, 385, 386, 388, 389, 391, 392, 393,
    395, 396, 398, 399, 401, 402, 403, 405, 406, 408, 409, 411, 412,
    414, 415, 417, 418, 420, 421, 423, 424, 426, 427, 429, 430, 432,
    434, 435, 437, 438, 440, 442, 443, 445, 446, 448, 450, 451, 453,
    454, 456, 458, 459, 461, 463, 464, 466, 468, 469, 471, 473, 475,
    476, 478, 480, 481, 483, 485, 487, 488, 490, 492, 494, 496, 497,
    499, 501, 503, 505, 506, 508, 510, 512, 514, 516, 518, 519, 521,
    523, 525, 527, 529, 531, 533, 535, 537, 538, 540, 542, 544, 546,
    548, 550, 552, 554, 556, 558, 560, 562, 564, 566, 568, 571, 573,
    575, 577, 579, 581, 583, 585, 587, 589, 591, 594, 596, 598, 600,
    602, 604, 607, 609, 611, 613, 615, 618, 620, 622, 624, 627, 629,
    631, 633, 636, 638, 640, 643, 645, 647, 650, 652, 654, 657, 659,
    662, 664, 666, 669, 671, 674, 676, 678, 681, 683,
)

VIBTAB = (
    0, 13, 25, 37, 50, 62, 74, 86, 98, 109, 120, 131, 142, 152, 162,
    171, 180, 189, 197, 205, 212, 219, 225, 231, 236, 240, 244, 247,
    250, 252, 254, 255, 255, 255, 254, 252, 250, 247, 244, 240, 236,
    231, 225, 219, 212, 205, 197, 189, 180, 171, 162, 152, 142, 131,
    120, 109, 98, 86, 74, 62, 50, 37, 25, 13,
)

TREMTAB = (
    0, 0, 1, 1, 2, 4, 5, 7, 10, 12, 15, 18, 21, 25, 29, 33, 37, 42, 47,
    52, 57, 62, 67, 73, 79, 85, 90, 97, 103, 109, 115, 121, 128, 134,
    140, 146, 152, 158, 165, 170, 176, 182, 188, 193, 198, 203, 208,
    213, 218, 222, 226, 230, 234, 237, 240, 243, 245, 248, 250, 251,
    253, 254, 254, 255, 255, 255, 254, 254, 253, 251, 250, 248, 245,
    243, 240, 237, 234, 230, 226, 222, 218, 213, 208, 203, 198, 193,
    188, 182, 176, 170, 165, 158, 152, 146, 140, 134, 127, 121, 115,
    109, 103, 97, 90, 85, 79, 73, 67, 62, 57, 52, 47, 42, 37, 33, 29,
    25, 21, 18, 15, 12, 10, 7, 5, 4, 2, 1, 1, 0,
)

SONG_TITLES = (
    "ASTEROID DANCE PART 2",
    "ASTEROID DANCE PART 1",
    "BUY/SELL MUSIC",
    "CAMANIS",
    "CAMANISE",
    "DELI SHOP QUARTET",
    "DELI SHOP QUARTET NO. 2",
    "ENDING NUMBER 1",
    "ENDING NUMBER 2",
    "END OF LEVEL",
    "GAME OVER SOLO",
    "GRYPHONS OF THE WEST",
    "SOMEBODY PICK UP THE GRYPHONE",
    "GYGES, WILL YOU HELP ME?",
    "I SPEAK GYGESE",
    "HALLOWEEN RAMBLE",
    "TUNNELING TROLLS",
    "TYRIAN, THE LEVEL",
    "THE MUSICMAN",
    "THE NAVIGATOR",
    "COME BACK TO ME, SAVARA",
    "COME BACK AGAIN TO SAVARA",
    "SPACE JOURNEY 1",
    "SPACE JOURNEY 2",
    "THE FINAL EDGE",
    "START5",
    "PARLANCE",
    "TORM - THE GATHERING",
    "TRANSON",
    "TYRIAN: THE SONG",
    "ZANAC3",
    "ZANACS",
    "RETURN ME TO SAVARA",
    "HIGH SCORE TABLE",
    "ONE MUSTN'T FALL",
    "SARAH'S SONG",
    "A FIELD FOR MAG",
    "ROCK GARDEN",
    "QUEST FOR PEACE",
    "COMPOSITION IN Q",
    "BEER",
)

SID_PAL_SCALE = 16777216.0 / 985248.0
OPL_CLOCK_FACTOR = 49716.0 / (1 << 20)
MAX_FRAMES_PER_SONG = 50 * 150  # cap at 150 seconds


class LdsPatch:
    __slots__ = (
        "mod_misc", "mod_vol", "mod_ad", "mod_sr", "mod_wave",
        "car_misc", "car_vol", "car_ad", "car_sr", "car_wave",
        "feedback", "keyoff", "portamento", "glide", "finetune",
        "vibrato", "vibdelay", "mod_trem", "car_trem", "tremwait",
        "arpeggio", "arp_tab",
    )

    def __init__(self, raw: bytes):
        vals = struct.unpack("<21B12BHHBH6B", raw)
        (
            self.mod_misc, self.mod_vol, self.mod_ad, self.mod_sr, self.mod_wave,
            self.car_misc, self.car_vol, self.car_ad, self.car_sr, self.car_wave,
            self.feedback, self.keyoff, self.portamento, self.glide, self.finetune,
            self.vibrato, self.vibdelay, self.mod_trem, self.car_trem, self.tremwait,
            self.arpeggio,
        ) = vals[:21]
        self.arp_tab = list(vals[21:33])


class LdsChannel:
    __slots__ = (
        "gototune", "lasttune", "packpos", "finetune", "glideto",
        "portspeed", "nextvol", "volmod", "volcar", "vibwait",
        "vibspeed", "vibrate", "trmstay", "trmwait", "trmspeed",
        "trmrate", "trmcount", "trcwait", "trcspeed", "trcrate",
        "trccount", "arp_size", "arp_speed", "keycount", "vibcount",
        "arp_pos", "arp_count", "packwait", "arp_tab",
        "cd_delay", "cd_sound", "cd_high",
        "inst_num", "trig_id", "note_age",
    )

    def __init__(self):
        self.reset()

    def reset(self):
        self.gototune = 0
        self.lasttune = 0
        self.packpos = 0
        self.finetune = 0
        self.glideto = 0
        self.portspeed = 0
        self.nextvol = 0
        self.volmod = 0
        self.volcar = 0
        self.vibwait = 0
        self.vibspeed = 0
        self.vibrate = 0
        self.trmstay = 0
        self.trmwait = 0
        self.trmspeed = 0
        self.trmrate = 0
        self.trmcount = 0
        self.trcwait = 0
        self.trcspeed = 0
        self.trcrate = 0
        self.trccount = 0
        self.arp_size = 0
        self.arp_speed = 0
        self.keycount = 0
        self.vibcount = 0
        self.arp_pos = 0
        self.arp_count = 0
        self.packwait = 0
        self.arp_tab = [0] * 12
        self.cd_delay = 0
        self.cd_sound = 0
        self.cd_high = 0
        self.inst_num = 0
        self.trig_id = 0
        self.note_age = 9999


class LdsPlayer:
    def __init__(self, blob: bytes):
        ofs = 0
        self.mode = blob[ofs]; ofs += 1
        self.speed, = struct.unpack_from("<H", blob, ofs); ofs += 2
        self.init_tempo = blob[ofs]; ofs += 1
        self.pattlen = blob[ofs]; ofs += 1
        self.chandelay = list(blob[ofs:ofs + 9]); ofs += 9
        self.regbd = blob[ofs]; ofs += 1

        numpatch, = struct.unpack_from("<H", blob, ofs); ofs += 2
        self.soundbank = []
        for _ in range(numpatch):
            self.soundbank.append(LdsPatch(blob[ofs:ofs + 46]))
            ofs += 46

        self.numposi, = struct.unpack_from("<H", blob, ofs); ofs += 2
        self.positions = []
        for _ in range(self.numposi * 9):
            patnum, transp = struct.unpack_from("<HB", blob, ofs)
            ofs += 3
            self.positions.append((patnum // 2, transp))

        ofs += 2
        numpatterns = (len(blob) - ofs) // 2
        self.patterns = struct.unpack_from(f"<{numpatterns}H", blob, ofs)

        self.channels = [LdsChannel() for _ in range(9)]
        self.fmchip = bytearray(256)
        self.trig_counter = 0
        self.rewind()

    def rewind(self):
        self.tempo = self.init_tempo
        self.tempo_now = 3
        self.playing = True
        self.songlooped = False
        self.jumping = 0
        self.fadeonoff = 0
        self.allvolume = 0
        self.hardfade = 0
        self.pattplay = 0
        self.posplay = 0
        self.jumppos = 0
        self.mainvolume = 0
        self.loop_target_pos = 0
        for c in self.channels:
            c.reset()
        self.fmchip[:] = b"\x00" * 256
        self.fmchip[0xBD] = self.regbd
        for i in range(9):
            op = OP_TABLE[i]
            self.fmchip[0x40 + op] = 0x3F
            self.fmchip[0x43 + op] = 0x3F
            self.fmchip[0x60 + op] = 0xFF
            self.fmchip[0x63 + op] = 0xFF
            self.fmchip[0x80 + op] = 0xFF
            self.fmchip[0x83 + op] = 0xFF

    def _setreg(self, reg: int, val: int):
        self.fmchip[reg & 0xFF] = val & 0xFF

    def _setreg_adv(self, reg: int, mask: int, val: int):
        r = reg & 0xFF
        self.fmchip[r] = ((self.fmchip[r] & mask) | val) & 0xFF

    def _set_freq(self, ch_num: int, tune: int, key_on: bool | None = None):
        freq = LDS_FREQ[tune % 192]
        octave = max(0, min(7, tune // 192 - 1))
        self._setreg(0xA0 + ch_num, freq & 0xFF)
        val = ((octave << 2) + (freq >> 8)) & 0xDF
        if key_on is True:
            self._setreg(0xB0 + ch_num, val | 0x20)
        elif key_on is False:
            self._setreg(0xB0 + ch_num, val)
        else:
            self._setreg_adv(0xB0 + ch_num, 0x20, val)

    def _playsound(self, inst_num: int, ch_num: int, tunehigh: int):
        if inst_num >= len(self.soundbank):
            return
        c = self.channels[ch_num]
        inst = self.soundbank[inst_num]
        regnum = OP_TABLE[ch_num]

        tunehigh = (tunehigh + (((inst.finetune + c.finetune + 0x80) & 0xFF) - 0x80)) & 0xFFFF

        if not inst.arpeggio:
            arpcalc = (inst.arp_tab[0] << 4) & 0xFFFF
            if arpcalc > 0x800:
                tunehigh = (tunehigh - (arpcalc ^ 0xFF0) - 16) & 0xFFFF
            else:
                tunehigh = (tunehigh + arpcalc) & 0xFFFF

        if c.glideto != 0:
            c.gototune = tunehigh
            c.portspeed = c.glideto
            c.glideto = 0
            c.finetune = 0
            return

        self._setreg(0x20 + regnum, inst.mod_misc)
        volcalc = inst.mod_vol
        if not c.nextvol or not (inst.feedback & 1):
            c.volmod = volcalc
        else:
            c.volmod = (volcalc & 0xC0) | (((volcalc & 0x3F) * c.nextvol) >> 6)

        if (inst.feedback & 1) == 1 and self.allvolume != 0:
            self._setreg(0x40 + regnum, ((c.volmod & 0xC0) | (((c.volmod & 0x3F) * self.allvolume) >> 8)) ^ 0x3F)
        else:
            self._setreg(0x40 + regnum, c.volmod ^ 0x3F)
        self._setreg(0x60 + regnum, inst.mod_ad)
        self._setreg(0x80 + regnum, inst.mod_sr)
        self._setreg(0xE0 + regnum, inst.mod_wave)

        self._setreg(0x23 + regnum, inst.car_misc)
        volcalc = inst.car_vol
        if not c.nextvol:
            c.volcar = volcalc
        else:
            c.volcar = (volcalc & 0xC0) | (((volcalc & 0x3F) * c.nextvol) >> 6)

        if self.allvolume:
            self._setreg(0x43 + regnum, ((c.volcar & 0xC0) | (((c.volcar & 0x3F) * self.allvolume) >> 8)) ^ 0x3F)
        else:
            self._setreg(0x43 + regnum, c.volcar ^ 0x3F)
        self._setreg(0x63 + regnum, inst.car_ad)
        self._setreg(0x83 + regnum, inst.car_sr)
        self._setreg(0xE3 + regnum, inst.car_wave)
        self._setreg(0xC0 + ch_num, inst.feedback)
        self._setreg_adv(0xB0 + ch_num, 0xDF, 0)

        if not inst.glide:
            if not inst.portamento or not c.lasttune:
                self._set_freq(ch_num, tunehigh, key_on=True)
                c.lasttune = c.gototune = tunehigh
            else:
                c.gototune = tunehigh
                c.portspeed = inst.portamento
                self._setreg_adv(0xB0 + ch_num, 0xDF, 0x20)
        else:
            self._set_freq(ch_num, tunehigh, key_on=True)
            c.lasttune = tunehigh
            c.gototune = (tunehigh + (((inst.glide + 0x80) & 0xFF) - 0x80)) & 0xFFFF
            c.portspeed = inst.portamento

        if not inst.vibrato:
            c.vibwait = c.vibspeed = c.vibrate = 0
        else:
            c.vibwait = inst.vibdelay
            c.vibspeed = (inst.vibrato >> 4) + 2
            c.vibrate = (inst.vibrato & 15) + 1

        if not (c.trmstay & 0xF0):
            c.trmwait = (inst.tremwait & 0xF0) >> 3
            c.trmspeed = inst.mod_trem >> 4
            c.trmrate = inst.mod_trem & 15
            c.trmcount = 0

        if not (c.trmstay & 0x0F):
            c.trcwait = (inst.tremwait & 15) << 1
            c.trcspeed = inst.car_trem >> 4
            c.trcrate = inst.car_trem & 15
            c.trccount = 0

        c.arp_size = inst.arpeggio & 15
        c.arp_speed = inst.arpeggio >> 4
        c.arp_tab = list(inst.arp_tab)
        c.keycount = inst.keyoff
        c.nextvol = c.glideto = c.finetune = c.vibcount = c.arp_pos = c.arp_count = 0
        c.inst_num = inst_num
        self.trig_counter += 1
        c.trig_id = self.trig_counter
        c.note_age = 0

    def update(self) -> bool:
        if not self.playing:
            return False

        for c in self.channels:
            c.note_age += 1

        if self.fadeonoff:
            if self.fadeonoff <= 128:
                if self.allvolume > self.fadeonoff or self.allvolume == 0:
                    self.allvolume = (self.allvolume - self.fadeonoff) & 0xFF
                else:
                    self.allvolume = 1
                    self.fadeonoff = 0
                    if self.hardfade != 0:
                        self.playing = False
                        self.hardfade = 0
                        for ch in self.channels:
                            ch.keycount = 1
            else:
                nxt = (self.allvolume + (0x100 - self.fadeonoff)) & 0xFF
                if nxt <= self.mainvolume:
                    self.allvolume = nxt
                else:
                    self.allvolume = self.mainvolume
                    self.fadeonoff = 0

        for ch_num, c in enumerate(self.channels):
            if c.cd_delay:
                c.cd_delay -= 1
                if c.cd_delay == 0:
                    self._playsound(c.cd_sound, ch_num, c.cd_high)

        if self.tempo_now == 0 and self.positions:
            vbreak = False
            if self.posplay >= self.numposi:
                self.songlooped = True
                self.loop_target_pos = 0
                self.posplay = 0

            for ch_num, c in enumerate(self.channels):
                if c.packwait == 0:
                    patnum, transpose = self.positions[self.posplay * 9 + ch_num]
                    idx = patnum + c.packpos
                    comword = self.patterns[idx] if idx < len(self.patterns) else 0
                    comhi = comword >> 8
                    comlo = comword & 0xFF
                    if comword:
                        if comhi == 0x80:
                            c.packwait = comlo
                        elif comhi >= 0x80:
                            if comhi == 0xFF:
                                c.volcar = (((c.volcar & 0x3F) * comlo) >> 6) & 0x3F
                                if self.fmchip[0xC0 + ch_num] & 1:
                                    c.volmod = (((c.volmod & 0x3F) * comlo) >> 6) & 0x3F
                            elif comhi == 0xFE:
                                self.tempo = comword & 0x3F
                            elif comhi == 0xFD:
                                c.nextvol = comlo
                            elif comhi == 0xFC:
                                self.playing = False
                            elif comhi == 0xFB:
                                c.keycount = 1
                            elif comhi == 0xFA:
                                vbreak = True
                                self.jumppos = (self.posplay + 1) & 0xFF
                            elif comhi == 0xF9:
                                vbreak = True
                                self.jumppos = comlo & 0xFF
                                self.jumping = 1
                                if self.jumppos <= self.posplay:
                                    self.songlooped = True
                                    self.loop_target_pos = self.jumppos
                            elif comhi == 0xF8:
                                c.lasttune = 0
                            elif comhi == 0xF7:
                                c.vibwait = 0
                                c.vibspeed = (comlo >> 4) + 2
                                c.vibrate = (comlo & 15) + 1
                            elif comhi == 0xF6:
                                c.glideto = comlo
                            elif comhi == 0xF5:
                                c.finetune = comlo
                            elif comhi == 0xF4:
                                if not self.hardfade:
                                    self.allvolume = self.mainvolume = comlo
                                    self.fadeonoff = 0
                            elif comhi == 0xF3:
                                if not self.hardfade:
                                    self.fadeonoff = comlo
                            elif comhi == 0xF2:
                                c.trmstay = comlo
                            elif comhi < 0xA0:
                                c.glideto = comhi & 0x1F
                        else:
                            transp = transpose & 127
                            if transpose & 64:
                                transp -= 128
                            if transpose & 128:
                                sound = (comlo + transp) & 0x3F
                                high = (comhi << 4) & 0xFFFF
                            else:
                                sound = comlo & 0x3F
                                high = ((comhi + transp) << 4) & 0xFFFF
                            if not self.chandelay[ch_num]:
                                self._playsound(sound, ch_num, high)
                            else:
                                c.cd_delay = self.chandelay[ch_num]
                                c.cd_sound = sound
                                c.cd_high = high
                    c.packpos += 1
                else:
                    c.packwait -= 1

            self.tempo_now = self.tempo
            self.pattplay += 1
            if vbreak:
                self.pattplay = 0
                for c in self.channels:
                    c.packpos = c.packwait = 0
                self.posplay = self.jumppos
            elif self.pattplay >= self.pattlen:
                self.pattplay = 0
                for c in self.channels:
                    c.packpos = c.packwait = 0
                self.posplay = (self.posplay + 1) & 0xFF
                if self.posplay >= self.numposi:
                    self.songlooped = True
                    self.loop_target_pos = 0
                    self.posplay = 0
        else:
            self.tempo_now = (self.tempo_now - 1) & 0xFF

        for ch_num, c in enumerate(self.channels):
            regnum = OP_TABLE[ch_num]
            if c.keycount > 0:
                if c.keycount == 1:
                    self._setreg_adv(0xB0 + ch_num, 0xDF, 0)
                c.keycount -= 1

            if c.arp_size == 0:
                arpreg = 0
            else:
                arpreg = (c.arp_tab[c.arp_pos] << 4) & 0xFFFF
                if arpreg == 0x800:
                    if c.arp_pos > 0:
                        c.arp_tab[0] = c.arp_tab[c.arp_pos - 1]
                    c.arp_size = 1
                    c.arp_pos = 0
                    arpreg = (c.arp_tab[0] << 4) & 0xFFFF
                if c.arp_count == c.arp_speed:
                    c.arp_pos += 1
                    if c.arp_pos >= c.arp_size:
                        c.arp_pos = 0
                    c.arp_count = 0
                else:
                    c.arp_count += 1

            if c.lasttune and (c.lasttune != c.gototune):
                if c.lasttune > c.gototune:
                    if c.lasttune - c.gototune < c.portspeed:
                        c.lasttune = c.gototune
                    else:
                        c.lasttune -= c.portspeed
                else:
                    if c.gototune - c.lasttune < c.portspeed:
                        c.lasttune = c.gototune
                    else:
                        c.lasttune += c.portspeed

                tune = (c.lasttune - (arpreg ^ 0xFF0) - 16) & 0xFFFF if arpreg >= 0x800 else (c.lasttune + arpreg) & 0xFFFF
                self._set_freq(ch_num, tune)
            else:
                if c.vibwait == 0:
                    if c.vibrate:
                        wibc = VIBTAB[c.vibcount & 0x3F] * c.vibrate
                        tune = (c.lasttune + (wibc >> 8)) & 0xFFFF if (c.vibcount & 0x40) == 0 else (c.lasttune - (wibc >> 8)) & 0xFFFF
                        tune = (tune - (arpreg ^ 0xFF0) - 16) & 0xFFFF if arpreg >= 0x800 else (tune + arpreg) & 0xFFFF
                        self._set_freq(ch_num, tune)
                        c.vibcount = (c.vibcount + c.vibspeed) & 0xFF
                    elif c.arp_size != 0:
                        tune = (c.lasttune - (arpreg ^ 0xFF0) - 16) & 0xFFFF if arpreg >= 0x800 else (c.lasttune + arpreg) & 0xFFFF
                        self._set_freq(ch_num, tune)
                else:
                    c.vibwait -= 1
                    if c.arp_size != 0:
                        tune = (c.lasttune - (arpreg ^ 0xFF0) - 16) & 0xFFFF if arpreg >= 0x800 else (c.lasttune + arpreg) & 0xFFFF
                        self._set_freq(ch_num, tune)

            if c.trcwait == 0:
                if c.trcrate:
                    tremc = TREMTAB[c.trccount & 0x7F] * c.trcrate
                    vc = c.volcar & 0x3F
                    level = vc - (tremc >> 8) if (tremc >> 8) <= vc else 0
                    if self.allvolume != 0:
                        self._setreg_adv(0x43 + regnum, 0xC0, ((level * self.allvolume) >> 8) ^ 0x3F)
                    else:
                        self._setreg_adv(0x43 + regnum, 0xC0, level ^ 0x3F)
                    c.trccount = (c.trccount + c.trcspeed) & 0xFF
                elif self.allvolume != 0:
                    self._setreg_adv(0x43 + regnum, 0xC0, ((((c.volcar & 0x3F) * self.allvolume) >> 8) ^ 0x3F) & 0x3F)
                else:
                    self._setreg_adv(0x43 + regnum, 0xC0, (c.volcar ^ 0x3F) & 0x3F)
            else:
                c.trcwait -= 1
                if self.allvolume != 0:
                    self._setreg_adv(0x43 + regnum, 0xC0, ((((c.volcar & 0x3F) * self.allvolume) >> 8) ^ 0x3F) & 0x3F)

        return self.playing and not self.songlooped


def classify_opl_channel(player: LdsPlayer, ch: int):
    """Map an active OPL2 channel to musical SID parameters with accurate
    drum/hi-hat/pad/lead/bass recognition and envelope-lifetime tracking."""
    fm = player.fmchip
    op = OP_TABLE[ch]
    b0 = fm[0xB0 + ch]
    a0 = fm[0xA0 + ch]
    key_on = bool(b0 & 0x20)
    fnum = ((b0 & 0x03) << 8) | a0
    block = (b0 >> 2) & 0x07

    car_misc = fm[0x23 + op]
    mod_misc = fm[0x20 + op]
    car_tl = fm[0x43 + op] & 0x3F
    mod_tl = fm[0x40 + op] & 0x3F
    car_ad = fm[0x63 + op]
    car_sr = fm[0x83 + op]
    car_wave = fm[0xE3 + op] & 0x03
    feedback = fm[0xC0 + ch]

    c = player.channels[ch]
    inst = player.soundbank[c.inst_num] if c.inst_num < len(player.soundbank) else None

    if fnum == 0:
        return None

    car_mult_idx = car_misc & 0x0F
    mult = OPL_MULT[car_mult_idx]
    hz = fnum * (1 << block) * OPL_CLOCK_FACTOR * mult

    loud = max(0, 63 - car_tl)
    if loud <= 3:
        return None

    opl_a = car_ad >> 4
    opl_d = car_ad & 0x0F
    opl_sl = car_sr >> 4
    opl_r = car_sr & 0x0F
    sustaining = bool(car_misc & 0x20)
    fb_amt = (feedback >> 1) & 7
    mod_depth = 63 - mod_tl

    # Age in 50 Hz frames (note_age is in 69.5 Hz ticks)
    age_50 = int(c.note_age * 50.0 / 69.5)

    # --- Percussion detection (hi-hat, snare, kick) ---
    drum_kind = None
    glide_signed = 0
    if inst is not None:
        glide_signed = inst.glide - 256 if inst.glide >= 128 else inst.glide

    if not sustaining and opl_a >= 12:
        # Hi-hat / metallic percussion: high feedback + heavy FM + high mult or high freq
        if (fb_amt >= 6 and mod_tl <= 10 and (car_mult_idx >= 8 or hz >= 900.0)) or (
            car_mult_idx >= 12 and opl_d >= 6
        ):
            drum_kind = "hihat"
        # Snare: high feedback + heavy FM + mid pitch, or downward glide on mid pitch
        elif (fb_amt >= 6 and mod_tl <= 10 and opl_d >= 5) or (glide_signed <= -32 and hz >= 140.0):
            drum_kind = "snare"
        # Kick / tom: very low pitch (< 58 Hz) or fast downward glide at low pitch
        elif (glide_signed <= -16 and hz < 260.0) or (hz < 58.0 and opl_d >= 4 and opl_sl >= 12):
            drum_kind = "kick"
    elif glide_signed <= -48 and opl_a >= 12 and opl_d >= 6:
        drum_kind = "kick" if hz < 240.0 else "snare"

    if drum_kind == "hihat":
        if age_50 >= 4:
            return None  # finished transient; immediately free voice!
        return {
            "ch": ch, "key_on": age_50 < 2, "trig_id": c.trig_id,
            "freq": 0xD400, "hz": hz, "wave": 0x80, "pw": 0x0800,
            "ad": 0x02, "sr": 0x00, "loud": min(40, loud),
            "role": "perc", "age": age_50, "alive": True,
        }
    elif drum_kind == "snare":
        if age_50 >= 8:
            return None
        f_sn = 0x5200 if age_50 < 2 else 0x3600
        return {
            "ch": ch, "key_on": age_50 < 4, "trig_id": c.trig_id,
            "freq": f_sn, "hz": hz, "wave": 0x80, "pw": 0x0800,
            "ad": 0x05, "sr": 0x03, "loud": loud,
            "role": "perc", "age": age_50, "alive": True,
        }
    elif drum_kind == "kick":
        if age_50 >= 7:
            return None
        # Classic punchy C64 triangle pitch-drop kick!
        kick_hz = (155.0, 95.0, 62.0, 48.0, 44.0, 42.0, 40.0)[min(6, age_50)]
        sf = int(round(kick_hz * SID_PAL_SCALE))
        return {
            "ch": ch, "key_on": age_50 < 4, "trig_id": c.trig_id,
            "freq": max(16, min(65535, sf)), "hz": kick_hz,
            "wave": 0x10, "pw": 0x0800,
            "ad": 0x04, "sr": 0x02, "loud": loud,
            "role": "perc", "age": age_50, "alive": True,
        }

    # --- Melodic / Bass / Pad ---
    # Keep melodic frequencies in a musical, audible SID range (48 Hz .. 2200 Hz)
    mel_hz = hz
    while mel_hz < 48.0:
        mel_hz *= 2.0
    while mel_hz > 2200.0:
        mel_hz *= 0.5

    sid_freq = max(16, min(65535, int(round(mel_hz * SID_PAL_SCALE))))

    # Estimate whether a non-sustaining / zero-sustain note has already decayed to silence
    eff_d = opl_r if (not sustaining and opl_d == 0) else opl_d
    if not sustaining:
        # Approximate audible decay window in 50 Hz frames
        decay_frames = max(8, int(round(65.0 / max(1, eff_d - 1))))
        if age_50 > decay_frames:
            return None
    elif not key_on:
        rel_frames = max(6, int(round(45.0 / max(1, opl_r))))
        if age_50 > rel_frames + 35:
            return None

    # Physical OPL2 -> SID ADSR conversion (snappy synth attacks, clean decays!)
    if opl_a >= 12:
        sid_a = 0
    elif opl_a >= 9:
        sid_a = 1
    elif opl_a >= 6:
        sid_a = 2
    elif opl_a >= 4:
        sid_a = 4
    elif opl_a >= 2:
        sid_a = 6
    else:
        sid_a = 7

    sid_d = max(2, min(9, 12 - eff_d))
    sid_r = max(2, min(8, 12 - opl_r))

    vol_scale = max(0.30, min(1.0, loud / 54.0))
    if sustaining:
        base_s = 15 - opl_sl
        sid_s = max(2, min(11, int(round(base_s * vol_scale * 0.85))))
    else:
        # Plucked/non-sustaining: decay cleanly toward silence (no endless drone!)
        sid_s = 0 if eff_d >= 4 else 2

    is_slow_pad = (opl_a <= 5 and sustaining)
    if is_slow_pad:
        role = "pad"
        wave = 0x10  # Warm smooth Triangle pad (never harsh!)
        pw = 0x0800
        sid_s = min(sid_s, 8)
    elif mel_hz < 175.0:
        role = "bass"
        if mod_depth >= 30 or fb_amt >= 4:
            wave = 0x40  # Punchy SID pulse bass (warmed by Voice 1 LP filter!)
            pw = 0x0580
        else:
            wave = 0x10  # Clean sub-bass triangle
            pw = 0x0800
    else:
        role = "lead"
        if car_wave == 3 and opl_a >= 10:
            wave = 0x40  # Bright iconic SID pulse lead
            pw = 0x0380
        elif car_wave == 2 and opl_a >= 10 and mod_depth >= 32:
            wave = 0x20  # Aggressive rock sawtooth lead
            pw = 0x0800
        elif mod_depth >= 14 or (feedback & 1):
            wave = 0x40  # Classic SID pulse
            pw = 0x0340 + ((mod_depth & 0x3F) * 0x0C)
            pw = max(0x0280, min(0x0740, pw))
        else:
            wave = 0x10  # Soft bell / flute triangle
            pw = 0x0800

    return {
        "ch": ch,
        "key_on": key_on,
        "trig_id": c.trig_id,
        "freq": sid_freq,
        "hz": mel_hz,
        "wave": wave,
        "pw": pw,
        "ad": (sid_a << 4) | sid_d,
        "sr": (sid_s << 4) | sid_r,
        "loud": loud,
        "role": role,
        "age": age_50,
        "alive": True,
    }


def detect_echo_channels(ch_events: dict[int, list[tuple[int, int, int]]]) -> set[int]:
    """Identify OPL2 delay/echo channels (same melody shifted 3..24 frames later
    at equal/lower volume) so they are routed to Dual-SID voices 3-5 instead of
    cluttering Single-SID voices 0-2."""
    echoes: set[int] = set()
    for b in range(9):
        eb = ch_events[b]
        if len(eb) < 5:
            continue
        avg_lb = sum(x[2] for x in eb) / len(eb)
        for a in range(9):
            if a == b or a in echoes:
                continue
            ea = ch_events[a]
            if len(ea) < 5:
                continue
            avg_la = sum(x[2] for x in ea) / len(ea)
            # Echo channel must not be significantly louder than dry source
            if avg_lb > avg_la + 2.0:
                continue
            if abs(avg_lb - avg_la) <= 1.0 and b < a:
                continue

            # Index source notes by frame for fast fuzzy match (within +/-1 frame, +/-1 semitone)
            a_map: dict[int, list[int]] = {}
            for fr, midi, _ in ea:
                a_map.setdefault(fr, []).append(midi)

            # Sample candidate delays from first few notes of b vs a
            best_ratio = 0.0
            for delay in range(3, 25):
                hits = 0
                for fr, midi, _ in eb[:60]:
                    t = fr - delay
                    matched = False
                    for dt in (0, -1, 1):
                        ms = a_map.get(t + dt)
                        if ms and any(abs(m - midi) <= 1 for m in ms):
                            matched = True
                            break
                    if matched:
                        hits += 1
                ratio = hits / min(len(eb), 60)
                if ratio > best_ratio:
                    best_ratio = ratio
                if best_ratio >= 0.55:
                    break
            if best_ratio >= 0.55:
                echoes.add(b)
                break
    return echoes


class SidStreamWriter:
    """Writes 256-byte page-aligned delta-encoded SID register frames."""

    def __init__(self):
        self.pages: list[bytearray] = [bytearray()]
        self.cur_regs = [-1] * 42
        self.pending_wait = -1

    def _ensure_space(self, needed: int):
        page = self.pages[-1]
        if len(page) + needed + 1 > 256:
            page.append(0xFE)
            while len(page) < 256:
                page.append(0x00)
            self.pages.append(bytearray())

    def flush_pending_wait(self):
        if self.pending_wait >= 0:
            self._ensure_space(1)
            self.pages[-1].append(self.pending_wait)
            self.pending_wait = -1

    def begin_new_page_baseline(self) -> int:
        self.flush_pending_wait()
        page = self.pages[-1]
        if len(page) > 0:
            page.append(0xFE)
            while len(page) < 256:
                page.append(0x00)
            self.pages.append(bytearray())
        self.cur_regs = [-1] * 42
        return len(self.pages) - 1

    def emit_frame(self, voice_states: list[tuple[int, int, int, int, int, int, int]]):
        writes: list[tuple[int, int]] = []
        for v in range(6):
            sid_base_op = 0x80 if v < 3 else 0xC0
            reg_base = (v % 3) * 7
            idx_base = v * 7
            regs = voice_states[v]
            for off in (5, 6, 0, 1, 2, 3, 4):
                val = regs[off] & 0xFF
                if self.cur_regs[idx_base + off] != val:
                    self.cur_regs[idx_base + off] = val
                    writes.append((sid_base_op | (reg_base + off), val))

        if not writes and 0 <= self.pending_wait < 0x7F:
            self.pending_wait += 1
            return

        self.flush_pending_wait()
        for op, val in writes:
            self._ensure_space(2)
            self.pages[-1].append(op)
            self.pages[-1].append(val)
        self.pending_wait = 0

    def finalize(self) -> bytes:
        self.flush_pending_wait()
        page = self.pages[-1]
        if len(page) == 0 and len(self.pages) > 1:
            self.pages.pop()
            return b"".join(self.pages)
        page.append(0xFE)
        while len(page) < 256:
            page.append(0x00)
        return b"".join(self.pages)


def convert_song(blob: bytes) -> tuple[bytes, int, int]:
    """
    Convert one LDS song blob into a 256-byte paged SID stream.
    Returns (stream_bytes, loop_page_idx, total_frames).
    """
    # Pass 1: discover loop point AND detect echo/delay channels
    dry = LdsPlayer(blob)
    ch_events: dict[int, list[tuple[int, int, int]]] = {c: [] for c in range(9)}
    last_trig = [0] * 9
    lds_acc = 0.0
    loop_target_pos = 0
    for frame in range(MAX_FRAMES_PER_SONG):
        lds_acc += 69.5 / 50.0
        alive = True
        while lds_acc >= 1.0:
            lds_acc -= 1.0
            alive = dry.update()
            if not alive:
                break
        for ch in range(9):
            t = dry.channels[ch].trig_id
            if t != last_trig[ch]:
                last_trig[ch] = t
                info = classify_opl_channel(dry, ch)
                if info and info["role"] != "perc" and info["hz"] > 20.0:
                    midi = int(round(69.0 + 12.0 * math.log2(info["hz"] / 440.0)))
                    ch_events[ch].append((frame, midi, info["loud"]))
        if not alive:
            loop_target_pos = dry.loop_target_pos if dry.songlooped else 0
            break

    echo_chs = detect_echo_channels(ch_events)

    # Pass 2: simulate & allocate 6 prioritized SID voices (buffered for 1-frame lookahead hard-restart!)
    player = LdsPlayer(blob)
    voice_ch = [-1] * 6
    voice_trig = [-1] * 6
    voice_age = [0] * 6
    cur_state = [(0, 0, 0, 8, 0, 0x09, 0x00)] * 6

    frames_out: list[list[tuple[int, int, int, int, int, int, int]]] = []
    frame_retrig: list[list[bool]] = []
    loop_frame_idx = 0
    loop_marked = False
    lds_acc = 0.0

    for frame in range(MAX_FRAMES_PER_SONG):
        if not loop_marked and player.posplay == loop_target_pos and player.pattplay == 0:
            loop_frame_idx = frame
            loop_marked = True

        lds_acc += 69.5 / 50.0
        alive = True
        while lds_acc >= 1.0:
            lds_acc -= 1.0
            alive = player.update()
            if not alive:
                break

        ch_info: dict[int, dict] = {}
        for ch in range(9):
            info = classify_opl_channel(player, ch)
            if info is not None:
                ch_info[ch] = info

        # Release voices whose OPL2 channel decayed/silenced
        for v in range(6):
            ch = voice_ch[v]
            if ch >= 0:
                voice_age[v] += 1
                if ch not in ch_info:
                    voice_ch[v] = -1
                    voice_trig[v] = -1

        assigned_chs = set(ch for ch in voice_ch if ch >= 0)
        candidates = []
        for ch, info in ch_info.items():
            if ch in assigned_chs or not info["key_on"]:
                continue
            is_echo = ch in echo_chs
            score = info["loud"] * 2
            if info["role"] == "lead":
                score += 50
            elif info["role"] == "bass":
                score += 48
            elif info["role"] == "perc":
                score += 36
            elif info["role"] == "pad":
                score += 20
            if is_echo:
                score -= 90
            candidates.append((score, is_echo, ch, info))
        candidates.sort(reverse=True)

        # Voice role preferences:
        #   v0 = Lead melody (SID1, unfiltered bright pulse/saw)
        #   v1 = Bass / Pad  (SID1, routed through warm LP filter!)
        #   v2 = Percussion + Harmony (SID1, also SFX voice)
        #   v3..v5 = Echoes, extra harmony, extra drums (SID2 Dual-SID!)
        for score, is_echo, ch, info in candidates:
            if is_echo:
                pref = (3, 4, 5)
            elif info["role"] in ("bass", "pad"):
                pref = (1, 2, 3, 4, 5, 0)
            elif info["role"] == "perc":
                pref = (2, 5, 4, 3)
            else:
                pref = (0, 2, 3, 4, 5, 1)

            chosen = -1
            for v in pref:
                if voice_ch[v] < 0:
                    chosen = v
                    break

            if chosen < 0:
                best_v = -1
                best_cost = 10**9
                for v in pref:
                    och = voice_ch[v]
                    oinfo = ch_info.get(och)
                    if oinfo is None or not oinfo["key_on"]:
                        cost = -1000 - voice_age[v]
                    else:
                        bonus = 40 if oinfo["role"] in ("lead", "bass") else 10
                        if och in echo_chs:
                            bonus -= 80
                        cost = oinfo["loud"] * 2 + bonus - min(80, voice_age[v] * 2)
                    if cost < best_cost:
                        best_cost = cost
                        best_v = v
                if best_v >= 0 and (best_cost < score - 6 or best_cost < 0):
                    chosen = best_v

            if chosen >= 0:
                voice_ch[chosen] = ch
                voice_trig[chosen] = -1
                voice_age[chosen] = 0

        next_states: list[tuple[int, int, int, int, int, int, int]] = []
        retrig_flags = [False] * 6
        for v in range(6):
            ch = voice_ch[v]
            info = ch_info.get(ch) if ch >= 0 else None
            if info is None:
                prev = cur_state[v]
                next_states.append((prev[0], prev[1], prev[2], prev[3], prev[4] & 0xFE, prev[5], prev[6]))
            else:
                pw = info["pw"]
                if info["wave"] == 0x40 and (frame & 1) == 0:
                    pw_mod = int(math.sin((frame + v * 23) * 0.06) * 110)
                    pw = max(0x01C0, min(0x0D00, pw + pw_mod))
                elif info["wave"] == 0x40:
                    pw = (cur_state[v][3] << 8) | cur_state[v][2]
                    if pw == 0:
                        pw = info["pw"]
                f = info["freq"]
                gate = 1 if info["key_on"] else 0
                ctrl = info["wave"] | gate
                if gate and info["trig_id"] != voice_trig[v]:
                    retrig_flags[v] = True
                    voice_trig[v] = info["trig_id"]
                next_states.append((
                    f & 0xFF, (f >> 8) & 0xFF,
                    pw & 0xFF, (pw >> 8) & 0xFF,
                    ctrl, info["ad"], info["sr"],
                ))

        cur_state = next_states
        frames_out.append(next_states)
        frame_retrig.append(retrig_flags)

        if not alive:
            break

    # Pass 3: 1-frame lookahead SID Hard-Restart!
    # Whenever a voice triggers a fresh note at frame t, gate off & clear ADSR
    # at frame t-1 so the SID envelope restarts at full punch with ZERO lag.
    for t in range(1, len(frames_out)):
        rt = frame_retrig[t]
        prev_row = frames_out[t - 1]
        for v in range(6):
            if rt[v]:
                s = prev_row[v]
                if s[4] & 1:
                    prev_row[v] = (s[0], s[1], s[2], s[3], s[4] & 0xFE, 0x00, 0x00)

    # Pass 4: encode into 256-byte paged delta stream
    writer = SidStreamWriter()
    loop_page_idx = 0
    for t, row in enumerate(frames_out):
        if t == loop_frame_idx and t > 0:
            loop_page_idx = writer.begin_new_page_baseline()
        writer.emit_frame(row)

    stream = writer.finalize()
    return stream, loop_page_idx, len(frames_out)


def load_music_mus(mus_path: Path) -> list[bytes]:
    raw = mus_path.read_bytes()
    songs_count, = struct.unpack_from("<H", raw, 0)
    offsets = list(struct.unpack_from(f"<{songs_count}I", raw, 2))
    offsets.append(len(raw))
    return [raw[offsets[i]:offsets[i + 1]] for i in range(songs_count)]


def convert_all_songs(mus_path: Path) -> list[dict]:
    blobs = load_music_mus(mus_path)
    results = []
    for idx, blob in enumerate(blobs):
        stream, loop_page, frames = convert_song(blob)
        title = SONG_TITLES[idx] if idx < len(SONG_TITLES) else f"TRACK {idx + 1}"
        results.append({
            "index": idx,
            "title": title,
            "stream": stream,
            "pages": len(stream) // 256,
            "loop_page": loop_page,
            "frames": frames,
        })
    return results


def main():
    mus = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("data/tyrian21/music.mus")
    songs = convert_all_songs(mus)
    total_bytes = sum(len(s["stream"]) for s in songs)
    print(f"Converted {len(songs)} songs from {mus}: total {total_bytes / 1024:.1f} KB ({total_bytes / (1024 * 1024):.2f} MB)")
    for s in songs:
        secs = s["frames"] / 50.0
        print(f"  [{s['index']:2d}] {s['title']:32s}  {secs:5.1f}s  {s['pages']:3d} pages (loop @{s['loop_page']:3d})  {len(s['stream']):6d} B")


if __name__ == "__main__":
    main()
