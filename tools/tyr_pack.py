#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Sid Marlowe
"""Tyrian 2.1 -> VIC-X 16 MB XRAM (REU) asset converter and packer.

Reads an external directory of freeware Tyrian 2.1 data files (never committed
to this repository), decodes palettes, 320x200 pictures, Layer 1 TILE8 HUD
from pic #3, 24x28 background tiles, variable-size UI/font sprites, and 12x14
Sprite2 sheets into flat 8-bit VIC-X DMA-ready bitmaps in XRAM, emits runtime
XRAM directory tables and build/tyr_assets.h, plus optional PNG previews.
"""

import argparse
import pickle
import struct
import sys
from pathlib import Path
from PIL import Image

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import lds2sid

# Palette index per picture in tyrian.pic (1-based IDs 1..13 -> 0-based index)
PCX_PAL = [0, 7, 5, 8, 10, 5, 18, 19, 19, 20, 21, 22, 5]

# Background tileset characters used by Tyrian levels (shapes<c>.dat)
SHAPES_CHARS = ["w", "x", "y", "z", ")"]

# All newsh<c>.shp banks present in Tyrian 2.1
NEWSH_CHARS = [
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "a", "b", "c", "d", "e", "f", "g", "h", "i", "j",
    "k", "l", "m", "n", "o", "p", "r", "s", "t", "u",
    "v", "#", "^", "~",
]

# XRAM base regions (within 16 MB REU)
XRAM_ASSETS_BASE = 0x040000
XRAM_LIMIT       = 0xFF0000  # keep last 64 KB clear (signature at $FFFFF0)

SPR1_TABLES_MAX = 7
SPR1_PER_TABLE  = 151

# OpenTyrian's 1-based enemy shapeFile[1..34] -> newsh<c>.shp character
SHAPE_FILE_CHARS = [
    "2", "4", "7", "8", "a", "b", "c", "d", "e", "f",
    "g", "h", "i", "j", "k", "l", "m", "n", "o", "p",
    "q", "r", "s", "t", "u", "5", "#", "v", "0", "@",
    "3", "^", "5", "9",
]

MAX_EPISODES = 4
MAX_LEVELS_PER_EP = 24
MAX_MISSIONS_PER_EP = 16
MAX_CUBES_PER_EP = 32
CUBE_RECORD_SIZE = 384

TYR_CRYPT_KEY = (204, 129, 63, 255, 71, 19, 25, 62, 1, 99)


def decrypt_tyrian_lines(raw: bytes):
    """Decrypt Pascal length-prefixed XOR-chained text files (levels*.dat, cubetxt*.dat)."""
    p = 0
    n = len(raw)
    lines = []
    while p < n:
        ln = raw[p]
        p += 1
        buf = bytearray(raw[p:p + ln])
        p += ln
        for i in range(len(buf) - 1, -1, -1):
            buf[i] ^= TYR_CRYPT_KEY[i % 10]
            if i > 0:
                buf[i] ^= buf[i - 1]
        lines.append(buf.decode("latin1"))
    return lines


def recolor_font_glyph(pix: bytes, style: int, f_idx: int) -> bytes:
    """Pre-bake Tyrian hue/value recolored font glyph for direct 2D DMA blitting.
    Matches OpenTyrian's hue 15 shading across all palettes while clamping the
    value nibble to <= 13 (0xFD) so glyphs never touch special palette indices
    0xFE (black in pal 5) or 0xFF (red in Title Screen pal 8).
    style 0: normal/unselected text (bronze-gold bevel)
    style 1: highlighted/selected text (luminous cream-gold bevel)
    style 2: dark drop shadow / outline (index 0x01)
    """
    out = bytearray(len(pix))
    for i, b in enumerate(pix):
        if b == 0:
            out[i] = 0
        elif style == 2:
            out[i] = 0x01
        elif f_idx == 2:
            # Tiny font raw nibbles span 2..10 (body 7)
            if style == 1:
                v = max(4, min(13, (b & 0x0F) + 5))
            else:
                v = max(2, min(11, (b & 0x0F) + 2))
            out[i] = 0xF0 | v
        else:
            # Large / Normal fonts raw nibbles span 3..15 (body 13)
            if style == 1:
                v = max(2, min(13, (b & 0x0F) - 1))
            else:
                v = max(1, (b & 0x0F) - 4)
            out[i] = 0xF0 | v
    return bytes(out)


def parse_credits(data_dir: Path):
    """Decrypt tyrian.cdt into fixed 48-byte records: (u8 style, char text[47]).
    In Tyrian's tyrian.cdt, every non-blank line (except '* CREDITS *') begins with
    a single uppercase palette-hue code 'A'..'P' (mainint.c:2482: color = s[0] - 65,
    text = &s[1]). Strip that prefix and highlight block headers/names in gold (1)
    and role/body lines in silver (0), with blank spacer lines as style 2.
    """
    raw_lines = [
        "* C64 ULTIMATE / VIC-X PORT *",
        "PSid Marlowe",
        ".",
    ] + decrypt_tyrian_lines(find_ci(data_dir, "tyrian.cdt").read_bytes())
    out = bytearray()
    prev_blank = True
    for raw_ln in raw_lines:
        s = raw_ln.strip()
        if not s or s == ".":
            out.append(2)
            out.extend(bytes(47))
            prev_blank = True
            continue
        if s[0] == "*":
            style = 1
        else:
            if "A" <= s[0] <= "P" and len(s) > 1:
                s = s[1:].strip()
            style = 1 if (prev_blank or s.startswith("-")) else 0
        prev_blank = False
        tb = s.upper().encode("ascii", "replace")[:46]
        out.append(style)
        out.extend(tb)
        out.extend(bytes(47 - len(tb)))
    return bytes(out), len(raw_lines)


def _decode_run_skip_dump(image: bytearray, rec: bytes):
    """Exact port of OpenTyrian animlib.c decodeRunSkipDump()."""
    pos = 0
    n = len(rec)
    wp = 0
    img_len = len(image)
    while pos < n:
        op = rec[pos]
        pos += 1
        if op == 0:
            if pos + 2 > n:
                break
            sz = rec[pos]
            val = rec[pos + 1]
            pos += 2
            end = min(img_len, wp + sz)
            image[wp:end] = bytes([val]) * (end - wp)
            wp = end
        elif op > 0x80:
            wp = min(img_len, wp + (op - 0x80))
        elif op < 0x80:
            sz = op
            end = min(img_len, wp + sz)
            take = end - wp
            image[wp:end] = rec[pos:pos + take]
            pos += sz
            wp = end
        else:
            if pos + 2 > n:
                break
            lop = struct.unpack_from("<H", rec, pos)[0]
            pos += 2
            if lop == 0:
                return
            elif lop >= 0xC000:
                sz = lop - 0xC000
                if pos >= n:
                    break
                val = rec[pos]
                pos += 1
                end = min(img_len, wp + sz)
                image[wp:end] = bytes([val]) * (end - wp)
                wp = end
            elif lop < 0x8000:
                wp = min(img_len, wp + lop)
            else:
                sz = lop - 0x8000
                end = min(img_len, wp + sz)
                take = end - wp
                image[wp:end] = rec[pos:pos + take]
                pos += sz
                wp = end


