# I/O speedups on the K2 (research, 2026-12-12)

Branch `k2/io-speed`, base `713d3141` (code equal to the flashed `bd24e3a6`: `git diff bd24e3a6 713d3141` is ROADMAP only).
Host-only work: no K2 was touched. No product code changed; the host experiments run from
`docs/agents/research/io-speedups.patch` (see "Reproduce").

Every number carries its source:

- **[cyc]** measured on the K2 with the core cycle counter (DWT; counts through masked interrupts, so it includes erases).
- **[ms]** measured on the K2 with the SysTick clock (`systick::millis` / `ticks`). **Blind to erases**: an erase runs with
  PRIMASK set, SysTick delivers at most one tick for the whole erase.
- **[host]** RAM-disk counts from the host tests (`tests/ramdisk.hpp`). Only counts are firm; its ms (35 ms an erase,
  0.2 ms a half-word) are a model, and two device figures already disagree with it (below).
- **[code]** read from the tree or from `build/open_k2.elf` / `.map` of `bd24e3a6`.
- **[recalled]** from memory of the MCU documentation, which is not in the tree. Not a fact until the listed device check.

## 1. What the device numbers mean

| Figure (brief / ROADMAP) | Clock | What it includes |
|---|---|---|
| `[FS] write card 55-78 ms erases=1` | [ms] | programs + CPU; **not** the erase |
| `paint::meter` `fs_ms` (`debug lcd`) | [ms] (`systick::ticks` deltas in `src/drivers/fs_flash.cpp`) | the same: erase-blind |
| `[PDSPEC] save end: 9 passes, worst 58.8 ms` | [cyc] (stage meter) | the whole pass, erase included |
| `bbpersist` pass 80 ms, ring maintenance erase ~70 ms | [cyc] | one erase + the pass's other work |

So one 2 KB erase is about **50-70 ms [cyc]** on this K2 (an upper bound: those passes hold other work too), not the
35 ms of the host model. Program time per half-word is at most about **33 us [ms]** (the fastest card write: 1408 B,
704 half-words, 23 ms, CPU included), against 200 us in the host model. The ms-clock card writes do not scale with
their byte count (1408 B in 23-47 ms, 1024 B in 46-93 ms, 1044 lines over `runs/`), so a large, variable part of them
is CPU, not flash. Splitting a pass into erase / program / CPU on the cycle counter is measurement **M1**, and it comes
before any ranking below is final.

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

- Wait-state cost [cyc]: the selftest canaries give `ws_slow`/`ws_fast` = 127.8k/41.1k cycles = **3.1x** for code and
  `rd_slow`/`rd_fast` = 1.3-1.6x for data reads. littlefs runs at the 3.1x rate: `lfs_dir_fetchmatch` 0x0808882C,
  `lfs_bd_read` 0x080B3704, `lfs_dir_compact` 0x080899A8; `lfs_crc` 0x0805BB74 (bank 1, wait states); its table is
  rodata in bank 2.
- [recalled] The zero-wait window is SRAM-backed (the part mirrors the first 256 KB of flash into SRAM at boot; the
  option byte that trades zero-wait size for SRAM exists). Bank 2 starts at 0x08080000 with its own register set at
  +0x40 (`src/drivers/flash.cpp` says it inferred this; it falls back to the bank 1 registers and remembers which
  worked). Check: `k2_remote.py store list` after any save this boot prints "flash bank 2" or "flash bank 1".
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
- CPU: 11 KB per call through `lfs_dir_fetchmatch` and `lfs_crc` (nibble table, 2 lookups a byte) at the 3.1x
  wait-state rate. A guess of 40-50 cycles a byte gives ~2 ms a call; M5 measures it.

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
save-sized workload (it only spreads wear). The current config stays. All of them mount an existing volume (none
changes the on-flash format), so none would cost the user's cards.

### Pre-erase [host]

littlefs erases a block when it allocates it. If free blocks were erased earlier, at an idle moment, the in-save erase
could be skipped. Same workload, with `Fs::scrub_free_blocks` (exists today: erase every dirty free block) run before
each save and the RAM disk counting erases that hit an already blank block:

| | In-save erases | Of them on a blank block (skippable) | Idle erases |
|---|---|---|---|
| aged volume, no pre-erase | 123 | 26 | 0 |
| aged volume, pre-erase before each save | 123 | **117 (95 %)** | 182 (100 of them the one-time aging) |

