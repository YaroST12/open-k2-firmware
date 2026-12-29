# I/O speedups on the K2 (research, 2026-12-12)

Updated 2026-12-13: prose pass.

> **Status (2026-12-13):** A, the bench, C and F are merged (section 9); the staging store of section 10 shipped as the
> journal stage ring (ROADMAP). Sections 7 and 11 are plans: check ROADMAP before acting on them.

Branch `k2/io-speed`, base `713d3141` (code equal to the flashed `bd24e3a6`: `git diff bd24e3a6 713d3141` is ROADMAP only).
Host-only work: no K2 was touched. No product code changed; the host experiments run from
`docs/research/io-speedups.patch` (see "Reproduce").

Every number carries its source:

- **[cyc]** measured on the K2 with the core cycle counter (DWT; counts through masked interrupts, so it includes erases).
- **[ms]** measured on the K2 with the SysTick clock (`systick::millis` / `ticks`). **Blind to erases**: an erase runs with
  PRIMASK set, SysTick delivers at most one tick for the whole erase.
- **[host]** RAM-disk counts from the host tests (`tests/ramdisk.hpp`). Only counts are firm; its ms (35 ms an erase,
  0.2 ms a half-word) were a model; since 2026-12-12 it uses the measured flash rates (9.7 us a half-word, 45 ms an erase).
- **[code]** read from the tree or from `build/open_k2.elf` / `.map` of `bd24e3a6`.
- **[recalled]** from memory of the MCU documentation, which is not in the tree. Not a fact until the listed device check.

## 1. What the device numbers mean

| Figure (brief / ROADMAP) | Clock | What it includes |
|---|---|---|
| `[FS] write card 55-78 ms erases=1` | [ms] | programs + CPU; **not** the erase |
| `paint::meter` `fs_ms` (`debug lcd`) | [ms] (`systick::ticks` deltas in `src/drivers/fs_flash.cpp`) | the same: erase-blind |
| `[PDSPEC] save end: 9 passes, worst 58.8 ms` | [cyc] (stage meter) | the whole pass, erase included |
| `bbpersist` pass 80 ms, ring maintenance erase ~70 ms | [cyc] | one erase + the pass's other work |

**Superseded 2026-12-12** (cycle counter): an erase is 42-49 ms and a half-word program 9.7 us (a word program 9.3 us).
One card write (`[FS] write card 58 ms erases=1 bytes=1208`, now on the save clock that counts erases) is a 49 ms
erase, about 6 ms of programs and about 3 ms of everything else. The all-in figures below came from older firmware on
the erase-blind clock.

So one 2 KB erase is about **50-70 ms [cyc]** on this K2 (an upper bound: those passes hold other work too), not the
35 ms of the host model.

Everything else in a write is **about 100-250 us per programmed half-word, all-in** (program + driver + littlefs +
packstore CPU):

- `[FS] write ... bytes=` counts the bytes handed to littlefs's prog, blank half-words included (the driver skips those),
  and a whole (non-stepped) write logs its total time; a stepped write logs its slowest pass. Almost all of the 1044
  `[FS] write card` lines in the recorded logs predate the chunked save, so they are whole writes on the erase-blind clock.
- 1024 B cards take 46-93 ms [ms]: 90-180 us a half-word. The fastest line (1408 B in 23 ms, 33 us a half-word) is a
  floor, not a ceiling. `tests/ramdisk.hpp`'s calibration (2026-11-08: 7.5k half-words and 9 erases in 1.47-2.18 s)
  gives 120-290 us a half-word depending on how much of it was erase.
- So the host model's 0.2 ms a half-word is a fair **all-in** figure, and a 256 B data window (128 half-words) is about
  **13-26 ms**, not a few ms.

How that splits between the controller's own program time and CPU is unknown. The card writes do not scale with their
byte count (1408 B in 23-47 ms, 1024 B in 46-93 ms). That points at a large CPU share (littlefs lookups, the packstore
image rebuild and hash, the per-half-word driver path), but a long hardware program time would look the same.
Splitting a pass into erase / program / CPU on the cycle counter is measurement **M1**. The ranking below is
provisional until it is done.

## 2. Internal flash

### Layout [code]

| Range | What | Flash |
|---|---|---|
| 0x08000000-0x0803FFFF | bootloader, vectors, hot block (to 0x0803D6EC), start of the hot fill | bank 1, zero-wait window |
| 0x08040000-0x0807FFFF | rest of the hot fill (to 0x08054208), cold code | bank 1, wait states |
| 0x08080000-0x080C8100 | cold code (~288 KB), incl. littlefs, packstore, the card store, rodata | bank 2, wait states |
| 0x080CB000-0x080F7800 | littlefs volume, 89 blocks of 2 KB | bank 2 |
| 0x080F7800-0x080FF800 | debug ring, 16 sectors | bank 2 |
| 0x080FF800-0x08100000 | kept page | bank 2 |

- Wait-state cost [cyc] (a tight loop, so an upper bound for real code): the selftest canaries give `ws_slow`/`ws_fast` = 127.8k/41.1k cycles = **3.1x** for code and
  `rd_slow`/`rd_fast` = 1.3-1.6x for data reads. littlefs runs from wait-state flash: `lfs_dir_fetchmatch` 0x0808882C,
  `lfs_bd_read` 0x080B3704, `lfs_dir_compact` 0x080899A8; `lfs_crc` 0x0805BB74 (bank 1, wait states); its table is
  rodata in bank 2.
- [recalled] The zero-wait window is SRAM-backed (the part mirrors the first 256 KB of flash into SRAM at boot; the
  option byte that trades zero-wait size for SRAM exists). Bank 2 starts at 0x08080000 with its own register set at
  +0x40 (`src/drivers/flash.cpp` says it inferred this; it falls back to the bank 1 registers and remembers which
  worked). Check: `k2_remote.py store list` after any save this boot prints "flash bank 2" or "flash bank 1".