def decode_tyrend_anm(data_dir: Path, build_dir: Path):
    """Decode DeluxePaint tyrend.anm (Ep 3 ending FMV) into RGBA palette (1 KB)
    + sequential 320x200 raw frames for zero-CPU VIC-X DMA playback.
    Cached in build/tyrend_cache.bin so rebuilds stay fast.
    """
    anm_path = find_ci(data_dir, "tyrend.anm")
    cache_path = build_dir / "tyrend_cache.bin"
    raw_size = anm_path.stat().st_size

    if cache_path.exists():
        try:
            cb = cache_path.read_bytes()
            if len(cb) >= 12 + 1024:
                magic, sig_sz, fcount = struct.unpack_from("<4sII", cb, 0)
                if magic == b"ANM1" and sig_sz == raw_size and len(cb) == 12 + 1024 + fcount * 64000:
                    return cb[12:12 + 1024], cb[12 + 1024:], fcount
        except Exception:
            pass

    raw = anm_path.read_bytes()
    page_count, record_count = struct.unpack_from("<HI", raw, 6)

    # Palette at offset 256: 256 x (B, G, R, pad) -> VIC-X (R, G, B, 0)
    pal = bytearray(1024)
    for i in range(256):
        b, g, r, _ = raw[256 + i * 4:256 + i * 4 + 4]
        if i == 0:
            r = g = b = 0
        pal[i * 4 + 0] = r
        pal[i * 4 + 1] = g
        pal[i * 4 + 2] = b
        pal[i * 4 + 3] = 0

    # Page descriptors at offset 256 + 1024 = 1280 (256 x 6 bytes)
    page_descs = []
    for i in range(256):
        fr, rc, rsz = struct.unpack_from("<HHH", raw, 1280 + i * 6)
        page_descs.append((fr, rc, rsz))

    image = bytearray(64000)
    frames_blob = bytearray()
    total_frames = max(0, record_count - 1)

    cur_first = 0
    cur_count = 0
    rec_sizes = []
    rec_data = b""
    rec_idx = 0
    rec_ofs = 0

    for record in range(total_frames):
        if record < cur_first or (record - cur_first) >= cur_count:
            for pi in range(page_count):
                fr, rc, rsz = page_descs[pi]
                if fr <= record < fr + rc:
                    page_ofs = 0xB00 + (pi << 16)
                    cur_first = fr
                    cur_count = rc
                    rec_sizes = list(struct.unpack_from(f"<{rc}H", raw, page_ofs + 8))
                    rec_data = raw[page_ofs + 8 + 2 * rc:page_ofs + 8 + 2 * rc + rsz]
                    rec_idx = 0
                    rec_ofs = 0
                    break

        while record >= cur_first and cur_count > 0:
            cur_first += 1
            cur_count -= 1
            rsz = rec_sizes[rec_idx] if rec_idx < len(rec_sizes) else 0
            rec_idx += 1
            rec = rec_data[rec_ofs:rec_ofs + rsz]
            rec_ofs += rsz
            if record > cur_first:
                continue
            if len(rec) > 4:
                _decode_run_skip_dump(image, rec[4:])
            frames_blob.extend(image)

    fcount = len(frames_blob) // 64000
    cache_path.write_bytes(struct.pack("<4sII", b"ANM1", raw_size, fcount) + bytes(pal) + bytes(frames_blob))
    return bytes(pal), bytes(frames_blob), fcount


def parse_episode_missions(data_dir: Path, ep: int, level_count: int):
    """Parse decrypted levels<ep>.dat into up to 16 sequential/branching missions
    with shop inventories and data cube IDs."""
    lines = decrypt_tyrian_lines(find_ci(data_dir, f"levels{ep}.dat").read_bytes())

    missions = []
    cur_cubes = []
    cur_origin = 1
    cur_dest1 = 1
    cur_dest2 = 0
    shop = {
        "Ship": [1],
        "WeapF": [1, 2, 15],
        "WeapR": [0, 11],
        "Power": [1, 2, 3],
        "Shield": [1, 2, 3],
        "Opt1": [0],
        "Opt2": [0],
    }
    in_shop = False
    sec_id = 0
    seen_lvls = set()

    def parse_ints(parts):
        out = []
        for tok in parts:
            try:
                out.append(int(tok))
            except ValueError:
                pass
        return out

    for line in lines:
        s = line.strip()
        if s.startswith("]?["):
            nums = parse_ints(s[3:].split())
            if len(nums) >= 2:
                cur_cubes = nums[1:5]
        elif s.startswith("]G["):
            nums = parse_ints(s[3:].split())
            if len(nums) >= 3:
                cur_origin = nums[0] if 1 <= nums[0] <= 21 else 1
                cur_dest1  = nums[2] if 1 <= nums[2] <= 21 else cur_origin
                cur_dest2  = nums[4] if (nums[1] >= 2 and len(nums) >= 5 and 1 <= nums[4] <= 21) else 0
        elif s.startswith("]I["):
            in_shop = True
            sec_id += 1
        elif in_shop and (s == "" or s.startswith("]") or s.startswith("*")):
            in_shop = False
        elif in_shop:
            parts = s.split()
            if parts and parts[0] in shop:
                vals = parse_ints(parts[1:])
                if vals:
                    shop[parts[0]] = vals

        if line.startswith("]L[") and len(line) >= 26:
            name = line[13:22].strip()
            try:
                song_id = int(line[22:24].strip())
            except ValueError:
                song_id = 1
            lvl_str = line[25:27].strip().rstrip("$")
            try:
                lvl_num = int(lvl_str)
            except ValueError:
                continue
            if lvl_num < 1 or lvl_num > level_count:
                continue
            # Deduplicate Story vs Arcade duplicate ]L[ lines in the same section
            key = (sec_id, name)
            if key in seen_lvls:
                continue
            seen_lvls.add(key)

            def pad(arr, n):
                vals = [v & 0xFF for v in arr[:n]]
                return vals + [0] * (n - len(vals))

            missions.append({
                "sec": sec_id,
                "name": name[:23],
                "lvl_file_num": lvl_num,
                "song_id": max(0, song_id - 1) & 0xFF,
                "cubes": pad(cur_cubes, 4),
                "cube_count": min(len(cur_cubes), 4),
                "ships": pad(shop["Ship"], 4),
                "front": pad(shop["WeapF"], 8),
                "rear": pad(shop["WeapR"], 6),
                "shield": pad(shop["Shield"], 4),
                "power": pad(shop["Power"], 4),
                "opt_left": pad(shop["Opt1"], 6),
                "opt_right": pad(shop["Opt2"], 6),
                "alt_idx": 0xFF,
                "next_idx": 0xFF,
                "origin_planet": cur_origin,
                "dest_planet": cur_dest1,
                "alt_planet": cur_dest2,
            })
            if len(missions) >= MAX_MISSIONS_PER_EP:
                break

    # Link sequential next_idx and same-section branching pairs (e.g. ASTEROID1 / ASTEROID2)
    i = 0
    n_m = len(missions)
    while i < n_m:
        if i + 1 < n_m and missions[i + 1]["sec"] == missions[i]["sec"]:
            nxt = (i + 2) if (i + 2) < n_m else 0xFF
            missions[i]["alt_idx"] = i + 1
            missions[i]["next_idx"] = nxt
            missions[i + 1]["alt_idx"] = 0xFF
            missions[i + 1]["next_idx"] = nxt
            i += 2
        else:
            missions[i]["next_idx"] = (i + 1) if (i + 1) < n_m else 0xFF
            i += 1

    return missions


