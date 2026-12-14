# VIC-X Follow-Up Findings: Hardware Counter Proof & Async DMA List vs. Frame IRQ Interaction

This is a follow-up to the earlier `VICX_DMA_BUSY ($D05A bit 7)` report with quantitative hardware measurements and a second, distinct real-hardware finding discovered during further testing on a Commodore 64 Ultimate (VIC-X v1 core, turbo `$D030 = $01`, `$D031 = $8F`).

---

## 1. Live Hardware Counter Proof of Premature `$D05A` Bit 7 Deassertion

To verify whether `$D05A` bit 7 (`VICX_DMA_BUSY`) was genuinely deasserting early (and whether Port 0 `$D04F` readback is coherent on real hardware), we instrumented our VRAM sentinel wait loop:

```c
void vicx_wait_vram_eq(uint8_t lo, uint8_t mid, uint8_t hi, uint8_t val)
{
    /* Wait for $D05A bit 7 == 0, then read VRAM(lo, mid, hi) via Port 0 ($D04C-$D04F)
     * with STEP_0. Increment diag_retries each time the byte does not yet match val.
     * Cap at 4,096 polls (~20 ms) and increment diag_timeouts if cap is reached. */
}
```

We used this sentinel in two places per batch:
1. After a Descriptor Slot 0 linear C64→VRAM upload (`(N + 2) * 32` bytes), polling the **very last byte** of the upload (a rotating non-zero sequence byte placed past the `$FF` terminator).
2. After launching `VICX_DMA_LIST` (`$D05A = $04`), polling a dedicated VRAM sentinel byte (`$1FFF0`) written by an appended 1-byte `VICX_DMA_FILL` descriptor at the end of the list.

### Measured Results on Real C64U Hardware

| Test Run | Sentinel Retries (`$D05A` bit 7 was `0`, but VRAM byte had not retired yet) | Timeouts (20 ms cap) | Port 0 Readback Coherency |
| :--- | :---: | :---: | :--- |
| Startup / Menu idle | **3** | **0** | 100% (`last_rd == last_req`) |
| ~4-min gameplay run (async `VICX_DMA_LIST`) | **39** | **0** | 100% (`last_rd == last_req`) |
| ~4-min gameplay run (sync IRQ-masked `VICX_DMA_LIST`) | **74** | **0** | 100% (`last_rd == last_req`) |

### Key Takeaways
- **Real-hardware-only:** Neither premature `$D05A` deassertion nor the visual glitches below reproduced in VIC-X VICE with turbo enabled; both occur only on real C64U hardware.
- **Direct confirmation:** `$D05A` bit 7 drops prematurely roughly **10–20 times per minute** under sustained 30 FPS blitting.
- **Port 0 readback works reliably:** With a ~20 ms cap, `timeouts` stayed strictly **`0`** across every run, proving that Port 0 (`$D04C-$D04F`) sees the retired writes promptly after the short transient window where `$D05A` bit 7 is already `0`.
- **Crash permanently resolved:** With VRAM list pre-fill (`$FF`) + last-byte upload sentinel + `VRAM_DMA_DONE` fill sentinel, the previous C64 RAM overwrite crash no longer occurs.

---

## 2. Second Finding: 60 Hz VIC-X Frame IRQ Colliding with Active Async `VICX_DMA_LIST`

Even after the VRAM sentinels reported **`timeouts = 0`** (proving zero premature-`$D05A` list overruns), video capture of real C64U hardware still showed a separate, repeatable visual glitch when running `VICX_DMA_LIST` asynchronously while the CPU continued working:

### Observed Behavior
- During normal 30 FPS gameplay (even in light scenes with ~65 descriptors, well below the 110-descriptor batch cap), an entire background layer (either the ground tile batch or the cloud tile batch) would suddenly **stop updating for ~1.5–1.6 seconds (30–50 consecutive frames)**, causing sprites/shots over that area to smear until the next update, while all other layers continued rendering cleanly.
- Frame-by-frame video inspection revealed the critical clue: **the freeze broke instantly on the exact frame the player altered CPU timing** (e.g., pressing Fire or destroying an enemy).

### What the ISR Touches
While `VICX_DMA_LIST` ran asynchronously in the background, `VICX_IRQ_EN ($D049)` was re-enabled to `$04` (60 Hz frame IRQ). Our 60 Hz ISR does **not** touch Port 0 (`$D04C-$D04F`), `$D05A`, or REU (`$DF00`). It performs only:
1. Read `VICX_IRQ_STAT ($D04A)` and write back `$04` to acknowledge the frame IRQ.
2. Increment a 16-bit frame counter in C64 RAM.
3. Tick dual-SID music playback (writes to `$D400-$D418` and `$D420-$D438`).

### Root Cause & Hardware Verification
- Because the 30 Hz game loop is phase-locked to VBlank, whenever the 60 Hz frame IRQ landed inside the async `VICX_DMA_LIST` execution window, it remained **phase-locked inside that exact DMA window for 30–50 consecutive frames** until a small change in per-frame CPU work shifted the DMA launch time out of the IRQ window.
- **Confirmed Fix on Real Hardware:** Switching `blit_flush()` to keep `VICX_IRQ_EN ($D049) = $00` masked across the **entire** `VICX_DMA_LIST` execution (from before the upload sentinel until `VRAM_DMA_DONE` retires in VRAM) and only restoring `$D049 = $04` afterward eliminated **100% of the layer freezes** across a full 4+ minute playthrough (including the exact scenes that had frozen on the previous two builds).

### Questions / Additional Suggestions for VIC-X
1. **Isolate `$D04A` IRQ acknowledge / C64 I/O cycles from active `VICX_DMA_LIST`:** Could a CPU read/write to `VICX_IRQ_STAT ($D04A)` (or a VIC-X/SID I/O register access during turbo mode) disturb an in-flight `VICX_DMA_LIST` state machine, address counter, or bus arbitration? Making `VICX_DMA_LIST` completely immune to concurrent `$D04A` IRQ handling and SID I/O would allow games to safely run async blitter lists alongside 60 Hz music IRQs.
2. **Document IRQ + Async DMA Constraints (if intentional):** If software is expected to keep `$D049 = $00` or avoid VIC-X register I/O while `VICX_DMA_LIST` is executing, calling that out explicitly in the VIC-X programmer's guide will save developers from subtle VBlank-phase-locked corruption bugs.