- Flash access settings: the firmware never writes the flash controller's register at offset 0x00 (`flash.cpp` touches
  0x04-0x14 only, `crm.cpp` / `startup.cpp` nothing), so it runs with reset defaults. [recalled, uncertain] on this family
  that register is a performance select register with a "boost" bit for the wait-state (non-zero-wait) area. If that is
  right, it speeds up every cold function, littlefs included. Check (M7) on a selftest image: set the bit at boot and
  compare `ws_slow` / `rd_slow` cycles.
- Erase and program times from the datasheet: I cannot recall them reliably; M1 and M3 measure them.
- SPIM (memory-mapped external SPI flash): not available. [recalled] its pin options are PA8, PB1, PA11/PA12, PB6/PB7,
  PB10/PB11; on this board those are the load PWM, a D-/D+ switch, USB, the LCD reset and backlight, and the FUSB302
  I2C (`include/k2/drivers/pins.hpp`), and no SPI flash part is known on the board.

### The driver today [code]

- `flash::store_erase`: one sector erase in `ram_store_op` (RAM, `.ramfunc`), **PRIMASK set for the whole erase**
  (50-70 ms [cyc]), then a blank check of 1024 half-words.
- `flash::store_program`: **one `ram_store_op` call per half-word**, each with its own busy wait, unlock, flag clear,
  program, wait, lock and PRIMASK toggle, plus `tries_for` and a read-back per half-word; `hick_on()` once per call.
  Blank half-words (0xFFFF) are skipped. littlefs then reads each programmed window back again (its validate in
  `lfs_bd_flush`), so a write is verified twice. Reads are cheap next to a ~30 us program, so neither is a cost worth
  chasing; the per-half-word unlock/lock is roughly 25 register accesses, about 2 us [estimate] on ~30 us.
- Half-word programming only. [recalled] the controller also takes 32-bit writes in program mode (word programming);
  if one word costs about what one half-word does, program time halves. Not verified: needs the debug hook of M3.

### Who stalls during an erase

PRIMASK for 50-70 ms has effects beyond the main loop:

- SysTick misses the erase: `millis()` falls 50-70 ms behind per erase, every [ms] figure loses it, and the load's
  hard timeout (`load::tick_hook` in SysTick, `src/drivers/load.cpp:64`) fires that much late.