def parse_episode_cubes(data_dir: Path, ep: int):
    """Parse decrypted cubetxt<ep>.dat into up to 32 Data Cube records (384 B each)."""
    lines = decrypt_tyrian_lines(find_ci(data_dir, f"cubetxt{ep}.dat").read_bytes())
    cubes = {}
    cur_id = None
    cur_face = 0
    cur_lines = []

    def flush():
        if cur_id is not None and 1 <= cur_id <= MAX_CUBES_PER_EP:
            title = (cur_lines[0] if len(cur_lines) > 0 else "DATA CUBE").replace("~", "")[:31]
            body_raw = "\n".join(l.replace("~", "").strip() for l in cur_lines[2:] if l.strip())
            cubes[cur_id] = (cur_face, title, body_raw[:350])

    for line in lines:
        if line.startswith("*") and len(line) >= 3 and line[1:3].isdigit():
            flush()
            cur_id = int(line[1:3])
            parts = line[3:].strip().split()
            cur_face = int(parts[0]) if parts and parts[0].isdigit() else 0
            cur_lines = []
        elif cur_id is not None:
            cur_lines.append(line)
    flush()

    blob = bytearray()
    for cid in range(1, MAX_CUBES_PER_EP + 1):
        if cid in cubes:
            face, title, body = cubes[cid]
            tb = title.encode("ascii", "replace")[:31]
            tb = tb + bytes(32 - len(tb))
            bb = body.encode("ascii", "replace")[:350]
            bb = bb + bytes(351 - len(bb))
            blob.append(face & 0xFF)
            blob.extend(tb)
            blob.extend(bb)
        else:
            blob.extend(bytes(CUBE_RECORD_SIZE))
    assert len(blob) == MAX_CUBES_PER_EP * CUBE_RECORD_SIZE
    return bytes(blob), len(cubes)


def find_ci(directory: Path, name: str) -> Path:
    """Case-insensitive lookup for Tyrian 2.1 DOS filenames."""
    direct = directory / name
    if direct.exists():
        return direct
    target = name.lower()
    for p in directory.iterdir():
        if p.name.lower() == target:
            return p
    raise FileNotFoundError(f"missing Tyrian 2.1 data file: {name} in {directory}")


def align256(addr: int) -> int:
    return (addr + 255) & ~255


def parse_palettes(data_dir: Path):
    """Parse palette.dat -> list of 23 palettes, each 256 x (R, G, B, 0) bytes."""
    raw = find_ci(data_dir, "palette.dat").read_bytes()
    count = len(raw) // (256 * 3)
    pals = []
    for p in range(count):
        base = p * 768
        out = bytearray(1024)
        for i in range(256):
            r6 = raw[base + i * 3 + 0]
            g6 = raw[base + i * 3 + 1]
            b6 = raw[base + i * 3 + 2]
            out[i * 4 + 0] = ((r6 << 2) | (r6 >> 4)) & 0xFF
            out[i * 4 + 1] = ((g6 << 2) | (g6 >> 4)) & 0xFF
            out[i * 4 + 2] = ((b6 << 2) | (b6 >> 4)) & 0xFF
            out[i * 4 + 3] = 0
        pals.append(bytes(out))
    return pals


def parse_pics(data_dir: Path):
    """Parse tyrian.pic -> list of 13 decoded 320x200 8-bit images (64,000 B each)."""
    raw = find_ci(data_dir, "tyrian.pic").read_bytes()
    count = struct.unpack_from("<H", raw, 0)[0]
    offsets = list(struct.unpack_from(f"<{count}I", raw, 2))
    offsets.append(len(raw))
    pics = []
    for idx in range(count):
        chunk = raw[offsets[idx]:offsets[idx + 1]]
        out = bytearray(320 * 200)
        si = 0
        di = 0
        n = len(chunk)
        while si < n and di < 64000:
            b = chunk[si]
            si += 1
            if (b & 0xC0) == 0xC0:
                run = b & 0x3F
                if si >= n:
                    break
                val = chunk[si]
                si += 1
                end = min(64000, di + run)
                out[di:end] = bytes([val]) * (end - di)
                di = end
            else:
                out[di] = b
                di += 1
        pics.append(bytes(out))
    return pics


def build_hud_tile8(pic03: bytes):
    """Convert pic #3 (320x200 gameplay frame) into VIC-X Layer 1 TILE8 data.

    Playfield (cols 0..32, rows 0..22 -> 264x184) uses tile 0 (transparent).
    Right sidebar (cols 33..39, rows 0..24) and bottom bar (cols 0..32, rows 23..24)
    receive unique writable tiles 1..241 (242 tiles x 64 B = 15,488 B).
    Map is 64x32 (W64 | H32 = 4,096 B) so 40 visible columns fit without wrapping.
    """
    tile_map = bytearray(64 * 32 * 2)
    tiles = bytearray(64)  # tile 0: all-zero transparent
    next_tile = 1

    for row in range(25):
        for col in range(40):
            if col < 33 and row < 23:
                tid = 0
            else:
                tid = next_tile
                next_tile += 1
                block = bytearray(64)
                py0 = row * 8
                px0 = col * 8
                for y in range(8):
                    src = (py0 + y) * 320 + px0
                    row_bytes = pic03[src:src + 8]
                    # On VIC-X v1 TILE8, index 0 is transparent; remap black HUD wells
                    # to index 0x01 (near-black in gameplay palette 0) so Layer 0 never
                    # shows through the opaque sidebar or bottom bar.
                    block[y * 8:(y + 1) * 8] = bytes(0x01 if b == 0 else b for b in row_bytes)
                tiles.extend(block)
            struct.pack_into("<H", tile_map, (row * 64 + col) * 2, tid)

    assert next_tile == 242, f"expected 242 HUD tiles, got {next_tile}"
    return bytes(tile_map), bytes(tiles)


