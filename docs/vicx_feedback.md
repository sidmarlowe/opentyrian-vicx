# VIC-X Bug Report & Suggested Improvements

---

## Part 1: Bug Report

**Title:** `VICX_DMA_BUSY ($D05A bit 7) can deassert before C64->VRAM DMA and DMA lists finish retiring`

### Summary
On real C64 Ultimate hardware running the VIC-X v1 core with C64U turbo enabled (`$D030 = $01`, `$D031 = $8F`), polling `$D05A` bit 7 (`VICX_DMA_BUSY`) can return `0` **before** a C64→VRAM linear DMA transfer or a `VICX_DMA_LIST` execution has fully retired all writes to VRAM.

When software immediately launches `VICX_DMA_LIST` after polling `$D05A` bit 7 clear (even after **64 consecutive non-busy reads**), the blitter can outrun or read stale VRAM ahead of the just-uploaded `$FF` (`VICX_DMA_NONE`) list terminator, causing either dropped blits or — if VRAM beyond the list contains `0x00` bytes — execution of a zeroed descriptor (`op=0 COPY, flags=0 SRC_C64|DST_C64, len=0 -> 65536`) that overwrites all 64 KB of C64 RAM.

### Environment
- **Hardware:** Commodore 64 Ultimate (real hardware)
- **Turbo settings:** Turbo enabled via registers (`$D030 = $01`, `$D031 = $8F`)
- **VIC-X features used:** Layer 0 `BITMAP8` (double-buffered), Layer 1 `TILE8`, Port 0 (`$D04C-$D04F`), Blitter Descriptor Slot 0 (`$20880`) for C64→VRAM list uploads, `VICX_DMA_LIST` (`$D05A = $04`) alternating between two VRAM list buffers (`$1C900` / `$1E000`), and REU (`$DF00-$DF0A`) for XRAM reads.
- **VIC-X IRQs:** Masked via `VICX_IRQ_EN ($D049) = $00` around all Port 0, DMA trigger, and REU accesses.

### Steps to Reproduce
1. Leave target VRAM DMA list region (e.g. `$1E000..$1EFFF`) uninitialized (`0x00`).
2. Stage `N` valid 32-byte descriptors in 256-byte-aligned C64 RAM (`$E600`) followed by a terminator descriptor with `op = $FF` (`VICX_DMA_NONE`).
3. Upload `(N + 1) * 32` bytes linearly from C64 RAM to VRAM (`$1E000`) via Descriptor Slot 0 (`$20880`: `op = COPY`, `flags = SRC_C64 | DST_VRAM`, `len = (N + 1) * 32`, all 32 descriptor bytes explicitly written, `$D05A = 0`).
4. Wait for DMA completion by polling `$D05A` bit 7 (`BMI`) until 64 consecutive reads observe bit 7 = `0`.
5. Write `$1E000` to `VICX_DMALIST` (`$2085C`) and trigger `VICX_DMA_CMD ($D05A) = $04` (`VICX_DMA_LIST`).
6. Repeat at ~30 FPS (~2–3 list flushes/frame, ~120–250 2D XRAM→VRAM blits/frame) while overlapping CPU work and REU reads with alternating lists.

### Observed Behavior & Live RAM Forensics
- **Symptom A (Intermittent dropped blits):** Occasionally, a subset of descriptors in a batch (e.g., masked foreground tiles) fail to render while earlier/stale VRAM contents remain visible.
- **Symptom B (Catastrophic C64 RAM corruption after several minutes of play):** Reading live C64 RAM immediately after a crash captured the exact state:
  - The program contains **zero** `VICX_DMA_DST_C64` descriptors anywhere in its binary (verified via full disassembly).
  - Yet all 64 KB of C64 RAM had been shifted by `-$1902` (`dst[i] = src[(i + $1902) & 0xFFFF]`):
    - `$E700..$E77F` contained an exact copy of Zero Page `$02..$7F` captured at the moment of the crash.
    - Those preserved Zero Page registers showed the CPU had just executed a Descriptor Slot 0 linear transfer (`op=COPY, flags=SRC_C64|DST_VRAM, src=$E600, dst=$01E000, len=$0560` — `43 × 32` bytes), launched `VICX_DMA_LIST` on `$01E000`, and returned to wait for completion.
  - Because the `$FF` terminator at `$01E540` had not yet settled in VRAM when `VICX_DMA_LIST` read past descriptor 41, the blitter fetched a zeroed 32-byte slot (`op = 0x00 COPY`, `flags = 0x00 SRC_C64|DST_C64`, `len = 0x0000 -> 64 KB`), copying C64 RAM over itself.
- **Verified Workaround & Live Counter Proof (confirms root cause on real hardware):**
  Implementing all four steps below and instrumenting the Port 0 VRAM sentinel loop on real C64U hardware directly measured **39–74 premature `$D05A` drops (`retries`) with `timeouts = 0`** across a single 4-minute level playthrough, confirming that Port 0 VRAM readback is coherent and eliminating both the dropped tiles and the C64 RAM overwrite crash:
  1. Pre-filling the entire VRAM DMA list buffer with `0xFF`,
  2. Stamping a rotating sequence byte into the very last byte of the C64→VRAM upload (past the `$FF` terminator) and polling that exact VRAM address via Port 0 (`$D04C-$D04F`) until the byte matches (with a ~20 ms safety cap),
  3. Appending a 1-byte `VICX_DMA_FILL` sentinel at the end of every DMA list targeting a dedicated VRAM address (`$1FFF0`) and polling it via Port 0 until it retires, and
  4. Keeping `VICX_IRQ_EN ($D049) = $00` masked across the entire `VICX_DMA_LIST` execution so 60 Hz frame IRQs (`$D04A` read/write + SID writes) never collide with an in-flight async DMA list.