- FUSB302 INT_N edges (EXTI) wait: PD Spec stamps messages on that edge, so an edge during an erase gets a late stamp.
- The USB interrupt waits (TinyUSB's own work is in the main loop anyway).

Where the code of each interrupt and of the main-loop services sits [code, call graph of the gate's
`tools/stack_depth.py` with its indirect-call rules, against `nm` of the ELF, every clone address checked]:

| Root | Functions reached | In bank 2 | Bank 1 wait-state |
|---|---|---|---|
| every tiered ISR (SysTick, TMR7, EXTI2, EXTI9_5, EXTI15_10, USB x3) | 1-15 each | **0** | 3 (SysTick: `Pin::mode`, `load::hw_off`, `load::tick_hook`) |
| `fusb302::service()` (the 1 ms PD service, main loop, `src/core/main_loop.cpp:364`) | 384 | **16**, all rare paths: `Identify::advance/step_*`, `emk_learn::classify`, `emk_spoof`, `emrec::vdo`, `raprobe`, the Mi auth SHA-256, `ringlog::crc16_words`, `hidd_init/deinit`, `cdcd_deinit` | 170 |
| `usb::service()` / `tud_task_ext` | 50 / 46 | 3 (`hidd_init`, `hidd_deinit`, `cdcd_deinit`: enumeration only) | 19 / 18 |
| `lcd::pump()` | 2000 (its idle hook reaches the UI) | 621 | 742 |

Limits: code only (rodata the ISRs or the service read, such as log format strings, is in bank 2 and not covered), and
unresolved indirect calls would be missed. So:

- **Interrupts could stay on during a bank-2 erase**: no ISR fetches from bank 2. [recalled] a fetch from the bank
  under erase stalls until the erase ends; a fetch from the other bank (or the SRAM-backed window) goes on. If the
  stall is part-wide instead, an ISR just waits, as it does today under PRIMASK.
- **The PD service could run during an erase** from a bank-1 wait loop (section 5, idea D), once the 16 functions are
  pinned below 0x08080000. `lcd::pump` cannot: it reaches the whole UI.

## 3. littlefs

### Config [code, `src/core/fs.cpp:94`, `include/k2/core/fs.hpp:27`]

block_size 2048 (one sector), read_size 2, prog_size 2, cache_size 256 (read, prog, file and flight caches: 4 x 256 B
.bss), lookahead 16 B (128 blocks, covers 89), block_cycles 500, inline_max 256, metadata_max default (= block),
compact_thresh default (0) except `Fs::compact()`.

### Where the time goes [host]

Packstore stepped-save workload (`tests/test_packstore.cpp` `test_stepped_matches_sync`, 129-block volume, aged by
writing and removing a 100-block file first so free blocks are dirty as on a used K2): 793 calls (one flash step each),
123 erases, 48.0k programmed half-words, 8.7 MB read by littlefs (**11 KB read, and CRC'd, per call** on average),
7 calls that compact a metadata pair (1 erase + up to 423 half-words: the worst call).

- Data passes are bounded by one erase or one 256 B window (`Fs::flight`). On the device: erase 50-70 ms [cyc],
  window ~4 ms of programs (128 x ~30 us) plus CPU.
- Compaction (about 1 call in 100) is the residual: one erase + the pair's live data.
- CPU: 11 KB per call through `lfs_dir_fetchmatch` and `lfs_crc` (nibble table, 2 lookups a byte), running from
  wait-state flash at up to 3.1x the zero-wait cost (the canary is a tight loop; real code may fare better). A guess of
  40-50 cycles a byte gives ~2 ms a call; M5 measures it. With the packstore's per-pass image rebuild and hash, CPU is
  the likely bulk of the 100-250 us a half-word (section 1).
- Inline files (256 B and under) live in their directory's metadata pair: a commit is a few hundred bytes of programs,
  12-17 ms on the device (ARCHITECTURE, the journal phase marker), and every so often a compaction (130-210 ms there).
  Records kept inline today include the charger journal's phase marker and the card store's seen record; packed
  files and anything over 256 B take a data block.

### Config sweep [host, same workload, aged volume; ms = host model]

| Variant | .bss | Calls | Erases | Half-words | Read | Compacting calls | Worst data call | Worst call |
|---|---|---|---|---|---|---|---|---|
| shipped | - | 793 | 123 | 47 998 | 8.71 MB | 7 | 35.0 | 119.6 |
| metadata_max 1024 | 0 | 793 | 128 | 48 112 | 6.33 MB | 10 (some with 2 erases) | 35.0 | 130.4 |
| metadata_max 512 | 0 | 793 | 143 | 48 438 | 6.33 MB | 18 (some with 2 erases) | 35.0 | 105.6 |
| cache_size 512 | +1024 | 622 | 123 | 47 998 | 8.56 MB | 38 calls over 50 ms | 51.2 | 145.2 |
| block_cycles -1 | 0 | 793 | 123 | 47 998 | 8.71 MB | 7 | 35.0 | 119.6 |

No knob wins: metadata_max cuts reads 27 % but adds erases and compactions (and breaks the "a compaction is one erase"
test checks); a 512 B cache makes every data pass longer and costs 1 KB of RAM; block_cycles 500 never fires in a
save-sized workload (it only spreads wear). The current config stays. Every variant mounts, reads and rewrites a volume
the shipped config formatted (host test `tests/exp_mountcompat.cpp` in the patch), so none would cost the user's cards.

### Pre-erase [host]

littlefs erases a block when it allocates it. If free blocks were erased earlier, at an idle moment, the in-save erase
could be skipped. Same workload, with `Fs::scrub_free_blocks` (exists today: erase every dirty free block) run before
every Nth save, and the RAM disk counting erases that hit an already blank block:

| Volume | Pre-erase | In-save erases | On a blank block (skippable) | Idle erases |
|---|---|---|---|---|
| 129 blocks, aged, store only | none | 123 | 26 | 0 |
| 129 blocks, aged, store only | before every save | 123 | **117 (95 %)** | 182 (100 of them the aging) |
| 89 blocks, 30-block filler, aged | none | 123 | 35 | 0 |
| 89 blocks, 30-block filler, aged | every save / every 16 saves | 123 | 117 (95 %) | 102 |
| 89 blocks, 45-block filler | every 4 saves | 123 | 116 (94 %) | 86 |
| 89 blocks, 70-block filler (near full; the store refuses some saves, so fewer calls) | every save / 16 / 64 | 68 | 65 / 60 / **45 (66 %)** | 52 / 47 / 32 |

littlefs's allocator walks forward through the free blocks, so a pool erased at idle lasts many saves; only a nearly
full volume with rare idle time drops toward two thirds. A charger-test end-of-run save writes several files back to
back with no idle pass between them: it draws on the pool erased before the run. What remains is the compaction erase
(the other block of a pair in use: not free, not pre-erasable). Wear stays one erase per allocation (it only moves to
idle time).

## 4. Other I/O

- **LCD SPI3** [code]: APB1 120 MHz, /4 = 30 MHz ships (user-checked 2026-11-12, paint -42 % against /8); /2 = 60 MHz is a
  lab switch (`lcd spi 2`, RAM only). [recalled] the panel's serial write cycle minimum is about 16 ns (~62 MHz), so
  60 MHz is in spec on paper with little margin; only the user's visual check decides (screenshots cannot show SPI
  glitches). Runs of 32+ px already go by DMA (DMA2, SPI3 TX).
- **DMA for flash reads**: no gain. Flash is memory-mapped; a DMA copy reads the same wait-state flash.
- **USB**: full-speed. HID is 64 B reports, request/response; CDC bulk is up to ~19 packets a frame. Screenshots
  already have `kShotViaCdcBulk`; the 2.4 s scratch-page shot is 240 one-row render replays, not transport (the
  `shot-busy` worker's subject). Other large remote reads (card export, `store read-log` in 48 B chunks) could take
  the bulk path for host wall time; that does not change device stalls.
- **FUSB302 I2C** [code]: bit-banged, timed to the chip's 1 MHz fast-mode-plus limits (~700 kHz in practice). No headroom.
  The service reads the interrupt register every ms while attached (~50 us, ~5 % of a pass) on purpose (the 1 ms
  fallback beside INT_N); not worth the risk.
- **INA226** [code]: bit-banged, push-pull, SDA read through the pin pull-up, 2 us half-bit (~200 kHz). A sample is two
  register reads, ~400 us [estimate], once per 20 ms slow-task pass: **~2 % of the loop**. 400 kHz would save ~1 %, with
  a rise-time risk on the pull-up read. Low.

## 5. Ranking

Axes: **stall** = worst single main-loop stall (the PD answer window is ~25 ms), **save** = total time of a save,
**loop** = steady-state share of the loop.

| # | Idea | Stall | Save | Loop | Risk | Cost |
|---|---|---|---|---|---|---|
| A | Time flash ops on the cycle counter (`fs_flash.cpp` `systick::ticks` -> `dpdm::cycles`; packstore `Cost.ms` likewise) | measures it right | - | - | very low | ~0 B |
| B | Pre-erase free blocks when idle, skip the erase of a block this boot's own erase blanked | data passes: erase (50-70 ms) -> one window (13-26 ms); 66-95 % of save erases gone | -erases x 50-70 ms | - | low-medium | ~12 B .bss bitmap, ~400 B text |
| C | Interrupts on while a bank-2 erase/program waits (PRIMASK only around the start) | none for the loop; ISRs, SysTick, load timeout and INT_N stamps stay on time | - | - | medium (RWW unverified) | ~0 B |
| D | Serve PD + USB from a bank-1 wait loop during an erase (like `delay_ms`: `fusb302::service` each ms, `usb::service`) | every erase, compaction included, stops stalling PD | - | - | high | pin 16+3 functions to bank 1; a reentrancy guard |
| E | Word (32-bit) programming | at most the program share of a window halves (M1 says how big that share is) | same | - | medium (feature unverified) | ~100 B text |
| F | CPU of a write: `lfs_crc` (+ table) into RAM or the zero-wait window, a byte table; the packstore per-pass image rebuild and hash; the flash boost bit if it exists (M7) | likely the largest non-erase term; M1 and M5 decide | same | - | low | 120 B RAM (nibble) or 1 KB (byte table) |
| G | One unlock per `store_program` call (program loop inside the RAM routine) | the driver's per-half-word share (M1) | same | - | low | ~0 B |
| H | LCD at /2 = 60 MHz | paint slices shorter | - | paint ~-35 % [estimate] | medium (signal integrity; the panel already has a hardware fault) | 0 |
| I | INA226 at ~400 kHz | - | - | ~-1 % | medium | 0 |
| J | Bulk (CDC) path for large remote reads | - | - | - | low | small |

C on the K2 (2026-12-12): no gain. With `irq both` the bench erase (bank 2) still lost 38-43 ms of SysTick.
`erase_us/1000 - lost_ms` is 2 on all ten runs against 1 masked: one interrupt entered and stalled until the erase
ended, then the re-pended tick. Fetches from bank 1, the zero-wait window included, stall while bank 2 erases, so D
(serve PD from a bank-1 loop) would stall the same way. Only code and vectors in RAM would run.

Order of work: **A** first (without it the device cannot show B-G), then **C** (smallest change, fixes the clock and
the load timeout), **B** (removes most erases from saves), then whichever of **F**, **G**, **E** M1 shows to hold the
non-erase time (F likely), **D** only if compaction stalls still matter after B. H is the user's visual call. I, J are
small.

Not pursued: littlefs cache, metadata_max, block_cycles changes (table above); DMA flash reads; SPIM; a faster FUSB302
bus; skipping the 1 ms interrupt-register read.

## 6. Device measurements (the coordinator runs them)

Every run starts with `python3 tools/k2_stream.py record --out runs/<name>/stream --kinds log,trace,run` (moves to the
background). Run only on a K2 that is free (`flock -n /tmp/k2-device.lock true`, no K2 tool process).

- **M0 bank** (read-only): after any save this boot, `python3 tools/k2_remote.py --json store list` -> `"bank": 2` confirms
  the bank-2 register set; 1 means every bank-2 store op goes through the bank 1 registers (C and D need a rethink); 0
  means no store op ran yet this boot.
- **M1 erase / program / CPU split**: needs idea A (no command shows it today). With A in:
  `python3 tools/k2_remote.py debug loop --reset`, one save (M2), then `python3 tools/k2_remote.py debug lcd` (fs_ms, now
  erase-inclusive) and `python3 tools/k2_remote.py debug loop` (worst stage, [cyc]), plus the `[FS] write` lines.
  Today's partial view: the difference between the stage worst [cyc] and `[FS] write` ms [ms] of one stepped erase pass is
  the erase.
- **M2 a save that erases** (ask first: it repacks the user's card and cable stores):
  `python3 tools/k2_remote.py fs scrub` (repack + erase dirty free blocks; refused during a test). Log
  `[FS] scrub: ok=1 erased=N`; `debug loop` before (`--reset`) and after. The scrub is one pass, so its worst stage [cyc]
  / N is only a loose upper bound on one erase.
- **M3 word programming**: needs a debug hook (none exists): on one blank debug-ring sector (the ring owner treats it as
  dirty afterwards and maintenance erases it), time 256 half-word programs and 128 word programs on the cycle counter,
  read back. Ask first: it writes and erases flash. Never the kept page 0x080FF800.
- **M4 interrupts during an erase (for C)**: needs the hook too: one blank-check-then-erase of a debug-ring sector with
  interrupts on; read `millis()` and cycles before and after. SysTick ticks equal to cycles / 240k means ISRs ran
  through the erase; USB staying enumerated across ten such erases (`python3 tools/k2_remote.py ping` in a loop) means no
  bank-1 stall. Ask first (erases).
- **M5 littlefs CPU** (read-only): `python3 tools/k2_remote.py debug loop --reset`, `python3 tools/k2_remote.py fs check`,
  `python3 tools/k2_remote.py debug loop`: the worst stage (whichever it is) is a full volume walk with no flash writes,
  i.e. fetch + CRC. `python3 tools/k2_remote.py memory` gives used blocks; with ~2 KB read per used metadata block it gives cycles a
  byte.
- **M6 LCD /2**: `python3 tools/k2sh.py -c 'lcd spi 2; lcd show'`, switch pages with `python3 tools/k2_remote.py page <name>`,
  then `python3 tools/k2_remote.py debug lcd` (paint totals) and the user looks at the panel; `python3 tools/k2sh.py -c 'lcd spi 4'`
  (or a reboot) restores.
- **M7 flash boost bit**: needs a selftest image with the bit set at boot (`K2_SELFTEST=1`, `make perf-check`): compare
  `ws_slow` / `rd_slow` cycles with and without. Read-only for the volume.

## 7. Would change (not done here)

1. **A**: `src/drivers/fs_flash.cpp` prog/erase timing and `packstore` save timing on the cycle counter. Tiny; not done
   because the host cannot show it.
2. **C**: `src/drivers/flash.cpp` `ram_store_op`: mask only the unlock/start writes, poll BSY from RAM with interrupts on,
   bank-2 addresses only (bank 1 keeps PRIMASK: the code runs there). Needs M0 and M4 first.
3. **B**: `Fs::pre_erase_step()` (one dirty free block a call; never while `in_flight()`; gated like the ring's
   `may_erase`) and an "erased this boot" bitmap in `FlashDevice` that `erase()` consults and `prog()` clears.
4. **E**: word path in `store_program` (half-word head and tail for odd offsets/lengths; littlefs prog_size stays 2, so no
   format change). After M3.
5. **F**: `LFS_CRC` hook (`third_party/littlefs/lfs_util.h:233`) to a RAM or zero-wait CRC; the flash boost bit if M7
   shows it. After M1 / M5.
6. **D**: bank-1 wait loop + a `.text.bank1` placement list in `link.ld` for the 16 service functions; a flash-busy flag
   that refuses any nested store op.

### Design points settled here (user away)

- Pre-erase scope: free blocks only (`lfs_fs_traverse` says free), never a metadata pair's spare block.
  **Reversed 2026-12-19 (`k2/lfs-opt-2`):** the stale half of each pair is pre-erased after the free pool (nothing reads it; the
  compaction's erase is the one left in a save, 54 ms of a 66 ms PD Spec save). See STORAGE.md "Pre-erase".
- An erase is skipped only for a block this boot's own completed erase blanked (RAM bitmap, cleared by any program to
  it), not for any block that merely reads blank: a torn erase can read 0xFF and still be marginal. A power cut empties
  the bitmap, so the next allocation erases as today.
- Pre-erase runs one block per main-loop pass under the ring maintenance's quiet rule, never with a stepped write open.
- C before D; D only if compaction stalls still matter after B.
- littlefs config unchanged.

## 8. Reproduce the host experiments

```sh
git apply docs/research/io-speedups.patch     # local only: K2_EXP_* hooks, RAM-disk blank-erase count
v=base; d=host-build/exp-$v; mkdir -p $d            # variants: -DK2_EXP_CACHE=512, -DK2_EXP_MDMAX=1024|512, -DK2_EXP_BC=-1
CXX="g++ -std=c++23 -O1 -w -Iinclude -Itests -Ithird_party/littlefs -DK2_PDSPEC=1 -DK2_TWIN=1"
CC="gcc -O2 -w -Iinclude -Ithird_party/littlefs -include k2/core/lfs_cfg.h"
$CC -c third_party/littlefs/lfs.c -o $d/lfs.o && $CC -c third_party/littlefs/lfs_util.c -o $d/lfs_util.o
for s in core/fs core/packstore core/strpack core/ringlog; do $CXX -c src/$s.cpp -o $d/$(basename $s).o; done
$CXX tests/test_packstore.cpp $d/fs.o $d/packstore.o $d/strpack.o $d/ringlog.o $d/lfs.o $d/lfs_util.o -o $d/tp
AGE=100 $d/tp | grep -E 'stepped saves|EXP'; AGE=100 PREERASE=1 $d/tp | grep EXP
BLOCKS=89 FILL=70 AGE=2 PREERASE=1 SCRUB_EVERY=64 $d/tp | grep EXP    # near-full volume, rare idle time
$CXX tests/exp_mountcompat.cpp $d/fs.o $d/strpack.o $d/ringlog.o $d/lfs.o $d/lfs_util.o -o $d/mc && $d/mc w $d/v.img && $d/mc r $d/v.img
# mount check: write the image with the base build, read it with a variant's mc (same -D flags as its fs.o)
git apply -R docs/research/io-speedups.patch
```

The bank table came from `tools/stack_depth.py`'s `Graph` over `build/cg` and `arm-none-eabi-nm -S` of
`build/open_k2.elf` (run in the `open-k2-builder` image), walking each root's direct and resolved indirect calls.

## 9. Built on `k2/io-speed` (A, the bench, C, F)

- **A**: store erase and program timed on the cycle counter (`flash::stats`), so the masked erases count.
  - What a masked erase hid from SysTick is counted (`lost_ms`) and the save clock adds it, so `[FS] write ... ms`
    includes the erases.
  - `millis()` itself is unchanged (a corrected clock could fire PD timers that the stalled loop never got to answer).
  - `debug lcd` gains `erases erase_ms erase_max_us prog_hw prog_ms prog_max_us irq_wait bank lost_ms` (appended; older
    tools ignore them). `fs_ms` runs on the cycle counter too.
- **Bench** (M3/M4; `debug flash` needs a K2_DIAG_CMDS=1 build, the shipping image does not have it): `k2_remote.py debug flash bench-half --confirm` programs 256 half-words into the first blank
  debug-ring sector, then erases it back through the ring; `bench-word --confirm` does the same with 128 32-bit words.
  The reply gives `prog_us`, `erase_us` (cycles), `lost_ms` (what SysTick missed in the erase) and `bad` (words that
  read back wrong). Never the littlefs volume or the kept page (`flash::bench_sector`, host-tested at its edges). Busy
  during a test, a port owner, an FC scan or UFCS probe, a sniff, a stepped write or a scratch lease; refused with no
  blank sector or the rings down. `debug flash reset` zeroes the A totals.
- **C**: `k2_remote.py debug flash irq off|erase|program|both`. Interrupts come back during the BSY wait of a bank-2
  erase / program issued through the bank-2 registers (`flash::wait_unmasked`, host-tested); unlock, start and lock stay
  masked. RAM only, off at boot.
  - A store op started while another runs is refused Busy. `ram_store_op` calls nothing (disassembly checked).
  - ISR reach on the ELF: no handler runs bank-2 code. Three read bank-2 constants: the USB handlers (`_usbd_driver`),
    the load's SysTick cut-off (`pins::load_pwm`) and the VOOC decoder's summary reset (a 152-byte constant copy).
  - `link.ld` pins the first two in the hot block, and the decoder now resets in place. The literal-pool scan then finds
    no bank-2 address in any handler.
- **F**: littlefs's CRC-32 (`LFS_CRC` in `lfs_cfg.h`) and the CRC-16 run-time path (`ringlog::crc16_run`, nibble table)
  live in the zero-wait block; the CRC-16 stays bitwise at compile time. Host test: check values and bitwise equality.

### Device steps (coordinator)

Start the stream recorder first; same setup as the 2026-12-12 m0-m5 measurements.

1. **M1**: `debug flash reset`, then let one save happen (save a card, or M2's scrub if the user agrees), then
   `k2_remote.py --json debug lcd`: `erase_ms / erases` is one erase, `prog_ms * 1000 / prog_hw` one half-word all-in,
   `fs_ms` minus both is littlefs CPU; `lost_ms` is the time SysTick missed. `[FS] write ... ms` now includes
   the erases.
2. **M3**: `debug flash bench-half --confirm` three times: `prog_us / 256` per half-word. Then, last, once:
   `debug flash bench-word --confirm`: `prog_us / 128` per word, `bad` must be 0, `flash` "ok". If the K2 reboots or
   reports program error, word programming is out (the sector stays dirty; the ring's maintenance erases it).
3. **M4**: first rerun the literal-pool scan on the flashed ELF (`python3 tools/isr_bank2_scan.py build/open_k2.elf`):
   it must print no hits, else skip the `irq` runs. `debug flash irq off`, `bench-half --confirm` x3: `lost_ms` close to `erase_us / 1000` (SysTick masked).
   `debug flash irq both`, `bench-half --confirm` x10 with `k2_remote.py ping` between: `lost_ms` 0 or 1 means
   interrupts ran through the erase; `erase_us` should stay in the off run's range, USB must stay up and `debug loop`
   show no new stall above the off run's. Then, still `irq both`, one natural save and `fs check`; then
   `debug flash irq off`.
4. **M5 again**: the same `debug loop --reset`, `fs check`, `debug loop` as before: worst stage vs 53.6 ms.
5. **M7 skipped**: setting the flash boost bit needs its register and bit from the reference manual; the tree has no
   public source for it and a wrong bit in the flash controller can stop fetches. Not worth it until A/F numbers say
   wait states still dominate.

## 10. Staging store for in-progress runs

The user asked about a fast "in the works" store: a temporary littlefs in the zero-wait window for in-progress charger-test and
PD Spec records, moved to the slow store when idle and kept across a reboot. Tags as in section 2: [code] read from the tree,
[measured] from a run or a host test, [recalled] chip knowledge with no source in the tree.

### What the zero-wait window is

- **Window layout** [code, gate on 1938726b]: 0x08000000-0x0803FFFF (256 KB).
  - 17,460 B: bootloader, vectors and the meta page.
  - 234,480 B: the curated hot block (0x08004434-0x0803D824).
  - 10,204 B: the zero-wait fill.
  - Another 82,660 B of ranked fill already runs past the window. The window is full only because the fill is told to
    fill it, but the fill is just 10 KB. Freeing more than that comes out of the hot block.
- **The window is SRAM-backed** [recalled, as the ROADMAP's parked SRAM item says]. At reset the part copies the first part
  of flash into SRAM that is not otherwise mapped. EOPB0 splits that SRAM:
  - Default: 96 KB RAM and a 256 KB window.
  - Other setting: 224 KB RAM and a 128 KB window.
  - That SRAM is not addressable as RAM. A store to 0x0800xxxx is a flash write: it needs the program bit and goes through
    the controller like any program.
- **A program inside the window does reach the CPU's view at once** [code + measured].
  - The DFU entry clears the marker at 0x08004010 (inside the window) and reads it back before it resets.
  - `dfu::enter_sequence` refuses the reset if the readback still shows the signature (`tests/test_flash.cpp`).
  - Hands-free `--auto-dfu` works on the K2, so the readback saw the programmed word.
  - An erase inside the window is never done by the firmware (the bootloader and the flasher do it), so whether the copy
    follows an erase is untested.
- **Write speed: no gain.** The window is bank-1 flash behind the same controller, so an erase still takes 50-70 ms and a
  half-word program costs 100-250 us all-in. It is worse than bank 2 in one way:
  - Every handler's code lives in bank 1, so a bank-1 op keeps the full PRIMASK. C (interrupts during the wait) does not
    apply.
  - Whether fetches from the SRAM copy keep going during a bank-1 erase is unknown; nothing relies on it today.
- **Survival:** written into the window, the data is flash and survives everything. As RAM it does not exist.
- **EOPB0 trade:**
  - The 224 KB setting gives 128 KB of RAM and halves the window, so about 120 KB of the hot block (Home paint, PD service)
    drops to wait states. Those fetches cost up to 3.1x (the `ws_slow` / `ws_fast` canary).
  - It also needs the option-byte tool the ROADMAP parks (FAP and user bytes preserved, owner present).
  - The RAM it gains is volatile (next part).
- **Cost of moving the fill out:** the fill (10 KB) is cold code that hot code calls, ranked statically. It was never
  measured on a K2 (`make perf-check` with the fill is still open, ROADMAP "Zero-wait window fill"). Its fetches would pay
  up to 3.1x. Each freed 2 KB sector costs 2 KB of that code.

### Which reboots matter and what survives them

| Reboot | .noinit SRAM | Backup registers | Flash |
|---|---|---|---|
| Warm (SYSRESETREQ, watchdog, fault) | lost below 0x20000660 (the bootloader zeroes it); kept above it (`sr=32` on a warm reboot of 4d012861) | survives | survives |
| Short VBUS dark of a self-powered K2 (handover, planned re-attach, charger reset) | **lost**: 0 of 32 after a 0.5 s dark, with the probe above the bootloader's range [measured, below] | survives [measured: power-on boots with `bp=N:1`] | survives |
| Unplug and wait | lost | lost | survives |

**The `sr=` probe is blind.** `g_probe` sits at the start of `.noinit` (0x200003C8-0x20000447 in 1.4.2).
The bootloader
runs before the app on every reset and zeroes 0x2000013C-0x2000065F, which covers the probe.
So every device boot on record
reads `sr=0`, whatever the reset: 664 `K2B1` lines in the recorded streams (525 software resets, 72 watchdog, 67 power-on), none
above 0. Two of them:

- Warm (2026-12-11 stream timeline): `fw=1.4.2-520-c3902301 ... rf=14000000 w=1 ... sr=0 bp=12:1`.
- Dark (CUKTECH 6 A run stream timeline): `fw=1.0.2-168-8090d079 ... vb=0 rf=C000000 w=0 ri=0 sr=0 bp=3:1`
  (power-on flag set, backup session kept: a short dark).

The 2026-11-11 figure "0 of 32 after a 1 s dark" (commit 7c035f66) was the same zeroing, not decay.

**Measured 2026-12-12** (1.4.2-658-4d012861, `.noinit` moved to 0x20012C70): a warm
reboot reads `sr=32`, so the probe works.
Then every cable was pulled for about 0.5 s and the PC cable put back.
The boot
read `rf=C000000 w=0 ... sr=0 bp=13:1`: a cold reset, all 32 SRAM words lost, and the backup-register session kept.
SRAM does not ride out even a short dark; the backup registers do.

The reboots an in-progress run must ride out are the second row: a self-powered K2 dies with VBUS. Only flash bridges it,
and the backup registers for a few bytes.



The backup registers are mostly taken:
- `session_store` holds DR22-DR37 and `boottrace_store` holds DR4-DR10, DR19, DR20 and DR38-DR42.
- DR1-DR3, DR11-DR18 and DR21 (12 half-words) are unclaimed in the app. Whether the bootloader uses them was not checked.
- How long they hold without VBUS past 1 s is unknown.

### What the journal costs today

From `tests/test_run_writes.cpp`: a 39-row FH22-shaped run on a counting RAM disk, with the measured rates of 45 ms per
erase and 9.7 us per half-word (flash only: the CPU around it is not in the model).

| Journal writer | Erases | Half-words | Model cost | Why |
|---|---|---|---|---|
| Arm (sections, header, meta) | 3 | 2,020 | 155 ms | at START, link at 5 V |
| Phase marker `ph.rec` (17, before each above-5 V request) | 1 | 1,445 | 59 ms | a small inline commit each, plus a compaction |
| Row verdicts (`/jr/<section>` rewrites) | 13 | 11,629 | 698 ms | metadata commits; the erases are mostly compactions of the journal's pairs (below) |
| Finish | 0 | 63 | 1 ms | |
| **Inside the run** | **17** | **15,157** | **0.91 s** | the Black Box adds 0 erases and 290 half-words |

The 3.6 s this table gave before 2026-12-12 came from the old 0.2 ms a half-word, about 20 times the measured program time.
The device does more than the model: the arm logged `[TEST] journal armed in 336 ms` (2026-12-12)
against 155 ms of flash, so about 180 ms of the arm is CPU (being split on the K2).

### Options

1. **littlefs in a freed part of the window.** Rejected.
   - It writes no faster (same cells, same controller).
   - Its erases must stay fully masked (bank 1).
   - The minimum is 2 metadata blocks plus data, about 8 KB, which is most of the fill.
   - littlefs copy-on-write keeps the same one-erase-per-verdict pattern.
   - Erase coherence of the SRAM copy is untested.
2. **RAM staging (`.noinit` above 0x20000660, or EOPB0 RAM).** Rejected: SRAM lost all 32 probe words over a 0.5 s dark
   (measured 2026-12-12, above), so it covers only the warm reset, which flash covers already.
3. **A pre-erased, append-only staging ring in bank 2. Recommended.**
   - **Layout:** two sectors (4 KB) on the existing `ringlog::Ring` code: kind byte, CRC per record, torn records
     skipped, power-cut tested in `test_ringlog`. Either carve them from the 16-sector debug ring, or use a record kind
     in the debug ring with a pin that keeps the Black Box maintenance off live records.
   - **During a run, each verdict appends one record:** run id, section, ordinal and the 18-byte row, about 24 B or 12
     half-words. That is about 0.1 ms of programs and no erase.
   - **Phase markers:** the 17 markers become 8-byte records the same way.
   - **Fold:** at a unit boundary or the run's end, on a quiet link (the journal pump's rule), fold the records into the
     `/jr` sections. B's pre-erase makes that fold a program only. The ring sectors are then erased while idle.
   - **Resume:** replay reads the header and sections as now, then the staging records newer than them for the same run id.
   - **Run size:** a 64-row Deep run needs about 1.5 KB, under one sector. START requires two blank sectors, and erases them
     during Baseline at 5 V otherwise.
   - **Effect on the 39-row run:**

     | | Erases | Half-words | Model cost |
     |---|---|---|---|
     | Inside the run, today | 17 | 15,157 | 0.91 s |
     | Inside the run, with the ring | 3 (the arm's) | about 2,700 | about 0.16 s |
     | The old row cost, moved to idle after the run | about 5 (one per section) | | |

   - **Cost:**
     - Code: about 1-2 KB of text (a new record kind, the replay merge and the fold).
     - RAM: a second `Ring` object is about 60 B for two sectors, so the shared-ring variant is preferred while .bss sits
       near the stack guard's 128 B step (section 9).
     - Format: a journal format bump. Old journals still load.
4. **Add-on: backup registers for the phase marker.** Optional, after a hold-up measurement.
   - The in-flight row index and phase fit in 2 of the 12 unclaimed half-words and write instantly.
   - They would replace the 17 `ph.rec` commits.
   - They survive the 1 s dark measured so far. Longer darks and the bootloader's use of DR1-DR3 are unknown.

Recommendation: option 3 with the shared debug ring, now that B is in, so the fold uses the pre-erased blocks. Option 2 is
out (SRAM is lost over a 0.5 s dark). PD Spec's stepped saves (`PdSpecSession::save_poll`) already save at the end. They
need the ring only if a mid-run PD Spec resume is wanted.

## 11. B: patch plan on main after io-common (5d7a7be3)

The experiment patch was refreshed onto the merged tree (`git apply --check` ok) and rerun there. With io-common's one
packstore engine and `Fs::pour`, the figures hold:

| Run | Erases | Hit a blank block |
|---|---|---|
| `AGE=100`, base | 123 | 26 |
| `AGE=100 PREERASE=1` | 123 | 117 (95 %) |
| `BLOCKS=89 FILL=70 AGE=2`, base | 68 | 13 |
| the same with `PREERASE=1 SCRUB_EVERY=64` | 68 | 45 (66 %) |

The worst single call stays the metadata compaction: 119.6 ms, and 85 ms near-full. It erases a metadata pair's other block,
which is never a free block, so B cannot take it.

### Changes

1. **`include/k2/core/fs.hpp`**
   - Add, next to `scrub_free_blocks` (line 136):
     - `Err pre_erase_step(std::uint32_t ahead)`: at most one erase per call.
     - `std::uint32_t pre_erased() const` and `std::uint32_t erases_skipped() const`.
   - New members beside `erases_` (line 170): `std::array<std::uint8_t, 16> blank_ K2_BSS_ZERO` (volumes up to 128
     blocks; a larger one gets no pre-erase) and `std::uint32_t skipped_ K2_BSS_INIT(0)`. That is 20 B of .bss; main gained
     slack from bb-review (-144 B) and io-common (-24 B).
   - Contract: a bit is set only by a completed erase this boot, and any program to that block clears it.
2. **`src/core/fs.cpp`**
   - `io_erase` (line 81): a block whose bit is set clears the bit, counts `skipped_` and returns 0 with no device erase.
     `erases_` keeps counting real erases only, so the `[FS] write ... erases=` cost and packstore's cost use stay true.
   - `io_prog` (line 76): clears the block's bit.
   - `mount` (108), `format` (129), `grow` (138) and `unmount` (213) clear the bitmap.
   - `scrub_free_blocks` (165) sets the bit of each block it erased.
   - `pre_erase_step(ahead)`:
     - Returns `NotReady` when the volume is not mounted, a file is `in_flight()`, or it has more than 128 blocks.
     - Runs `lfs_fs_mkconsistent` once per mount, as the scrub does.
     - Runs `lfs_fs_traverse` into a 16 B stack bitmap of used blocks. It traverses again on every call: no cached free
       set, so a block allocated since the last call can never be taken for free. The main loop is single-threaded, so
       nothing allocates between that traverse and the erase.
     - Walks the free blocks in allocator order, starting at `(lfs_.lookahead.start + lfs_.lookahead.next) % block_count`
       (littlefs v2.11.0, pinned). The first free block without its bit set, among the next `ahead` free ones, is erased
       through `dev_.erase`. Its bit is set and the call returns `Again`.
     - Returns `Ok` when all `ahead` are ready.
   - Reads that `lfs_t` field are pinned by a host test, so a littlefs upgrade that changes the allocator fails the test,
     not the device.
3. **`src/drivers/fs_flash.cpp` and `include/k2/drivers/fs_flash.hpp`**
   - Add `bool pre_erase_poll()` with `kPreEraseAhead = 32`. A 39-row run allocates 17 blocks, and a Deep run more.
   - It returns true when it erased, so that writer takes the pass.
   - It logs `[FS] pre-erase ready=N skipped=M` once each time the target is reached.
4. **`src/core/main_loop.cpp`** (lines 257-271)
   - Call it after `store_poll`, under `may_rest`: `const bool prep = may_rest && k2::fs::pre_erase_poll();`.
   - The battery, memstat and eekeep writers then get `may_rest && !prep`.
   - `may_erase` already keeps it out of any charger test, PD Stress run or port owner, and off a link with PD traffic in
     the last second.
   - Add a new `stage::Id::FsPrep` (`stage_meter.hpp:25`) mirrored in `tools/k2_remote.py` `STAGE_NAMES`, so a stall
     names it.
5. **Tests**
   - **`tests/test_fs.cpp`:**
     - Pre-erase K blocks, then write: the RamDisk sees no erase for those allocations, and `erases_skipped` is K.
     - A block programmed after its pre-erase is erased again on reuse.
     - A fresh `Fs` on the same disk (a reboot) erases as today.
     - `in_flight` gives `NotReady` with no erase.
     - Mutation check: random volumes filled to near full, `pre_erase_step` run to `Ok` with `ahead` equal to every free
       block, then every file reads back and `fs check` passes.
   - **`tests/test_run_writes.cpp`:** pre-erase before START, then assert the journal's in-run erases fall from 17 to the
     arm's 3 plus compactions.
   - **`tests/test_packstore.cpp`:** turn the `PREERASE` experiment into an assertion of at least 60 % blank-hit erases
     near full. Then the patch's experiment hooks can go.
6. **Wear:** an erase only moves earlier in time. A pre-erased block that a reboot finds unused gets erased once more at its
   allocation (the bitmap is RAM). With `ahead` 32 and one boot per hour, that is at most 32 extra erases an hour over
   about 57 free blocks.

### Costs and checks

- **Estimate:** text +0.7-1 KB, .bss +20 B. Each idle step is one traverse (a metadata walk, well under the 53.6 ms fs
  check) plus one 50-70 ms erase. It only runs on a quiet link.
- **Device check:**
  - `debug flash reset`, leave the K2 idle for about 30 s until `[FS] pre-erase ready=32` is logged.
  - Run a Medium charger test, then read `debug lcd` `erases`.
  - Expected: about 3 during the run against about 17 today, and `[FS] write ... erases=0` on the row saves.
  - **Host result (f803a8d8, `test_run_writes`): 13 against 17.** Four erases land on marked blocks (28 marks are left
    unused). Of the 13 left, 12 erase a block that was in the tree before the call: a metadata pair's other block,
    compacted. B cannot take those. One erases a free block freed during the run itself; no pre-erase runs during a test.
    The expectation above was wrong.
  - **Card saves are the case B covers.** One card write on the K2 (2026-12-12) is
    `[FS] write card 58 ms erases=1 bytes=1208`: a 49 ms erase, about 6 ms of programs (604 half-words at 9.7 us), and about
    3 ms of CPU. Its one erase is the new data block, which B pre-erases.
- **Staging ring:** with B in, folding the ring's records into `/jr` at idle (section 10, option 3) costs programs only.