What remains is the compaction erase (the other block of a pair in use: not free, not pre-erasable). Wear stays one
erase per allocation (it only moves to idle time).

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
| B | Pre-erase free blocks when idle, skip the erase of a block this boot's own erase blanked | data passes: erase (50-70 ms) -> one window (~4 ms + CPU); 95 % of save erases gone | -erases x 50-70 ms | - | low-medium | ~12 B .bss bitmap, ~400 B text |
| C | Interrupts on while a bank-2 erase/program waits (PRIMASK only around the start) | none for the loop; ISRs, SysTick, load timeout and INT_N stamps stay on time | - | - | medium (RWW unverified) | ~0 B |
| D | Serve PD + USB from a bank-1 wait loop during an erase (like `delay_ms`: `fusb302::service` each ms, `usb::service`) | every erase, compaction included, stops stalling PD | - | - | high | pin 16+3 functions to bank 1; a reentrancy guard |
| E | Word (32-bit) programming | window and compaction programs ~halve | programs ~halve | - | medium (feature unverified) | ~100 B text |
| F | littlefs CPU: `lfs_crc` (+ table) into RAM or the zero-wait window; byte table | unknown until M5 | unknown | - | low | 120 B RAM (nibble) or 1 KB (byte table) |
| G | One unlock per `store_program` call (program loop inside the RAM routine) | ~5 % of programs [estimate] | ~5 % | - | low | ~0 B |
| H | LCD at /2 = 60 MHz | paint slices shorter | - | paint ~-35 % [estimate] | medium (signal integrity; the panel already has a hardware fault) | 0 |
| I | INA226 at ~400 kHz | - | - | ~-1 % | medium | 0 |
| J | Bulk (CDC) path for large remote reads | - | - | - | low | small |

Order of work: **A** first (without it the device cannot show B-E), then **C** (smallest change, fixes the clock and
the load timeout), **B** (removes nearly every erase from saves), **E** (after its trial), **F** (after M5), **D** only
if compaction stalls still matter after B. H is the user's visual call. G, I, J are small.

Not pursued: littlefs cache, metadata_max, block_cycles changes (table above); DMA flash reads; SPIM; a faster FUSB302
bus; skipping the 1 ms interrupt-register read.

## 6. Device measurements (the coordinator runs them)

Every run starts with `python3 tools/k2_stream.py record --out <main checkout>/runs/<date>-io/stream --kinds log,trace,run`
(moves to the background), and only on a K2 that is free (`flock -n /tmp/k2-device.lock true`, no K2 tool process).

- **M0 bank** (read-only): after any save this boot (or after M2), `python3 tools/k2_remote.py store list` -> "flash bank 2"
  confirms the bank-2 register set. "flash bank 1" means every bank-2 store op goes through the bank 1 registers, and C
  and D need a rethink.
- **M1 erase / program / CPU split**: needs idea A (no command shows it today). With A in:
  `python3 tools/k2_remote.py debug loop --reset`, one save (M2), then `python3 tools/k2_remote.py debug lcd` (fs_ms, now
  erase-inclusive) and `python3 tools/k2_remote.py debug loop` (worst stage, [cyc]), plus the `[FS] write` lines.
  Today's partial view: the difference between the stage worst [cyc] and `[FS] write` ms [ms] of one stepped erase pass is
  the erase.
