#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Sid Marlowe
"""Build OpenTyrian for C64 Ultimate / VIC-X.

Usage:
  python build.py                 build PRG, overlays, and 16 MB REU image
  python build.py --check         also run headless VICE verification screenshot
  python build.py --check --ntsc  run headless verification in NTSC mode
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "src"
BUILD = ROOT / "build"
TOOLS = ROOT / "tools"

REU_SIZE = 16 * 1024 * 1024
REU_SIG = b"OPENTYRIAN-VX01!"
OVL_DIR_SIZE = 6 * 8  # 6 overlays x 8 bytes

OVERLAYS = [
    ("ovl_menu",     ".ovl_menu"),
    ("ovl_shop",     ".ovl_shop"),
    ("ovl_play",     ".ovl_play"),
    ("ovl_loader",   ".ovl_loader"),
    ("ovl_destruct", ".ovl_destruct"),
    ("ovl_extras",   ".ovl_extras"),
]


def find_llvm_mos() -> Path:
    """Locate llvm-mos bin/ from $LLVM_MOS, PATH, or local .tools/llvm-mos/bin."""
    candidates = []
    if os.environ.get("LLVM_MOS"):
        candidates.append(Path(os.environ["LLVM_MOS"]))
    local_bin = ROOT / ".tools" / "llvm-mos" / "bin"
    if local_bin.is_dir():
        candidates.append(local_bin)

    exe_names = ("mos-c64-clang.bat", "mos-c64-clang.exe", "mos-c64-clang")
    for d in candidates:
        for name in exe_names:
            if (d / name).exists():
                return d

    for name in exe_names:
        found = shutil.which(name)
        if found:
            return Path(found).resolve().parent

    raise SystemExit(
        "llvm-mos not found. Set LLVM_MOS, add mos-c64-clang to PATH, "
        "or unpack llvm-mos into .tools/llvm-mos/"
    )


def run(cmd, env=None):
    cmd = [str(c) for c in cmd]
    res = subprocess.run(cmd, env=env)
    if res.returncode != 0:
        raise SystemExit(f"command failed ({res.returncode}): {' '.join(cmd)}")


def build_phase0_test_art():
    """Generate a deterministic 320x200 256-color test image and palette
    (or load Tyrian's actual title screen once Phase 1 packer is available)."""
    pal = bytearray(1024)
    # 16 hues x 16 brightness ramps (matching Tyrian's palette layout)
    hues = [
        (0, 0, 255), (0, 128, 255), (0, 255, 255), (0, 255, 128),
        (0, 255, 0), (128, 255, 0), (255, 255, 0), (255, 192, 0),
        (255, 128, 0), (255, 64, 0), (255, 0, 0), (255, 0, 128),
        (255, 0, 255), (128, 0, 255), (200, 200, 255), (255, 255, 255),
    ]
    for h, (r, g, b) in enumerate(hues):
        for v in range(16):
            idx = (h << 4) | v
            scale = v / 15.0
            pal[idx * 4 + 0] = round(r * scale)
            pal[idx * 4 + 1] = round(g * scale)
            pal[idx * 4 + 2] = round(b * scale)
            pal[idx * 4 + 3] = 0

    pix = bytearray(320 * 200)
    for y in range(200):
        row_off = y * 320
        hue = (y * 16) // 200
        for x in range(320):
            if x < 264:
                val = (x * 16) // 264
                pix[row_off + x] = (hue << 4) | val
            else:
                # 56px sidebar preview region
                pix[row_off + x] = (14 << 4) | (3 + ((x + y) & 3))
    return bytes(pal), bytes(pix)


def build_code(mos_bin: Path):
    clang = mos_bin / ("mos-c64-clang.bat" if os.name == "nt" else "mos-c64-clang")
    objcopy = mos_bin / ("llvm-objcopy.exe" if os.name == "nt" else "llvm-objcopy")
    size_tool = mos_bin / ("llvm-size.exe" if os.name == "nt" else "llvm-size")

    sources = [
        SRC / "hal" / "vicx_hal.S",
        SRC / "hal" / "c64_irq.S",
        SRC / "hal" / "sid_audio.S",
        SRC / "hal" / "vicx_hal.c",
        SRC / "hal" / "c64_io.c",
        SRC / "hal" / "sid_audio.c",
        SRC / "hal" / "vicx_blit.c",
        SRC / "game" / "tyr_data.c",
        SRC / "main.c",
        SRC / "ovl_menu.c",
        SRC / "ovl_shop.c",
        SRC / "ovl_loader.c",
        SRC / "ovl_play.c",
        SRC / "ovl_destruct.c",
        SRC / "ovl_extras.c",
    ]

    prg = BUILD / "opentyrian.prg"
    elf = BUILD / "opentyrian.prg.elf"
    mapfile = BUILD / "opentyrian.map"
    obj_dir = BUILD / "obj"
    obj_dir.mkdir(exist_ok=True)

    common_flags = [
        "-Oz",
        "-std=c99",
        "-Wall",
        "-Wextra",
        "-ffunction-sections",
        "-fdata-sections",
        f"-I{SRC}",
        f"-I{BUILD}",
    ]
    if os.environ.get("TYR_SLOW"):
        common_flags.append("-DTYR_SLOW=1")
    extra_defs = os.environ.get("TYR_DEFS", "").split()
    for d in extra_defs:
        common_flags.append(f"-D{d}")

    objs = []
    for src in sources:
        obj_name = f"{src.stem}_asm.o" if src.suffix == ".S" else f"{src.stem}.o"
        obj = obj_dir / obj_name
        # Compile with -fno-lto for overlay objects so their .rodata stays cleanly in-object
        flags = list(common_flags)
        if src.stem.startswith("ovl_"):
            flags.append("-fno-lto")
        run([clang, *flags, "-c", src, "-o", obj])
        objs.append(obj)

    run([
        clang,
        "-Oz",
        "-Wl,--gc-sections",
        f"-T{SRC / 'ld' / 'opentyrian.ld'}",
        f"-Wl,-Map={mapfile}",
        "-o", prg,
        *objs,
    ])

    if not elf.exists():
        raise SystemExit(f"expected ELF output at {elf}")

    run([size_tool, elf])

    ovl_bins = []
    for name, sec in OVERLAYS:
        out_bin = BUILD / f"{name}.bin"
        run([objcopy, "-O", "binary", f"--only-section={sec}", elf, out_bin])
        ovl_bins.append((name, out_bin.read_bytes()))
        if len(ovl_bins[-1][1]) > 0x5500:
            raise SystemExit(f"overlay {name} exceeds 0x5500 bytes ({len(ovl_bins[-1][1])} bytes)")

    return prg, ovl_bins


def prepare_assets(use_tyrian_data: bool):
    """Allocate 16 MB REU buffer and pack Tyrian 2.1 assets (or Phase 0 test art),
    generating build/tyr_assets.h before C compilation."""
    reu = bytearray(REU_SIZE)
    tyrian_dir = Path(os.environ.get("TYRIAN_DATA", ROOT / "data" / "tyrian21"))
    if use_tyrian_data and (TOOLS / "tyr_pack.py").exists() and (tyrian_dir / "tyrian.pic").exists():
        sys.path.insert(0, str(TOOLS))
        import tyr_pack  # noqa: E402
        tyr_pack.pack_into_reu(tyrian_dir, reu, BUILD)
    else:
        pal, pix = build_phase0_test_art()
        reu[0x040000:0x040000 + len(pal)] = pal
        reu[0x040400:0x040400 + len(pix)] = pix
        (BUILD / "tyr_assets.h").write_text(
            "#ifndef TYR_ASSETS_H\n"
            "#define TYR_ASSETS_H\n"
            "#define TYR_PAL_BASE_XRAM  0x040000UL\n"
            "#define TYR_PIC_04_XRAM    0x040400UL\n"
            "#define TYR_PIC_04_PAL     0u\n"
            "#endif\n",
            encoding="utf-8",
            newline="\n",
        )
    return reu


def finalize_reu(reu: bytearray, ovl_bins):
    # Pack overlays starting at $000100 (after 48-byte directory at $000000)
    cursor = 0x000100
    for idx, (name, data) in enumerate(ovl_bins):
        if data:
            reu[cursor:cursor + len(data)] = data
            struct.pack_into("<IHH", reu, idx * 8, cursor, len(data), 0)
            print(f"  overlay {name:12s}: XRAM ${cursor:06X}, {len(data):5d} bytes")
            cursor = (cursor + len(data) + 255) & ~255
        else:
            struct.pack_into("<IHH", reu, idx * 8, 0, 0, 0)

    if cursor > 0x040000:
        raise SystemExit(f"overlays overflow reserved 256 KB region (${cursor:06X})")

    # Signature at end of 16 MB REU
    reu[REU_SIZE - 16:REU_SIZE] = REU_SIG
    reu_path = BUILD / "opentyrian.reu"
    reu_path.write_bytes(reu)
    return reu_path


def write_mgl():
    mgl = (
        '<mistergamedescription>\n'
        '    <rbf>_Computer/C64X</rbf>\n'
        '    <file delay="1" type="s" index="2" path="opentyrian.reu"/>\n'
        '    <file delay="2" type="f" index="1" path="opentyrian.prg"/>\n'
        '</mistergamedescription>\n'
    )
    (BUILD / "opentyrian.mgl").write_text(mgl, encoding="utf-8", newline="\n")


def run_check(prg: Path, reu: Path, ntsc: bool, cycles: int, turbo: bool):
    x64sc = os.environ.get("VICX_X64SC")
    if not x64sc:
        raise SystemExit("set VICX_X64SC to the VIC-X-enabled x64sc executable to use --check")
    x64sc_path = Path(x64sc)
    if not x64sc_path.exists():
        raise SystemExit(f"VICX_X64SC does not exist: {x64sc_path}")

    env = os.environ.copy()
    dlldir = env.get("VICX_DLLDIR")
    if dlldir:
        env["PATH"] = dlldir + os.pathsep + env.get("PATH", "")

    shot = BUILD / ("opentyrian-check-ntsc.png" if ntsc else "opentyrian-check.png")
    if shot.exists():
        shot.unlink()

    cmd = [
        x64sc_path,
        "-default",
        "-warp",
        "-sounddev", "dummy",
        "-autostartprgmode", "1",
        "-vicx",
        "-reu",
        "-reusize", "16384",
        "-reuimage", reu,
        "-limitcycles", str(cycles),
        "-exitscreenshot", shot,
    ]
    data_dir = env.get("VICX_VICE_DATA")
    if not data_dir:
        candidate = x64sc_path.parent.parent.parent / "data"
        if candidate.is_dir():
            data_dir = str(candidate)
    if data_dir:
        cmd.extend(["-directory", data_dir])
    if ntsc:
        cmd.append("-ntsc")
    if turbo:
        cmd.extend(["-u64turbo", "2", "-u64speed", "48", "+u64badlines"])
    cmd.extend(["-autostart", prg])

    res = subprocess.run([str(c) for c in cmd], env=env)
    if not shot.exists():
        raise SystemExit(f"VICE check did not produce screenshot (exit {res.returncode})")
    print(f"  screenshot: {shot}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="run headless VICE check screenshot")
    ap.add_argument("--ntsc", action="store_true", help="use NTSC timing for --check")
    ap.add_argument("--turbo", action="store_true", help="enable U64 turbo flags in VICE")
    ap.add_argument("--cycles", type=int, default=8000000, help="cycle limit for --check")
    ap.add_argument("--no-data", action="store_true", help="skip Tyrian 2.1 packing (Phase 0 test art)")
    args = ap.parse_args()

    BUILD.mkdir(exist_ok=True)
    mos_bin = find_llvm_mos()
    reu_buf = prepare_assets(use_tyrian_data=not args.no_data)
    prg, ovl_bins = build_code(mos_bin)
    reu = finalize_reu(reu_buf, ovl_bins)
    write_mgl()
    print(f"built {prg.name} ({prg.stat().st_size} bytes) + {reu.name} ({reu.stat().st_size // (1024 * 1024)} MB)")

    if args.check:
        run_check(prg, reu, args.ntsc, args.cycles, args.turbo)


if __name__ == "__main__":
    main()
