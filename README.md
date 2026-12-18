# OpenTyrian for C64 Ultimate / VIC-X

A Commodore 64 Ultimate / **VIC-X** port of [OpenTyrian](https://github.com/opentyrian/opentyrian) (the open-source GPL-2.0 port of *Tyrian 2.1*), reusing the original 320×200 256-color artwork and porting all four episodes, game modes, audio, and bonus features.

## Download

Grab the latest ready-to-run release (`opentyrian.prg`, `opentyrian.reu`, and `opentyrian.mgl`) from the **[Releases page](https://github.com/sidmarlowe/opentyrian-vicx/releases/latest)**.

## Features

- **All 4 Episodes (62 Levels)** across Story (Full Game), 1P Arcade, 2P Co-op Arcade, and Super Arcade modes, with both item/enemy databases (Episodes 1–3 `tyrian.hdt` and Episode 4), live left/right sidekicks, rear weapon mode switching, Special Weapons (`case 82`), authentic flight/shield/damage physics, special magnet/repulsor turrets (`251`–`255`), authentic `dlevel == -1` destroyed-structure ruins, lives/respawn/Game Over flow, Mission Debrief (Destruction % & Bonus Credits) with branching level selection, custom-graphic spawns (`case 49–52`), boss-wave progression & countdown events, in-level radio warning banners, and in-game Pause.
- **Authentic 256-Color Artwork & Hardware FX**: Original 264×184 playfield with 3-layer parallax scrolling, 50%-dithered parallax ship shadow, electric shield-hit/invulnerability visuals, Layer 1 `TILE8` HUD sidebar (live Score, Lives, Shield/Armor/Power gauges, Front/Rear weapon power bars, Rear Mode LEDs, Sidekick status icons, Boss HP bar, and toggleable FPS readout), VIC-X hardware palette color filters/lightning flashes (`case 44`) and environment/weather smoothies (`case 64`), end-of-level ship warp-out, 24×28 background tiles, 12×14 / 24×28 sprites, explosions, and metallic bitmap fonts.
- **Ship Upgrade Shop, Planet Navigation Map & Data Cubes**: Full intermission shop with Shield halo & weapon/sidekick preview bay (ships, front/rear weapons + Lv 1–11 power upgrades, left/right sidekicks, shields, generators), interactive **Play Next Level** Planet Navigation Map with animated routes and branching destinations, authentic per-character palette Data Cubes (`cubetxt1..4.dat`), High Score pilot name entry, and 6 persistent save slots (`TYRIAN.SAV` via UCI with XRAM fallback).
- **SID Music & Synthesized SFX**: Offline OPL2-to-SID converter (`tools/lds2sid.py`) for all 41 `music.mus` tracks, 50 Hz IRQ-driven streamer with Dual-SID (`$D400` + `$D420`) default and Single-SID (`$D400`) option, 29 synthesized SID SFX patches (zero `$D418` digis), and an interactive **Jukebox** with real-time 6-voice visualizer.
- **Destruct! Minigame**: Scorched-Earth artillery game with 5 modes (`5-Card War`, `Traditional`, `Heli Assault`, `Heli Defense`, `Outgunned`), 1P vs CPU AI or 2P head-to-head, 10 weapons, wind/gravity fixed-point ballistics, and destructible 320×200 terrain.
- **Extras & Demos**: Tear-free scrolling Credits (`tyrian.cdt`), full-screen 111-frame Episode 3 Ending FMV (`tyrend.anm`), and authentic `demo.1..5` playback (both via menu and Title Screen idle attract mode).
- **PAL & NTSC Support**: Automatic 50 Hz / 60 Hz detection with fixed-point 35 Hz logical tick pacing and VBlank-synchronized double-buffer flips.

## Target Hardware

- **VIC-X** graphics extension (Core 0.1.3+, 128 KB VRAM, 320×200 256-color palette, 2D DMA blitter with VRAM descriptor lists, tile/bitmap layers).
- **16 MB REU (XRAM)** holding all pre-decoded artwork, level maps, databases, streamed SID audio, ending FMV frames, and 6 swappable 23.75 KB code overlays (`$4500–$A3FF`).
- **C64 Ultimate Turbo** (`$D031` / `$D030`) for full-speed gameplay.
- **SID** (`$D400`), with **Dual-SID** (`$D420`) enabled by default and toggleable to Single-SID in Options or Jukebox.
- **Ultimate Command Interface (UCI)** for auto-loading `opentyrian.reu` and persisting `TYRIAN.SAV`.

## Controls

| Context | Port 2 Joystick | Keyboard |
|---|---|---|
| **Menus / Shop** | Up/Down/Left/Right, Fire | `W`/`A`/`S`/`D`, `SPACE` or `RETURN` (OK), `RUN/STOP` (Back) |
| **Gameplay (1P)** | Move & Fire | `W`/`A`/`S`/`D` (Move), `SPACE` or `RETURN` (Fire), `F1` (Toggle Rear Mode), `F5` (Fire Special), `F8` or `F7` (Toggle Joystick Fire: Regular / ALL Weapons), `P` (Pause), `RUN/STOP` (Exit to Menu/Shop) |
| **Gameplay (2P)** | Port 2 = P1, Port 1 = P2 | `F1` (P1 Rear Mode), `F8`/`F7` (P1 Regular / ALL), `P` (Pause), `RUN/STOP` (Exit) |
| **Destruct!** | L/R: Aim, U/D: Power, Fire: Shoot (Port 1 = P2 in 2P) | `W`/`A`/`S`/`D`, `SPACE`/`RETURN` (Shoot), `F1` (Next Unit), `F3` (Next Weapon), `RUN/STOP` (Back) |
| **Jukebox** | Up/Down: Track, Fire: Play, L/R: Single/Dual SID | `W`/`S`, `SPACE`/`RETURN`, `A`/`D`, `RUN/STOP` (Exit) |

## Tyrian 2.1 Data

Original *Tyrian 2.1* freeware data files are **not** included in this repository. Place the extracted `tyrian21` files in `data/tyrian21/` (git-ignored), or set the `TYRIAN_DATA` environment variable to their directory before building.

## Building

Requires:
- Python 3 (with Pillow)
- `llvm-mos` (`mos-c64-clang`, found on `PATH`, via `LLVM_MOS`, or in `.tools/llvm-mos/bin`)
- Optional: VIC-X-enabled VICE (`VICX_X64SC`, plus `VICX_DLLDIR` on Windows if needed) for headless verification (`--check`)

```sh
python build.py                       # build PRG, 16 MB REU, and MiSTer MGL into build/
python build.py --check --turbo       # also run a headless PAL screenshot check
python build.py --check --ntsc --turbo # run the headless check in NTSC mode
```

Build outputs in `build/`:
- `opentyrian.prg` — resident core (~15.6 KB)
- `opentyrian.reu` — 16 MB REU image containing all 6 overlays and packed game assets
- `opentyrian.mgl` — MiSTer launcher manifest

### Environment Variables

| Variable | Purpose |
|---|---|
| `LLVM_MOS` | Path to `llvm-mos` `bin/` directory (optional if on `PATH` or in `.tools/llvm-mos/bin`) |
| `TYRIAN_DATA` | Directory containing extracted Tyrian 2.1 data files (default: `data/tyrian21`) |
| `TYR_DEFS` | Space-separated extra `-D` preprocessor defines for test builds |
| `VICX_X64SC` | Path to VIC-X-enabled `x64sc` executable for `--check` |
| `VICX_VICE_DATA` | Path to VICE `data/` directory (optional; auto-detected relative to `VICX_X64SC`) |
| `VICX_DLLDIR` | Additional DLL directory added to `PATH` when invoking `x64sc` on Windows |

## Running

### C64 Ultimate
1. Copy `build/opentyrian.prg` and `build/opentyrian.reu` to the same folder on SD/USB.
2. Enable **16 MB REU**, **Command Interface (UCI)**, and **U64 Turbo Registers** (`$D031`).
3. Launch `opentyrian.prg` from the file browser (`opentyrian.reu` loads automatically via UCI if not already resident in REU RAM).

### MiSTer FPGA
Copy `build/opentyrian.prg`, `build/opentyrian.reu`, and `build/opentyrian.mgl` together and launch `opentyrian.mgl`.

### VICE (VIC-X-enabled)
```sh
x64sc -vicx -u64turbo 2 -u64speed 48 +u64badlines -reu -reusize 16384 -reuimage build/opentyrian.reu build/opentyrian.prg
```

## License

GPL-2.0-or-later (see [COPYING](COPYING)). C64 Ultimate / VIC-X port `Copyright (C) 2026 Sid Marlowe`. Derived from OpenTyrian (`Copyright (C) The OpenTyrian Development Team`). Original *Tyrian 2.1* data files are released as freeware by Jason Emery / Eclipse Productions under their own license; raw data files are not committed to this repository, while pre-built release downloads bundle the converted REU image for convenience.