- **M2 a save that erases** (rewrites stores with the same content; the coordinator's call):
  `python3 tools/k2_remote.py fs scrub` (repack + erase dirty free blocks; refused during a test). Log
  `[FS] scrub: ok=1 erased=N`; `debug loop` before (`--reset`) and after: worst stage [cyc] / N bounds one erase.
- **M3 word programming**: needs a debug hook (none exists): on one blank debug-ring sector (the ring owner treats it as
  dirty afterwards and maintenance erases it), time 256 half-word programs and 128 word programs on the cycle counter,
  read back. Ask first: it writes and erases flash. Never the kept page 0x080FF800.
- **M4 interrupts during an erase (for C)**: needs the hook too: one blank-check-then-erase of a debug-ring sector with
  interrupts on; read `millis()` and cycles before and after. SysTick ticks equal to cycles / 240k means ISRs ran
  through the erase; USB staying enumerated across ten such erases (`python3 tools/k2_remote.py ping` in a loop) means no
  bank-1 stall. Ask first (erases).
- **M5 littlefs CPU** (read-only): `python3 tools/k2_remote.py debug loop --reset`, `python3 tools/k2_remote.py fs check`,
  `python3 tools/k2_remote.py debug loop`: stage `remote` worst is a full volume walk with no flash writes, i.e. fetch +
  CRC. `python3 tools/k2_remote.py memory` gives used blocks; with ~2 KB read per used metadata block it gives cycles a
  byte.
- **M6 LCD /2**: `python3 tools/k2sh.py -c 'lcd spi 2; lcd show'`, switch pages with `python3 tools/k2_remote.py page <name>`,
  then `python3 tools/k2_remote.py debug lcd` (paint totals) and the user looks at the panel; `python3 tools/k2sh.py -c 'lcd spi 4'`
  (or a reboot) restores.

## 7. Would change (not done here)

1. **A**: `src/drivers/fs_flash.cpp` prog/erase timing and `packstore` save timing on the cycle counter. Tiny; not done
   because the host cannot show it.
2. **C**: `src/drivers/flash.cpp` `ram_store_op`: mask only the unlock/start writes, poll BSY from RAM with interrupts on,
   bank-2 addresses only (bank 1 keeps PRIMASK: the code runs there). Needs M0 and M4 first.
3. **B**: `Fs::pre_erase_step()` (one dirty free block a call; never while `in_flight()`; gated like the ring's
   `may_erase`) and an "erased this boot" bitmap in `FlashDevice` that `erase()` consults and `prog()` clears.
4. **E**: word path in `store_program` (half-word head and tail for odd offsets/lengths; littlefs prog_size stays 2, so no
   format change). After M3.
5. **F**: `LFS_CRC` hook (`third_party/littlefs/lfs_util.h:233`) to a RAM or zero-wait CRC. After M5.
6. **D**: bank-1 wait loop + a `.text.bank1` placement list in `link.ld` for the 16 service functions; a flash-busy flag
   that refuses any nested store op.

### Design points settled here (user away)

- Pre-erase scope: free blocks only (`lfs_fs_traverse` says free), never a metadata pair's spare block.
- An erase is skipped only for a block this boot's own completed erase blanked (RAM bitmap, cleared by any program to
  it), not for any block that merely reads blank: a torn erase can read 0xFF and still be marginal. A power cut empties
  the bitmap, so the next allocation erases as today.
- Pre-erase runs one block per main-loop pass under the ring maintenance's quiet rule, never with a stepped write open.
- C before D; D only if compaction stalls still matter after B.
- littlefs config unchanged.

## 8. Reproduce the host experiments

```sh
git apply docs/agents/research/io-speedups.patch     # local only: K2_EXP_* hooks, RAM-disk blank-erase count
v=base; d=host-build/exp-$v; mkdir -p $d            # variants: -DK2_EXP_CACHE=512, -DK2_EXP_MDMAX=1024|512, -DK2_EXP_BC=-1
CXX="g++ -std=c++23 -O1 -w -Iinclude -Itests -Ithird_party/littlefs -DK2_PDSPEC=1 -DK2_TWIN=1"
CC="gcc -O2 -w -Iinclude -Ithird_party/littlefs -include k2/core/lfs_cfg.h"
$CC -c third_party/littlefs/lfs.c -o $d/lfs.o && $CC -c third_party/littlefs/lfs_util.c -o $d/lfs_util.o
for s in core/fs core/packstore core/strpack; do $CXX -c src/$s.cpp -o $d/$(basename $s).o; done
$CXX tests/test_packstore.cpp $d/fs.o $d/packstore.o $d/strpack.o $d/lfs.o $d/lfs_util.o -o $d/tp
AGE=100 $d/tp | grep -E 'stepped saves|EXP'; AGE=100 PREERASE=1 $d/tp | grep EXP
git apply -R docs/agents/research/io-speedups.patch
```

The bank table came from `tools/stack_depth.py`'s `Graph` over `build/cg` and `arm-none-eabi-nm -S` of
`build/open_k2.elf` (run in the `open-k2-builder` image), walking each root's direct and resolved indirect calls.
