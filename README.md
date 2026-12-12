# OpenTyrian for C64 Ultimate / VIC-X

A Commodore 64 Ultimate / **VIC-X** port of [OpenTyrian](https://github.com/opentyrian/opentyrian) (the open-source GPL-2.0 port of *Tyrian 2.1*).

## Target Hardware

- **VIC-X v1** graphics extension (128 KB VRAM, 320×200 256-color palette, 2D DMA blitter with descriptor lists, tile/bitmap layers).
- **16 MB REU (XRAM)** holding all pre-decoded game graphics, level maps, data tables, streamed SID audio, and code overlays.
- **C64 Ultimate Turbo** CPU (`$D031` / `$D030`) for full-speed gameplay (build with `TYR_SLOW=1` to run without the turbo check on 1 MHz emulators).
- **SID** (`$D400`) for streamed music and synthesized sound effects, with optional Dual-SID (`$D420`) support.
- **Ultimate Command Interface (UCI)** for auto-loading `opentyrian.reu` and saving `TYRIAN.SAV`.

## Tyrian 2.1 Data

Original *Tyrian 2.1* freeware data files are **not** included in this repository. Place the extracted `tyrian21` files in `data/tyrian21/` (git-ignored), or set the `TYRIAN_DATA` environment variable to their directory before building.

## Building

Requires:
- Python 3 (with Pillow and NumPy)
- `llvm-mos` (`mos-c64-clang`, found on `PATH`, via `LLVM_MOS`, or in `.tools/llvm-mos/bin`)
- Optional: VIC-X-enabled VICE (`VICX_X64SC`, plus `VICX_DLLDIR` on Windows if needed) for headless verification (`--check`)

```sh
python build.py                # build PRG and REU image into build/
python build.py --check        # also run a headless screenshot check
python build.py --check --ntsc # run the headless check in NTSC mode
```

### Environment Variables

| Variable | Purpose |
|---|---|
| `LLVM_MOS` | Path to `llvm-mos` `bin/` directory (optional if on `PATH` or in `.tools/llvm-mos/bin`) |
| `TYRIAN_DATA` | Directory containing extracted Tyrian 2.1 data files (default: `data/tyrian21`) |
| `TYR_SLOW` | Set to `1` to bypass the hardware turbo-speed check (for 1 MHz VICE debugging) |
| `VICX_X64SC` | Path to VIC-X-enabled `x64sc` executable for `--check` |
| `VICX_VICE_DATA` | Path to VICE `data/` directory (optional; auto-detected relative to `VICX_X64SC`) |
| `VICX_DLLDIR` | Additional DLL directory added to `PATH` when invoking `x64sc` on Windows |

## Running

In VIC-X-enabled VICE:

```sh
x64sc -vicx -reu -reusize 16384 -reuimage build/opentyrian.reu build/opentyrian.prg
```

(Add `-u64turbo 1 -u64speed 64` if your VICE build supports U64 turbo emulation, or build with `TYR_SLOW=1`.)

On a C64 Ultimate:
1. Copy `build/opentyrian.prg` and `build/opentyrian.reu` to the same folder on SD/USB.
2. Enable **16 MB REU**, **Command Interface (UCI)**, and **U64 Turbo Registers** (`$D031`).
3. Launch `opentyrian.prg` from the file browser.

## License

GPL-2.0-or-later (see [COPYING](COPYING)). Derived from OpenTyrian (`Copyright (C) The OpenTyrian Development Team`). Original *Tyrian 2.1* data files are released under their own freeware license and are not distributed with this repository.