def build_sk_hud_tiles(pic03: bytes, opt_sprites: list, options_blob: bytes):
    """Pre-bake 31 sidekick IDs (0..30) x 1,024 B (Left box rows 8..9 + Right box rows 10..11,
    cols 35..38) for single-loop DMA HUD updates:
      [0..255]   Left  row 8  (tiles 59..62, VRAM_HUD_TILES + 3776)
      [256..511] Left  row 9  (tiles 66..69, VRAM_HUD_TILES + 4224)
      [512..767] Right row 10 (tiles 73..76, VRAM_HUD_TILES + 4672)
      [768..1023]Right row 11 (tiles 80..83, VRAM_HUD_TILES + 5120)
    Includes the bright green 1-px ammo indicator bar for ammo-limited sidekicks (ammo > 0).
    """
    out = bytearray()
    for opt_id in range(31):
        rec = options_blob[opt_id * 86:(opt_id + 1) * 86]
        ammo, icongr = rec[83], rec[85]
        sid = (icongr - 1) if icongr > 0 else None
        for row0, y_icon, y_bar in ((8, 65, 78), (10, 82, 95)):
            py0 = row0 * 8
            canvas = bytearray(32 * 16)
            for y in range(16):
                src = (py0 + y) * 320 + 280
                for x in range(32):
                    b = pic03[src + x]
                    canvas[y * 32 + x] = 0x01 if b == 0 else b
            if sid is not None and sid < len(opt_sprites) and opt_sprites[sid] is not None:
                w, h, pix = opt_sprites[sid]
                ox = 4 + max(0, (28 - w) // 2)
                oy = (y_icon - py0) + max(0, (13 - h) // 2)
                for sy in range(h):
                    dy = oy + sy
                    if 0 <= dy < 16:
                        for sx in range(w):
                            dx = ox + sx
                            if 0 <= dx < 32:
                                b = pix[sy * w + sx]
                                if b != 0:
                                    canvas[dy * 32 + dx] = b
                if ammo > 0:
                    by = y_bar - py0
                    for x in range(4, 32):
                        canvas[by * 32 + x] = 203
            for tr in range(2):
                for tc in range(4):
                    for ty in range(8):
                        off = (tr * 8 + ty) * 32 + tc * 8
                        out.extend(canvas[off:off + 8])
    return bytes(out)


def decode_sprite1(w: int, h: int, rle: bytes) -> bytes:
    """Decode Tyrian Sprite (RLE with 255=skip N, 254=newline, 253=skip 1) -> flat w*h 8-bit."""
    out = bytearray(w * h)
    x = 0
    y = 0
    i = 0
    n = len(rle)
    while i < n and y < h:
        b = rle[i]
        i += 1
        if b == 255:
            if i >= n:
                break
            x += rle[i]
            i += 1
        elif b == 254:
            x = w
        elif b == 253:
            x += 1
        else:
            if 0 <= x < w:
                out[y * w + x] = b
            x += 1
        if x >= w:
            x = 0
            y += 1
    return bytes(out)


def decode_sprite2_sheet(raw: bytes):
    """Decode a Sprite2 bank (tyrian.shp sheets 8-12 or newsh*.shp) -> list of 12x14 bitmaps."""
    if len(raw) < 2:
        return []
    first_ofs = struct.unpack_from("<H", raw, 0)[0]
    count = first_ofs // 2
    offsets = struct.unpack_from(f"<{count}H", raw, 0)
    sprites = []
    n = len(raw)
    for idx in range(count):
        pos = offsets[idx]
        if pos >= n:
            sprites.append(b"")
            continue
        out = bytearray(12 * 14)
        x = 0
        y = 0
        empty = True
        while pos < n and raw[pos] != 0x0F:
            ctrl = raw[pos]
            pos += 1
            skip = ctrl & 0x0F
            fill = (ctrl >> 4) & 0x0F
            x += skip
            if fill == 0:
                y += 1
                x -= 12
                if x < 0:
                    x = 0
            else:
                for _ in range(fill):
                    if pos >= n:
                        break
                    px = raw[pos]
                    pos += 1
                    if 0 <= y < 14 and 0 <= x < 12:
                        out[y * 12 + x] = px
                        if px != 0:
                            empty = False
                    x += 1
        sprites.append(b"" if empty else bytes(out))
    return sprites


def parse_main_shp(data_dir: Path):
    """Parse tyrian.shp -> (tables[0..6], sheets[8..12])."""
    raw = find_ci(data_dir, "tyrian.shp").read_bytes()
    count = struct.unpack_from("<H", raw, 0)[0]
    offsets = list(struct.unpack_from(f"<{count}I", raw, 2))
    offsets.append(len(raw))

    tables = []
    for t in range(7):
        pos = offsets[t]
        scount = struct.unpack_from("<H", raw, pos)[0]
        pos += 2
        entries = []
        for _ in range(scount):
            populated = raw[pos] != 0
            pos += 1
            if not populated:
                entries.append(None)
            else:
                w, h, sz = struct.unpack_from("<HHH", raw, pos)
                pos += 6
                rle = raw[pos:pos + sz]
                pos += sz
                entries.append((w, h, decode_sprite1(w, h, rle)))
        tables.append(entries)

    sheets = []
    for s in range(7, count):
        chunk = raw[offsets[s]:offsets[s + 1]]
        sheets.append(decode_sprite2_sheet(chunk))

    return tables, sheets


def parse_shapes_dat(data_dir: Path, ch: str):
    """Parse shapes<ch>.dat -> list of 600 tiles (None if blank, else 672 B 24x28)."""
    raw = find_ci(data_dir, f"shapes{ch}.dat").read_bytes()
    pos = 0
    n = len(raw)
    tiles = []
    for _ in range(600):
        if pos >= n:
            tiles.append(None)
            continue
        blank = raw[pos] != 0
        pos += 1
        if blank:
            tiles.append(None)
        else:
            tiles.append(raw[pos:pos + 672])
            pos += 672
    return tiles


def parse_item_database(raw: bytes, pos: int):
    """Parse Tyrian's item/weapon/enemy database (from tyrian.hdt or tyrian4.lvl)
    into exact packed little-endian C-struct binary blobs."""
    counts = struct.unpack_from("<7H", raw, pos)
    pos += 14
    weap_num, port_num, power_num, ship_num, opt_num, shield_num, enemy_num = counts
    assert (weap_num, port_num, power_num, ship_num, opt_num, shield_num, enemy_num) == (
        780, 42, 6, 13, 30, 10, 850
    ), f"unexpected item counts: {counts}"

    # 1. weapons[781]: 80 bytes each (matches tyr_weapon_t packed)
    # File layout is already packed little-endian!
    weap_size = (weap_num + 1) * 80
    weapons_blob = raw[pos:pos + weap_size]
    pos += weap_size

    def read_pstr(buf, p):
        slen = min(buf[p], 30)
        s = buf[p + 1:p + 1 + slen]
        return s + bytes(31 - len(s)), p + 31

    # 2. weaponPort[43]: 31(name) + 1(opnum) + 44(op[2][11]) + 2(cost) + 2(itemgr) + 2(poweruse) = 82 B
    ports_blob = bytearray()
    for _ in range(port_num + 1):
        name, pos = read_pstr(raw, pos)
        ports_blob.extend(name)
        ports_blob.extend(raw[pos:pos + 51])
        pos += 51

    # 3. special[47]: 31(name) + 2(itemgr) + 1(pwr) + 1(stype) + 2(wpn) = 37 B
    special_blob = bytearray()
    for _ in range(47):
        name, pos = read_pstr(raw, pos)
        special_blob.extend(name)
        special_blob.extend(raw[pos:pos + 6])
        pos += 6

    # 4. powerSys[7]: 31(name) + 2(itemgr) + 1(power) + 1(speed) + 2(cost) = 37 B
    power_blob = bytearray()
    for _ in range(power_num + 1):
        name, pos = read_pstr(raw, pos)
        power_blob.extend(name)
        power_blob.extend(raw[pos:pos + 6])
        pos += 6

    # 5. ships[14]: 31(name) + 2(shipgr) + 2(itemgr) + 1(ani) + 1(spd) + 1(dmg) + 2(cost) + 1(bigship) = 41 B
    ships_blob = bytearray()
    for _ in range(ship_num + 1):
        name, pos = read_pstr(raw, pos)
        ships_blob.extend(name)
        ships_blob.extend(raw[pos:pos + 10])
        pos += 10

    # 6. options[31]: 31(name) + 1(pwr) + 2(itemgr) + 2(cost) + 1(tr) + 1(option) + 1(opspd) +
    #                 1(ani) + 40(gr[20]) + 1(wport) + 2(wpnum) + 1(ammo) + 1(stop) + 1(icongr) = 86 B
    options_blob = bytearray()
    for _ in range(opt_num + 1):
        name, pos = read_pstr(raw, pos)
        options_blob.extend(name)
        options_blob.extend(raw[pos:pos + 55])
        pos += 55

    # 7. shields[11]: 31(name) + 1(tpwr) + 1(mpwr) + 2(itemgr) + 2(cost) = 37 B
    shields_blob = bytearray()
    for _ in range(shield_num + 1):
        name, pos = read_pstr(raw, pos)
        shields_blob.extend(name)
        shields_blob.extend(raw[pos:pos + 6])
        pos += 6

    # 8. enemyDat[851]: 77 bytes each (file layout is already packed little-endian!)
    enemy_size = (enemy_num + 1) * 77
    enemies_blob = raw[pos:pos + enemy_size]
    pos += enemy_size

    return {
        "weapons": bytes(weapons_blob),
        "ports": bytes(ports_blob),
        "special": bytes(special_blob),
        "power": bytes(power_blob),
        "ships": bytes(ships_blob),
        "options": bytes(options_blob),
        "shields": bytes(shields_blob),
        "enemies": bytes(enemies_blob),
    }


def parse_all_episode_levels(data_dir: Path, shapes_dir: dict, blank_tile_xram: int):
    """Parse every level across tyrian1.lvl .. tyrian4.lvl."""
    episodes = []
    ep4_item_raw = None
    ep4_item_pos = 0

    for ep in range(1, MAX_EPISODES + 1):
        raw = find_ci(data_dir, f"tyrian{ep}.lvl").read_bytes()
        lvl_num = struct.unpack_from("<H", raw, 0)[0]
        lvl_pos = struct.unpack_from(f"<{lvl_num}I", raw, 2)
        if ep == 4:
            ep4_item_raw = raw
            ep4_item_pos = lvl_pos[lvl_num - 1]

        levels = []
        pair_count = lvl_num // 2
        for k in range(pair_count):
            ev_pos = lvl_pos[k * 2]
            map_pos = lvl_pos[k * 2 + 1]
            char_map = chr(raw[ev_pos])
            char_shape = chr(raw[ev_pos + 1]).lower()
            map_x, map_x2, map_x3 = struct.unpack_from("<HHH", raw, ev_pos + 2)
            p = ev_pos + 8
            enemy_max = struct.unpack_from("<H", raw, p)[0]
            p += 2
            level_enemies = raw[p:p + enemy_max * 2]
            p += enemy_max * 2
            max_event = struct.unpack_from("<H", raw, p)[0]
            p += 2
            # Events are already 11 bytes each: u16 time, u8 type, s16 dat, s16 dat2, s8 d3, s8 d5, s8 d6, u8 d4
            # Append one sentinel event with eventtime = 65500
            events_blob = raw[p:p + max_event * 11] + struct.pack("<HBhhbbbB", 65500, 0, 0, 0, 0, 0, 0, 0)

            mp = map_pos
            map_sh = []
            for layer in range(3):
                slots = struct.unpack_from(">128H", raw, mp)
                mp += 128 * 2
                map_sh.append(slots)

            map1 = raw[mp:mp + 300 * 14]
            mp += 300 * 14
            map2 = raw[mp:mp + 600 * 14]
            mp += 600 * 14
            map3 = raw[mp:mp + 600 * 15]

            tile_table = shapes_dir[char_shape]
            resolved = bytearray()
            for layer in range(3):
                for slot in range(72):
                    tid = map_sh[layer][slot]
                    if tid == 0 or tid > 600:
                        addr = blank_tile_xram if layer == 0 else 0
                    elif layer == 1 and slot == 71:
                        addr = 0
                    elif layer == 2 and slot >= 70:
                        addr = 0
                    else:
                        addr = tile_table[tid - 1]
                        if addr == 0 and layer == 0:
                            addr = blank_tile_xram
                    resolved.extend(struct.pack("<I", addr))

            levels.append({
                "char_map": char_map,
                "char_shape": char_shape,
                "shape_idx": SHAPES_CHARS.index(char_shape),
                "map_x": map_x,
                "map_x2": map_x2,
                "map_x3": map_x3,
                "enemy_max": enemy_max,
                "level_enemies": level_enemies,
                "max_event": max_event,
                "events": events_blob,
                "tile_xram": bytes(resolved),
                "map1": map1,
                "map2": map2,
                "map3": map3,
            })
        episodes.append(levels)

    return episodes, (ep4_item_raw, ep4_item_pos)


def save_preview_png(path: Path, width: int, height: int, pixels: bytes, pal_rgba: bytes):
    img = Image.frombytes("P", (width, height), pixels)
    rgb = bytearray(768)
    for i in range(256):
        rgb[i * 3 + 0] = pal_rgba[i * 4 + 0]
        rgb[i * 3 + 1] = pal_rgba[i * 4 + 1]
        rgb[i * 3 + 2] = pal_rgba[i * 4 + 2]
    img.putpalette(rgb)
    img.save(path)


def pack_into_reu(data_dir: Path, reu: bytearray, build_dir: Path, write_previews: bool = False):
    """Decode and pack all Tyrian 2.1 graphics & data into the 16 MB REU buffer."""
    pals = parse_palettes(data_dir)
    pics = parse_pics(data_dir)
    hud_map, hud_tiles = build_hud_tile8(pics[2])  # pic #3 (index 2) is gameplay HUD
    tables, main_sheets = parse_main_shp(data_dir)

    cursor = XRAM_ASSETS_BASE

    def alloc(blob: bytes) -> int:
        nonlocal cursor
        addr = cursor
        end = addr + len(blob)
        if end > XRAM_LIMIT:
            raise SystemExit(f"XRAM overflow at ${addr:06X} (+{len(blob)} bytes)")
        reu[addr:end] = blob
        cursor = end
        return addr

    # 0. Prepare Data Cube face palettes & Shop backdrop (pic #1) so faces render
    # in their authentic per-character palettes while keeping the Shop frame (224..255)
    # and pre-baked fonts (0x01 shadow + 0xF1..0xFD gold/silver) 100% intact.
    # Remap the 144 low-index pixels in pic #1 (64 -> 224 exact match, 114 -> 244)
    # so pic #1 uses only indices {0} and 224..255.
    p0_mut = bytearray(pics[0])
    for i, b in enumerate(p0_mut):
        if b == 64:
            p0_mut[i] = 224
        elif b == 114:
            p0_mut[i] = 244
    pics[0] = bytes(p0_mut)

    # Authentic face_id (1..12) -> palette.dat index (all 12 disjoint from pic/level pals)
    face_pals = (1, 2, 3, 4, 6, 9, 11, 12, 16, 13, 14, 15)
    pal0 = pals[0]
    for fi, pi in enumerate(face_pals):
        raw_fp = pals[pi]
        # Find nearest index in 2..207 to original color 1 for remapping face pixel 1
        r1, g1, b1 = raw_fp[4], raw_fp[5], raw_fp[6]
        best_idx = 2
        best_d = 1 << 30
        for ci in range(2, 208):
            dr = raw_fp[ci * 4 + 0] - r1
            dg = raw_fp[ci * 4 + 1] - g1
            db = raw_fp[ci * 4 + 2] - b1
            d = dr * dr + dg * dg + db * db
            if d < best_d:
                best_d = d
                best_idx = ci
        if fi < len(tables[4]) and tables[4][fi] is not None:
            fw, fh, fpix = tables[4][fi]
            if 1 in fpix:
                fpix = bytes(best_idx if b == 1 else b for b in fpix)
                tables[4][fi] = (fw, fh, fpix)
        # Keep portrait colors 2..207 bit-exact; overlay Shop/font colors 0..1 & 208..255
        merged = bytearray(raw_fp)
        merged[0:8] = pal0[0:8]
        merged[208 * 4:256 * 4] = pal0[208 * 4:256 * 4]
        pals[pi] = bytes(merged)

    # 1. Palettes (23 x 1024 B = 23,552 B)
    pal_base = cursor
    for p in pals:
        alloc(p)
    cursor = align256(cursor)

    # 2. Fullscreen 320x200 pictures (13 x 64,000 B = 832,000 B)
    pic_addrs = [alloc(img) for img in pics]
    cursor = align256(cursor)

    # 2b. Gameplay HUD Layer 1 TILE8 map (4,096 B) + tile data (15,488 B)
    hud_map_xram = alloc(hud_map)
    cursor = align256(cursor)
    hud_tiles_xram = alloc(hud_tiles)
    cursor = align256(cursor)

    # 3. Background 24x28 tiles (shapesw/x/y/z/).dat) + blank tile + runtime directory
    blank_tile_xram = alloc(bytes(672))
    shapes_dir = {}
    total_bg_tiles = 0
    for ch in SHAPES_CHARS:
        tiles = parse_shapes_dat(data_dir, ch)
        tile_addrs = []
        for t in tiles:
            if t is None:
                tile_addrs.append(0)
            else:
                tile_addrs.append(alloc(t))
                total_bg_tiles += 1
        shapes_dir[ch] = tile_addrs
    cursor = align256(cursor)

    bg_dir_blob = bytearray()
    for ch in SHAPES_CHARS:
        for addr in shapes_dir[ch]:
            bg_dir_blob.extend(struct.pack("<I", addr))
    bg_dir_xram = alloc(bytes(bg_dir_blob))
    cursor = align256(cursor)

    # 4. Main UI/font/weapon Sprite1 tables (0..6) + runtime directory
    spr1_count = 0
    spr1_dir_blob = bytearray()
    for t_idx in range(SPR1_TABLES_MAX):
        entries = tables[t_idx] if t_idx < len(tables) else []
        for s_idx in range(SPR1_PER_TABLE):
            if s_idx < len(entries) and entries[s_idx] is not None:
                w, h, pix = entries[s_idx]
                addr = alloc(pix)
                spr1_count += 1
                spr1_dir_blob.extend(struct.pack("<IHH", addr, w, h))
            else:
                spr1_dir_blob.extend(struct.pack("<IHH", 0, 0, 0))
    cursor = align256(cursor)
    spr1_dir_xram = alloc(bytes(spr1_dir_blob))
    cursor = align256(cursor)

    # 4b. Pre-baked colored font banks (3 fonts x 3 styles x 128 glyphs) for fast DMA text
    font_dir_blob = bytearray()
    font_glyph_count = 0
    for f_idx in range(3):
        entries = tables[f_idx] if f_idx < len(tables) else []
        for style in range(3):
            for g_idx in range(128):
                if g_idx < len(entries) and entries[g_idx] is not None:
                    w, h, pix = entries[g_idx]
                    colored = recolor_font_glyph(pix, style, f_idx)
                    addr = alloc(colored)
                    font_dir_blob.extend(struct.pack("<IHH", addr, w, h))
                    font_glyph_count += 1
                else:
                    font_dir_blob.extend(struct.pack("<IHH", 0, 0, 0))
    cursor = align256(cursor)
    font_dir_xram = alloc(bytes(font_dir_blob))
    cursor = align256(cursor)

    # 5. Main Sprite2 sheets (8..12 -> banks 0..4) + newsh*.shp (banks 5..38) + shadow bank
    # Packed contiguously at fixed 168-byte stride (12x14) preceded by a 40-byte presence bitmask
    # (38 B for up to 304 sprites + 2 B pad at data_xram - 40) for zero-REU runtime addressing!
    spr2_count = 0
    spr2_banks = []

    def pack_spr2_bank(sheet):
        nonlocal spr2_count
        count = len(sheet)
        assert count <= 304, f"Sprite2 bank too large: {count}"
        mask = bytearray(40)
        pixels = bytearray(count * 168)
        for idx, s in enumerate(sheet):
            if s:
                mask[idx >> 3] |= (1 << (idx & 7))
                pixels[idx * 168:idx * 168 + len(s)] = s
                spr2_count += 1
        alloc(bytes(mask))
        data_addr = alloc(bytes(pixels))
        spr2_banks.append((data_addr, count))

    for sheet in main_sheets:
        pack_spr2_bank(sheet)

    for ch in NEWSH_CHARS:
        raw = find_ci(data_dir, f"newsh{ch}.shp").read_bytes()
        pack_spr2_bank(decode_sprite2_sheet(raw))

    # 5b. Pre-baked 50%-dithered Ship Shadow Sprite2 bank (from spriteSheet9)
    ship_shadow_bank_id = len(spr2_banks)
    shadow_sheet = []
    for s in main_sheets[1]:
        if not s:
            shadow_sheet.append(b"")
        else:
            sh = bytearray(len(s))
            for y in range(14):
                row = y * 12
                for x in range(12):
                    if s[row + x] != 0 and ((x ^ y) & 1):
                        sh[row + x] = 0x01
            shadow_sheet.append(bytes(sh))
    pack_spr2_bank(shadow_sheet)
    cursor = align256(cursor)

    spr2_top_dir = bytearray()
    for data_addr, count in spr2_banks:
        spr2_top_dir.extend(struct.pack("<IHH", data_addr, count, 0xFFFF))
    cursor = align256(cursor)
    spr2_dir_xram = alloc(bytes(spr2_top_dir))
    cursor = align256(cursor)

    # 6. Pre-parsed levels across ALL 4 episodes (maps, events, resolved tile tables)
    episodes, (ep4_raw, ep4_pos) = parse_all_episode_levels(data_dir, shapes_dir, blank_tile_xram)
    level_dir_blob = bytearray()
    total_levels = 0
    for ep_idx in range(MAX_EPISODES):
        ep_levels = episodes[ep_idx]
        for lvl_idx in range(MAX_LEVELS_PER_EP):
            if lvl_idx < len(ep_levels):
                lv = ep_levels[lvl_idx]
                t_addr  = alloc(lv["tile_xram"])
                m1_addr = alloc(lv["map1"])
                m2_addr = alloc(lv["map2"])
                m3_addr = alloc(lv["map3"])
                ev_addr = alloc(lv["events"])
                en_addr = alloc(lv["level_enemies"]) if lv["level_enemies"] else 0
                level_dir_blob.extend(struct.pack(
                    "<IIIIIIHHHHHBB",
                    t_addr, m1_addr, m2_addr, m3_addr, ev_addr, en_addr,
                    lv["map_x"], lv["map_x2"], lv["map_x3"],
                    lv["max_event"], lv["enemy_max"],
                    lv["shape_idx"], 1
                ))
                total_levels += 1
            else:
                level_dir_blob.extend(bytes(36))
    cursor = align256(cursor)
    level_dir_xram = alloc(bytes(level_dir_blob))
    cursor = align256(cursor)

    # 6b. Structured item/weapon/enemy databases: Set 0 (Ep 1-3 tyrian.hdt) + Set 1 (Ep 4)
    hdt_raw = find_ci(data_dir, "tyrian.hdt").read_bytes()
    hdt_item_pos = struct.unpack_from("<I", hdt_raw, 0)[0]
    db_ep13 = parse_item_database(hdt_raw, hdt_item_pos)
    db_ep4  = parse_item_database(ep4_raw, ep4_pos)

    # Pre-baked Sidekick HUD icon tiles (31 opt_ids x 1,024 B = 31,744 B, 256-B aligned)
    sk_hud_xram = alloc(build_sk_hud_tiles(pics[2], tables[5], db_ep13["options"]))
    cursor = align256(cursor)

    # In-level Radio / Warning banner strings (12 x 32 B = 384 B, keeps .ovl_play lean)
    radio_msgs = (
        b"ENEMY BEHIND",
        b"LARGE MASS AHEAD",
        b"ENEMY AIRCRAFT",
        b"PLATFORMS CLEARED",
        b"PLATFORMS AHEAD",
        b"WARNING SPIKES",
        b"AFTERBURNERS ON",
        b"DANGER!",
        b"BONUS LEVEL",
        b"JOY: REGULAR",
        b"JOY: ALL WEAPONS",
        b"SPECIAL WEAPON!",
    )
    radio_blob = b"".join(m + bytes(32 - len(m)) for m in radio_msgs)
    radio_xram = alloc(radio_blob)
    cursor = align256(cursor)

    db_addrs = []
    for db in (db_ep13, db_ep4):
        d_map = {}
        for key in ("weapons", "ports", "special", "power", "ships", "options", "shields", "enemies"):
            d_map[key] = alloc(db[key])
            cursor = align256(cursor)
        db_addrs.append(d_map)

    # 6c. Map Tyrian's 1-based shapeFile[1..34] -> Sprite2 bank ID (0xFF if missing)
    shape_file_map = []
    for ch in SHAPE_FILE_CHARS:
        if ch in NEWSH_CHARS:
            shape_file_map.append(5 + NEWSH_CHARS.index(ch))
        else:
            shape_file_map.append(0xFF)

    # 6d. Decrypted Episode Mission Tables (levels1..4.dat) & Data Cubes (cubetxt1..4.dat)
    missions_blob = bytearray()
    total_missions = 0
    for ep_idx in range(MAX_EPISODES):
        ep_m = parse_episode_missions(data_dir, ep_idx + 1, len(episodes[ep_idx]))
        for m_idx in range(MAX_MISSIONS_PER_EP):
            if m_idx < len(ep_m):
                m = ep_m[m_idx]
                nb = m["name"].encode("ascii", "replace")[:23]
                nb = nb + bytes(24 - len(nb))
                rec = bytearray()
                rec.extend(nb)                        # 24 B name
                rec.append(m["lvl_file_num"])         # +24
                rec.append(m["song_id"])              # +25
                rec.extend(m["cubes"])                # +26..29
                rec.append(m["cube_count"])           # +30
                rec.extend(m["ships"])                # +31..34
                rec.extend(m["front"])                # +35..42
                rec.extend(m["rear"])                 # +43..48
                rec.extend(m["shield"])               # +49..52
                rec.extend(m["power"])                # +53..56
                rec.extend(m["opt_left"])             # +57..62
                rec.extend(m["opt_right"])            # +63..68
                rec.append(m["alt_idx"])              # +69
                rec.append(m["next_idx"])             # +70
                rec.append(1)                         # +71 valid
                rec.append(m["origin_planet"] & 0xFF) # +72 origin_planet
                rec.append(m["dest_planet"] & 0xFF)   # +73 dest_planet
                rec.append(m["alt_planet"] & 0xFF)    # +74 alt_planet
                rec.extend(bytes(5))                  # +75..79 reserved
                assert len(rec) == 80
                missions_blob.extend(rec)
                total_missions += 1
            else:
                missions_blob.extend(bytes(80))
    missions_xram = alloc(bytes(missions_blob))
    cursor = align256(cursor)

    cubes_blob = bytearray()
    total_cubes = 0
    for ep_idx in range(MAX_EPISODES):
        cb, cnt = parse_episode_cubes(data_dir, ep_idx + 1)
        cubes_blob.extend(cb)
        total_cubes += cnt
    cubes_xram = alloc(bytes(cubes_blob))
    cursor = align256(cursor)

    # 7. Structured raw text/script/demo files
    raw_files = [
        "tyrian.hdt", "tyrian.cdt",
        "levels1.dat", "levels2.dat", "levels3.dat", "levels4.dat",
        "cubetxt1.dat", "cubetxt2.dat", "cubetxt3.dat", "cubetxt4.dat",
        "demo.1", "demo.2", "demo.3", "demo.4", "demo.5",
    ]
    raw_dir = {}
    for fname in raw_files:
        blob = find_ci(data_dir, fname).read_bytes()
        raw_dir[fname] = (alloc(blob), len(blob))
        cursor = align256(cursor)

    # 8. Convert & pack all 41 LDS music tracks as 256-byte paged SID streams
    mus_path = find_ci(data_dir, "music.mus")
    cache_path = build_dir / "sid_music_cache.pkl"
    lds_src = Path(__file__).resolve().parent / "lds2sid.py"
    cache_sig = (mus_path.stat().st_size, int(lds_src.stat().st_mtime_ns))
    songs = None
    if cache_path.exists():
        try:
            with cache_path.open("rb") as f:
                saved_sig, saved_songs = pickle.load(f)
            if saved_sig == cache_sig:
                songs = saved_songs
        except Exception:
            songs = None
    if songs is None:
        songs = lds2sid.convert_all_songs(mus_path)
        with cache_path.open("wb") as f:
            pickle.dump((cache_sig, songs), f, protocol=pickle.HIGHEST_PROTOCOL)

    cursor = align256(cursor)
    songs_dir_blob = bytearray()
    for s in songs:
        cursor = align256(cursor)
        s_addr = alloc(s["stream"])
        assert (s_addr & 0xFF) == 0
        base_page = s_addr >> 8
        end_page = base_page + s["pages"]
        loop_page = base_page + s["loop_page"]
        title_b = s["title"].upper().encode("ascii", "replace")[:31]
        title_pad = title_b + bytes(32 - len(title_b))
        songs_dir_blob.extend(struct.pack("<HHHH", base_page, end_page, loop_page, min(65535, s["frames"])))
        songs_dir_blob.extend(title_pad)
    cursor = align256(cursor)
    songs_dir_xram = alloc(bytes(songs_dir_blob))
    cursor = align256(cursor)

    # 9. Decrypted credits (tyrian.cdt) & Episode 3 ending FMV (tyrend.anm)
    credits_blob, credits_count = parse_credits(data_dir)
    credits_xram = alloc(credits_blob)
    cursor = align256(cursor)

    end_pal, end_frames, end_frame_count = decode_tyrend_anm(data_dir, build_dir)
    end_pal_xram = alloc(end_pal)
    cursor = align256(cursor)
    end_frames_xram = alloc(end_frames)
    cursor = align256(cursor)

    # Emit C header with exact XRAM offsets for resident & overlays
    hdr = build_dir / "tyr_assets.h"
    lines = [
        "/* Auto-generated by tools/tyr_pack.py — do not edit by hand. */",
        "#ifndef TYR_ASSETS_H",
        "#define TYR_ASSETS_H",
        "",
        f"#define TYR_PAL_COUNT         {len(pals)}u",
        f"#define TYR_PAL_BASE_XRAM     0x{pal_base:06X}UL",
        f"#define TYR_PIC_COUNT         {len(pics)}u",
        f"#define TYR_HUD_MAP_XRAM      0x{hud_map_xram:06X}UL",
        f"#define TYR_HUD_MAP_LEN       {len(hud_map)}u",
        f"#define TYR_HUD_TILES_XRAM    0x{hud_tiles_xram:06X}UL",
        f"#define TYR_HUD_TILES_LEN     {len(hud_tiles)}u",
        f"#define TYR_SK_HUD_XRAM       0x{sk_hud_xram:06X}UL",
        f"#define TYR_RADIO_XRAM        0x{radio_xram:06X}UL",
        "",
        f"#define TYR_BG_DIR_XRAM       0x{bg_dir_xram:06X}UL",
        f"#define TYR_SPR1_DIR_XRAM     0x{spr1_dir_xram:06X}UL",
        f"#define TYR_FONT_DIR_XRAM     0x{font_dir_xram:06X}UL",
        f"#define TYR_SPR2_DIR_XRAM     0x{spr2_dir_xram:06X}UL",
        f"#define TYR_SPR2_BANK_COUNT   {len(spr2_banks)}u",
        f"#define TYR_MISSIONS_XRAM     0x{missions_xram:06X}UL",
        f"#define TYR_MISSIONS_PER_EP   {MAX_MISSIONS_PER_EP}u",
        f"#define TYR_CUBES_XRAM        0x{cubes_xram:06X}UL",
        f"#define TYR_CUBES_PER_EP      {MAX_CUBES_PER_EP}u",
        f"#define TYR_SONGS_DIR_XRAM    0x{songs_dir_xram:06X}UL",
        f"#define TYR_SONG_COUNT        {len(songs)}u",
        f"#define TYR_CREDITS_XRAM      0x{credits_xram:06X}UL",
        f"#define TYR_CREDITS_COUNT     {credits_count}u",
        f"#define TYR_END_PAL_XRAM      0x{end_pal_xram:06X}UL",
        f"#define TYR_END_FRAMES_XRAM   0x{end_frames_xram:06X}UL",
        f"#define TYR_END_FRAME_COUNT   {end_frame_count}u",
        "",
        "/* Sprite2 bank IDs: 0..4 = tyrian.shp sheets 8..12, 5..38 = newsh* */",
        "#define TYR_BANK_SHOTS1       0u  /* spriteSheet8 */",
        "#define TYR_BANK_SHIPS        1u  /* spriteSheet9 */",
        "#define TYR_BANK_POWERUPS     2u  /* spriteSheet10 */",
        "#define TYR_BANK_COINS        3u  /* spriteSheet11 */",
        "#define TYR_BANK_SHOTS2       4u  /* spriteSheet12 */",
        "#define TYR_BANK_EXPLOSIONS   11u /* newsh6.shp */",
        f"#define TYR_BANK_DESTRUCT     {5 + NEWSH_CHARS.index('~')}u /* newsh~.shp */",
        f"#define TYR_BANK_SHIP_SHADOW  {ship_shadow_bank_id}u /* 50%-dithered ship shadows */",
        "#define TYR_BANK_NEWSH_BASE   5u",
        "",
        "/* Level directory (4 episodes x 24 levels x 36 B) */",
        f"#define TYR_LEVEL_DIR_XRAM    0x{level_dir_xram:06X}UL",
        f"#define TYR_LEVELS_PER_EP     {MAX_LEVELS_PER_EP}u",
        f"#define TYR_TOTAL_LEVELS      {total_levels}u",
        "",
        "/* Item / weapon / enemy databases (Set 0 = Ep 1-3, Set 1 = Ep 4) */",
        f"#define TYR_DB0_WEAPONS_XRAM  0x{db_addrs[0]['weapons']:06X}UL",
        f"#define TYR_DB0_PORTS_XRAM    0x{db_addrs[0]['ports']:06X}UL",
        f"#define TYR_DB0_SPECIAL_XRAM  0x{db_addrs[0]['special']:06X}UL",
        f"#define TYR_DB0_POWER_XRAM    0x{db_addrs[0]['power']:06X}UL",
        f"#define TYR_DB0_SHIPS_XRAM    0x{db_addrs[0]['ships']:06X}UL",
        f"#define TYR_DB0_OPTIONS_XRAM  0x{db_addrs[0]['options']:06X}UL",
        f"#define TYR_DB0_SHIELDS_XRAM  0x{db_addrs[0]['shields']:06X}UL",
        f"#define TYR_DB0_ENEMIES_XRAM  0x{db_addrs[0]['enemies']:06X}UL",
        f"#define TYR_DB1_WEAPONS_XRAM  0x{db_addrs[1]['weapons']:06X}UL",
        f"#define TYR_DB1_PORTS_XRAM    0x{db_addrs[1]['ports']:06X}UL",
        f"#define TYR_DB1_SPECIAL_XRAM  0x{db_addrs[1]['special']:06X}UL",
        f"#define TYR_DB1_POWER_XRAM    0x{db_addrs[1]['power']:06X}UL",
        f"#define TYR_DB1_SHIPS_XRAM    0x{db_addrs[1]['ships']:06X}UL",
        f"#define TYR_DB1_OPTIONS_XRAM  0x{db_addrs[1]['options']:06X}UL",
        f"#define TYR_DB1_SHIELDS_XRAM  0x{db_addrs[1]['shields']:06X}UL",
        f"#define TYR_DB1_ENEMIES_XRAM  0x{db_addrs[1]['enemies']:06X}UL",
        "",
        "/* 1-based Tyrian shapeFile[1..34] -> Sprite2 bank ID table */",
        "#define TYR_SHAPEFILE_BANKS { " + ", ".join(str(x) for x in shape_file_map) + " }",
        "",
        "/* Picture XRAM addresses (1-based Tyrian pic ID -> index id-1) */",
    ]
    for i, a in enumerate(pic_addrs):
        pidx = PCX_PAL[i] if i < len(PCX_PAL) else 0
        lines.append(f"#define TYR_PIC_{i + 1:02d}_XRAM      0x{a:06X}UL")
        lines.append(f"#define TYR_PIC_{i + 1:02d}_PAL       {pidx}u")
    lines.append("")
    lines.append("/* Raw structured data files in XRAM */")
    for fname, (addr, length) in raw_dir.items():
        sym = fname.upper().replace(".", "_")
        lines.append(f"#define TYR_FILE_{sym}_XRAM  0x{addr:06X}UL")
        lines.append(f"#define TYR_FILE_{sym}_LEN   {length}UL")
    lines.append("")
    lines.append(f"#define TYR_ASSETS_END_XRAM   0x{cursor:06X}UL")
    lines.append("#endif /* TYR_ASSETS_H */")
    hdr.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    print(
        f"  tyr_pack: {len(pals)} palettes, {len(pics)} pics, HUD (242 tiles), {total_bg_tiles} bg tiles, "
        f"{spr1_count} spr1, {font_glyph_count} font glyphs, {spr2_count} spr2 ({len(spr2_banks)} banks), "
        f"{total_levels} levels, {total_missions} missions, {total_cubes} cubes, {len(songs)} SID songs, 2 item DBs -> "
        f"{(cursor - XRAM_ASSETS_BASE) / (1024 * 1024):.2f} MB XRAM (ends at ${cursor:06X})"
    )

    if write_previews:
        prev = build_dir / "preview"
        prev.mkdir(exist_ok=True)
        for i, img in enumerate(pics):
            pidx = PCX_PAL[i] if i < len(PCX_PAL) else 0
            save_preview_png(prev / f"pic_{i + 1:02d}.png", 320, 200, img, pals[pidx])

    return cursor


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("data_dir", type=Path, help="Tyrian 2.1 data directory")
    ap.add_argument("build_dir", type=Path, help="Build output directory")
    ap.add_argument("--previews", action="store_true", help="Write PNG verification previews")
    args = ap.parse_args()

    args.build_dir.mkdir(parents=True, exist_ok=True)
    reu = bytearray(16 * 1024 * 1024)
    pack_into_reu(args.data_dir, reu, args.build_dir, write_previews=args.previews)


if __name__ == "__main__":
    main()