### Expected Behavior
1. `$D05A` bit 7 (`VICX_DMA_BUSY`) should assert immediately on the same bus cycle `$D05A` is written (zero-cycle latency before the next CPU instruction can read `$D05A`), and stay continuously `1` without glitches/gaps between list descriptors until the **final write** of the transfer or list has physically retired to VRAM/XRAM/C64 RAM.
2. When `VICX_DMA_LIST` completes, all VRAM writes from every descriptor in the list should be immediately coherent to subsequent Port 0 reads, display scanout, and REU transfers.

---

## Part 2: Suggested VIC-X Improvements

These changes would make real-world game development on VIC-X significantly easier, safer, and faster:

### 1. Reliability & Synchronization
- **Sticky `DMA_DONE` flag + optional `DMA_DONE` IRQ (in `$D04A` / `$D049`):**
  - A write-1-to-clear sticky `DMA_DONE` bit that only latches once the entire operation (or full `VICX_DMA_LIST`) has retired eliminates polling races and makes async CPU/blitter overlap trivial.
  - A matching IRQ enable bit in `$D049` would let games chain the next DMA batch directly from an ISR instead of polling between draw phases.
- **Hardware arbitration between REU (`$DF01`) and VIC-X XRAM DMA:**
  - Currently, software must fully drain any in-flight async `VICX_DMA_LIST` before issuing even a tiny 8-byte REU read (`$DF01`), which serializes CPU asset lookups against background blits.
  - Clean bus arbitration (or automatically stalling the REU trigger until the current XRAM burst yields) would unlock continuous CPU + blitter parallelism.
- **Safer default for `DST_C64` / zeroed descriptors:**
  - Because `op = $00` (`COPY`) and `flags = $00` (`SRC_C64 | DST_C64`) with `len = $0000` (`64 KB`) is the all-zeros pattern, any accidental overrun into zeroed VRAM nukes all of C64 RAM.
  - Treating `op = $00` as `NOP`/`END` (or gating `DST_C64` behind an explicit control bit, or requiring a non-zero enable bit in `flags`) would turn silent RAM destruction into a harmless no-op.

### 2. Performance & Bandwidth
- **Compact 2D Blit Descriptor Mode (16 bytes instead of 32 bytes):**
  - Over 95% of gameplay blits are simple 2D `COPY`, `MASKED`, or `FILL` operations that only use bytes `+0..+18` (and never touch `remap`, `xstep/ystep`, `xfrac/yfrac`, or `next` when walking sequentially).
  - A 16-byte compact list format (or allowing `VICX_DMA_LIST` to stream descriptors directly from C64 RAM or XRAM instead of requiring a C64→VRAM copy first) would cut C64 bus stall time per frame in half.
- **Hardware 2D Scissor / Clipping Rectangle for Blitter:**
  - Currently, the 6502 spends heavy CPU time per sprite/tile clipping signed `(x, y, w, h)` against the viewport (`0..264 × 0..184`) and recalculating 24-bit `xram_src + sx + sy * src_stride` offsets.
  - A hardware clip window (`CLIP_X0, CLIP_Y0, CLIP_X1, CLIP_Y1`) with signed `dst_x, dst_y` in 2D descriptors would remove one of the hottest 6502 bottlenecks and shrink resident code size dramatically.
- **Combined `MASKED + FILL` (Silhouette/Shadow/Flash) & `MASKED + REMAP` Ops:**
  - Action games constantly draw sprite shadows, hit-flash silhouettes, shields, and palette-shifted enemies.
  - Adding a **"masked solid fill"** mode (write `fill` color wherever `src != trans`) and allowing **`REMAP` (LUT) to respect `trans`** avoids storing duplicate shadow/flash/recolored sprite sheets in XRAM and enables real-time tinting/translucency effects at blitter speed.
- **VBlank-Latched Layer Base Address (Tear-Free Double Buffering):**
  - Automatically latching Layer 0/1 `base` and `scroll` register updates at VBlank lets games queue a page flip as soon as the frame finishes rendering — without busy-waiting for raster line 251 or splitting flip logic into a separate VBlank IRQ.
- **Extra Hardware Scroll Layer / Larger Tile Sizes (or XRAM-Backed Tilemaps):**
  - Right now, 2–3 scrolling parallax background layers with 24×28 tiles must all be blitted every frame into Layer 0 (~150–250 tile blits/frame).
  - Adding a third layer (or allowing Layer 0/1 tilemaps to fetch tiles directly from XRAM with color-0 transparency and `16×16` tiles) would eliminate the majority of per-frame blitter traffic and make 60 FPS effortless.

### 3. Developer Ergonomics & Diagnostics
- **Blitter Profiling & Fault Registers:**
  - A read-only `DMA_LAST_ADDR` (last descriptor address fetched by `VICX_DMA_LIST`), a `DMA_COUNT` / busy-cycle counter per frame, and a sticky fault bit (e.g., invalid op or out-of-range length) would make performance tuning and debugging hardware races vastly faster.
- **Clarified Port 0 Readback Semantics in Docs:**
  - Documenting explicitly whether `VICX_P0_DATA` (`$D04F`) is live-read or prefetched on `ADDRL/M/H` write (especially with `STEP_0`), and whether Port 0 reads are coherent with an active blitter, would save developers hours of trial-and-error.
