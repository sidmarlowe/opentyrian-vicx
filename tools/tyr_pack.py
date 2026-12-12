#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 [Author]
"""Tyrian 2.1 -> VIC-X 16 MB XRAM (REU) asset converter and packer.

Reads an external directory of freeware Tyrian 2.1 data files (never committed
to this repository), decodes palettes, 320x200 pictures, 24x28 background tiles,
variable-size UI/font sprites, and 12x14 Sprite2 sheets into flat 8-bit VIC-X
DMA-ready bitmaps in XRAM, and emits build/tyr_assets.h + optional PNG previews.
"""

import argparse
import os
import struct
from pathlib import Path
from PIL import Image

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
    """Parse shapes<ch>.dat -> list of up to 600 tiles (None if blank, else 672 B 24x28)."""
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

    # 1. Palettes (23 x 1024 B = 23,552 B)
    pal_base = cursor
    for p in pals:
        alloc(p)
    cursor = align256(cursor)

    # 2. Fullscreen 320x200 pictures (13 x 64,000 B = 832,000 B)
    pic_addrs = []
    for idx, img in enumerate(pics):
        pic_addrs.append(alloc(img))
    cursor = align256(cursor)

    # 3. Background 24x28 tiles (shapesw/x/y/z/).dat)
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

    # 4. Main UI/font/weapon Sprite1 tables (0..6)
    spr1_count = 0
    spr1_meta = []
    for t_idx, entries in enumerate(tables):
        t_meta = []
        for item in entries:
            if item is None:
                t_meta.append((0, 0, 0))
            else:
                w, h, pix = item
                addr = alloc(pix)
                t_meta.append((w, h, addr))
                spr1_count += 1
        spr1_meta.append(t_meta)
    cursor = align256(cursor)

    # 5. Main Sprite2 sheets (8..12) + all newsh*.shp enemy/explosion/shop/destruct banks
    spr2_count = 0
    main_sheet_addrs = []
    for sheet in main_sheets:
        addrs = []
        for s in sheet:
            if not s:
                addrs.append(0)
            else:
                addrs.append(alloc(s))
                spr2_count += 1
        main_sheet_addrs.append(addrs)

    newsh_addrs = {}
    for ch in NEWSH_CHARS:
        raw = find_ci(data_dir, f"newsh{ch}.shp").read_bytes()
        sheet = decode_sprite2_sheet(raw)
        addrs = []
        for s in sheet:
            if not s:
                addrs.append(0)
            else:
                addrs.append(alloc(s))
                spr2_count += 1
        newsh_addrs[ch] = addrs
    cursor = align256(cursor)

    # 6. Structured raw game files (levels, scripts, datacubes, hdt, credits, demos)
    raw_files = [
        "tyrian.hdt", "tyrian.cdt",
        "tyrian1.lvl", "tyrian2.lvl", "tyrian3.lvl", "tyrian4.lvl",
        "levels1.dat", "levels2.dat", "levels3.dat", "levels4.dat",
        "cubetxt1.dat", "cubetxt2.dat", "cubetxt3.dat", "cubetxt4.dat",
        "demo.1", "demo.2", "demo.3", "demo.4", "demo.5",
    ]
    raw_dir = {}
    for fname in raw_files:
        blob = find_ci(data_dir, fname).read_bytes()
        raw_dir[fname] = (alloc(blob), len(blob))
        cursor = align256(cursor)

    # Emit C header with exact XRAM offsets for resident & overlays
    hdr = build_dir / "tyr_assets.h"
    lines = [
        "/* Auto-generated by tools/tyr_pack.py — do not edit by hand. */",
        "#ifndef TYR_ASSETS_H",
        "#define TYR_ASSETS_H",
        "",
        f"#define TYR_PAL_COUNT      {len(pals)}u",
        f"#define TYR_PAL_BASE_XRAM  0x{pal_base:06X}UL",
        f"#define TYR_PIC_COUNT      {len(pics)}u",
        "",
        "/* Picture XRAM addresses (1-based Tyrian pic ID -> index id-1) */",
    ]
    for i, a in enumerate(pic_addrs):
        pidx = PCX_PAL[i] if i < len(PCX_PAL) else 0
        lines.append(f"#define TYR_PIC_{i + 1:02d}_XRAM   0x{a:06X}UL")
        lines.append(f"#define TYR_PIC_{i + 1:02d}_PAL    {pidx}u")
    lines.append("")
    lines.append("/* Raw structured data files in XRAM */")
    for fname, (addr, length) in raw_dir.items():
        sym = fname.upper().replace(".", "_")
        lines.append(f"#define TYR_FILE_{sym}_XRAM  0x{addr:06X}UL")
        lines.append(f"#define TYR_FILE_{sym}_LEN   {length}UL")
    lines.append("")
    lines.append(f"#define TYR_ASSETS_END_XRAM 0x{cursor:06X}UL")
    lines.append("#endif /* TYR_ASSETS_H */")
    hdr.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    print(
        f"  tyr_pack: {len(pals)} palettes, {len(pics)} pics, {total_bg_tiles} bg tiles, "
        f"{spr1_count} spr1, {spr2_count} spr2, {len(raw_files)} data files -> "
        f"{(cursor - XRAM_ASSETS_BASE) / (1024 * 1024):.2f} MB XRAM "
        f"(ends at ${cursor:06X})"
    )

    if write_previews:
        prev = build_dir / "preview"
        prev.mkdir(exist_ok=True)
        for i, img in enumerate(pics):
            pidx = PCX_PAL[i] if i < len(PCX_PAL) else 0
            save_preview_png(prev / f"pic_{i + 1:02d}.png", 320, 200, img, pals[pidx])
        # Contact sheet of first 64 non-blank tiles from shapesz.dat
        tiles_z = [t for t in parse_shapes_dat(data_dir, "z") if t is not None][:64]
        sheet = bytearray((8 * 24) * (8 * 28))
        for idx, t in enumerate(tiles_z):
            gx, gy = (idx % 8) * 24, (idx // 8) * 28
            for row in range(28):
                dst = (gy + row) * (8 * 24) + gx
                sheet[dst:dst + 24] = t[row * 24:(row + 1) * 24]
        save_preview_png(prev / "tiles_z_sample.png", 8 * 24, 8 * 28, bytes(sheet), pals[0])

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
