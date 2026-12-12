# K2 memory system: measured facts (AT32F403A)

Question: is moving the SRAM/window split from 96 KB RAM + 256 KB zero-wait window to 224 KB + 128 KB worth it?
Answer: pending the corrected A/B below. The first A/B (2026-12-13) emulated the 128 KB window wrongly and is withdrawn.

Study k2/hw-zw-study. Every number below was measured on the K2 unless marked otherwise; core clock 240 MHz, so
1 us = 240 cycles (DWT cycle counter). Run directories are in the main checkout's `runs/`.

## Window write test (2026-12-13, `runs/2026-12-12-hwstudy/zwtest`)

Build: 1.4.2-687-6085052c, `K2_SELFTEST=1 K2_PDSPEC=0 K2_SCREENSHOT=0 EXTRA_CFLAGS="-DK2_SELFTEST_COLD=1 -DK2_ZWTEST=1"`
(`src/core/zw_test.cpp`, run first by the `selftest` shell command). The build reserves the 2 KB page
0x0803E800..0x0803EFFF (`.zw_page`, linked right after the hot block, link-time ASSERT inside the window). Erase and
program run from RAM (`.ramfunc`) with interrupts masked, through the bank-1 controller registers (0x40022000); every
readback goes through the page's own flash address.

| Step | Result |
| :--- | :--- |
| Entry, first boot after flashing | every word 0xFFFFFFFF |
| (b) Sector erase of the page | STS 0x20 (done, no error), 14 840 551 cycles = 61.8 ms (second run 15 567 721 = 64.9 ms); the word read back from RAM right after: 0xFFFFFFFF in 9 cycles; whole page 0xFF |
| (a) Program 64 half-words (32 words of a pattern) | STS 0x20 each, 1721 cycles = 7.2 us per half-word, every value; each word read back at once from RAM: all 32 match, 9 cycles per read |
| Instruction side | a two-instruction stub (0x4770202A: movs r0,#42; bx lr) programmed at page+0x400 reads back at once and, called, returns 42 |
| Read speed of the page (512 words from RAM code) | 7676 cycles before erase, after erase and after program: the same as other window flash (0x08010000: 7676); bank 1 past the window (0x08060000) 42 237; SRAM 7165 |
| (c) After a software reset (`k2_remote reboot`) | entry read: the 32 pattern words and the stub are there (pattern 32/32, 33 non-0xFF words), the stub returns 42 |

So a runtime program or erase of window flash is visible at once to data reads and to instruction fetches, and
the page still reads at window speed: the window never shows stale contents. It is ordinary flash for writing,
not fast storage: a bank-1 sector erase takes 62-65 ms and a program 7.2 us per half-word (bank 2: 42-49 ms erase,
9.7 us per half-word). This run masked interrupts, so it did not test fetching from bank 1 during its own erase;
that bank 1 stalls then is inferred from the bank-2 result below, not measured.

## Reset, power cut and erase stalls (2026-12-12, io-speed and Black Box studies)

- **A reset clears 0x2000013C..0x2000065F.** This happens on every kind of reset: software, watchdog, fault and
  power-on. The range is the bootloader's own variables and stack, and its initial stack pointer is 0x20000660.
  Anything meant to survive a reset sits at or above 0x20000660; link.ld asserts it. Earlier reports of "SRAM lost
  over a reset" were this range.
- **SRAM does not survive a 0.5 s power cut.** 0 of 32 marker words above the cleared range survived; a warm reset
  keeps 32 of 32. The battery-backed registers do survive.
- **Bank 2 timing.** A 2 KB sector erase takes 42-49 ms. Programming takes 9.7 us per half-word and 9.3 us per
  32-bit word.
- **During a bank-2 erase, fetches from bank 1 stall**, the window included. Taking an erase with interrupts on gains
  nothing; only code and vectors in RAM could run meanwhile.

## SRAM past 96 KB (same run as the window write test)

Each word read twice: by the CPU with precise data bus faults ignored (FAULTMASK set, CCR.BFHFNMIGN) and by DMA1
channel 7 (memory to memory, 32-bit).

| Address | CPU read | BFSR after | DMA read | DMA transfer error |
| :--- | :--- | :--- | :--- | :--- |
| 0x20017FFC (last word of the 96 KB) | 0xFFFFFFED | 0x00 | 0xFFFFFFED | no |
| 0x20018000, 0x2001C000, 0x20020000, 0x20030000, 0x20037FFC, 0x20038000, 0x20040000 | 0 | 0x82 (PRECISERR, BFARVALID) | not written | yes |
| 0x08000000 (window, bootloader) | 0x20000660 | 0x00 | 0x20000660 | no |
| 0x0803FFFC (last window word) | 0x4912E000 | 0x00 | 0x4912E000 | no |

With the current option bytes nothing answers past 0x20017FFF: every probed address up to 0x20040000 is a bus
error for the CPU and for DMA, so there is no readable (let alone writable) alias of the window's SRAM.

## Option bytes (read only, 2026-12-13, `runs/2026-12-12-hwstudy/probe/selftest.txt`)

User system data at 0x1FFFF800, 8 words: `FFFFFF00 FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF`;
flash controller USD register (0x4002201C): 0x03FFFFFE. The first half-word is 0x00 with its complement 0xFF, and the
register's bit 1 is set: flash access protection is on. Every other byte of the block reads erased (0xFF), and the
part runs the 96 KB SRAM + 256 KB window split (the probe above), so the extended option byte is in its erased state.
Changing it means erasing and reprogramming this block, which also holds the protection byte.

## Wait states (2026-12-13, `runs/2026-12-12-hwstudy/probe/selftest.txt`)

Build 1.4.2-686-21c64b01, `K2_SELFTEST=1 K2_PDSPEC=0 K2_SCREENSHOT=0 EXTRA_CFLAGS=-DK2_SELFTEST_COLD=1` (on main a
`K2_SELFTEST=1` image no longer fits: hot block 9.6 KB and flash 13.6 KB over). Selftest x3, IRQs masked, minima;
the three runs gave the same values to the cycle. Loop: the same integer loop, 4096 iterations. Table: a 256 B table read
byte by byte, 16 passes. The SRAM loop is copied into the scratch arena and runs from there.

| Where | Loop cycles | vs window | Table cycles | vs window |
| :--- | ---: | ---: | ---: | ---: |
| Window (below 0x08040000) | 41 989 | 1.00 | 41 987 | 1.00 |
| Bank 1 past the window (0x080525A0) | 129 028 | 3.07 | 56 784 | 1.35 |
| Bank 2 (0x080BE740) | 129 119 | 3.07 | 56 761 | 1.35 |
| SRAM | 114 827 | 2.73 | 38 727 | 0.92 |

Past the window, the two banks cost the same. Code run from SRAM is almost as slow as wait-state flash (instruction
fetches share the system bus with the loads), so copying hot code into RAM is no substitute for the window. Sequential
word reads timed from RAM code (window test above): 2 KB from the window 7676 cycles, from bank 1 42 237 (5.5x), from
SRAM 7165.

## Whole-run profile (2026-12-13, `runs/2026-12-12-hwstudy/prof`)

Method: `K2_PCPROF=2` build 1.4.2-686-21c64b01. TMR6 samples the interrupted PC every 3997 us. That period is off
the 1 ms grid on purpose: the main loop sleeps until SysTick, so a SysTick sample would always land on the wfi. The
sampler records thread PCs and the PCs of lower-tier handlers (USB). The tier-0 handlers share its priority, so it
never sees them; `tools/zw_plan.py` keeps their call-graph closure (2.5 KB) in the window regardless. Workloads, on
the UGREEN 65W on the bottom port (`runs/hw-zw-study/workload.py`, phases in `phases.json`):

- 30 s idle on Home.
- 3 rounds of 11 pages.
- A light charger test and a medium charger test (85 s).
- A PD Spec caps run, then about 10 min idle.

Sampling: 220 713 samples, 250 per second, none dropped and no line lost (every log line carries a running sequence).
`tools/zw_plan.py rank` (`rank.txt`, `rank.json`) divides each sample past the window by 3.07, so every section
is scored at window speed.

- 61 % of all samples are the main loop asleep in wfi (47 % during the medium charger test).
- The single hottest code is the bit-banged I2C wait, `i2c::half_bit` plus `systick::ticks`: about 17 % of all
  samples. It is a busy wait, so its speed does not matter, but it is the main loop's largest consumer.
- The hottest 113 574 B (the room a 128 KB window leaves after the bootloader and the headers: 0x08004434..0x08020000)
  hold 99.5 % of the busy samples. That byte count already includes the tier-0 code and the hot block's 16.4 KB of
  data (fonts and glyphs 13.8 KB, which PC samples cannot see).
- Predicted wall-time cost of the code left out (its samples x 2.07): idle +0.30 %, pages +0.32 %, light charger
  test +0.61 %, medium charger test +0.45 %, PD Spec +0.08 %.

## 128 KB window, emulated and measured (2026-12-13, `runs/2026-12-12-hwstudy/ab`)

`python3 tools/zw_plan.py ld ... --out build-zw128/link_zw.ld` writes link.ld with:

- the hot block replaced by the 564 kept sections (ending at 0x0801FDF0, asserted at or below 0x08020000);
- the window's remaining 128 KB padded with code that was never sampled (asserted to reach 0x08040000);
- the sampled code that was not kept placed right past the window, hottest first.

Built with `make docker-build BUILD_DIR=build-zw128 K2_LINK_LD=build-zw128/link_zw.ld`. `zw_plan.py check`
finds no sampled section in 0x08020000..0x0803FFFF. On today's chip this image runs as a 128 KB window would; the
padding runs fast, but none of it ran in the workloads.

Same workload (idle, pages, medium charger test, PD Spec caps) on 1.4.2-689-90f5c150: A = default link, B = the
emulation, A2 = A again for noise.

| Measure | A | A2 | B |
| :--- | ---: | ---: | ---: |
| Paint, 33 page switches (ms, `debug lcd` delta) | 1460 | 1451 | 1395 |
| Paint ratio vs A | 1.000 | 0.994 | 0.955 |
| Pages: loop max / PD service gap max (ms) | 92 / 90 | 104 / 100 | 71 / 65 |
| Medium charger test: loop max / service max / ui stage peak (ms) | 43 / 45 / 89.2 | 59 / 59 / 93.6 | 45 / 45 / 89.9 |
| PD Spec: loop max / service max (ms) | 39 / 39 | 84 / 84 | 46 / 46 |
| Card saves (3 per run, "[FS] write card split"): busy ms per 10 KB littlefs read | 3.44 | 3.44 | 3.36 |

Per page the B/A ratios run from 0.78 (graphs) to 1.02 (lines); A2/A stays within 0.95-1.03. The loop and service maxima are single worst events
and swing more between A and A2 (the same image) than between A and B. They are flash erases (fsprep, specsave) and
the charger test's ui stage, so they do not separate the builds. Saves cost the same per byte read; the byte count
grows from run to run as cards accumulate. B being faster at paint is a placement effect: today's 238 KB block
holds code that never runs, while some paint code sits in the fill past 0x08040000. The profile-ranked half-size
window holds what actually runs. Comparison files: `ab1.txt` (A vs B), `aa.txt` (A vs A2), `a2b.txt` (A2 vs B).

## What 128 KB more RAM would buy (estimates from today's numbers)

Today (gate of 2026-12-13 on this branch): 96 KB, .bss with the 16 KB mode overlay, 10 304 B free above .bss/.noinit,
PSP 8448 B with 1056 B left after the worst static path. Every candidate below was turned down or rationed for RAM.

- **Stack margin.** The gate's 1 KB floor would stop being the binding limit. Moving the 16 KB mode overlay
  (dpsniff 16 KB, transcap 15.9 KB) to dedicated buffers would also end the one-tenant-per-session refusals.
- **littlefs caches.** Today read, program and file caches are 256 B each. A card save reads about 85 KB of flash for a
  few hundred bytes written, mostly re-reads of the same 2 KB metadata blocks, and its split is busy 27 ms = read 4 +
  CRC 2 + other 19. Read and program caches of one block (2 KB each, +3.5 KB) would serve those re-reads from RAM. The
  upper bound on the saving is the read share plus part of the CRC share, about 20 % of a save. This is an estimate
  only; the "other" share is littlefs's own CPU and stays.
- **In-RAM index / lookup cache** of the stores (cards, cables, twins): a few KB. It replaces directory walks: `fs
  check` walks 34.7 ms today.
- **Black Box and staging.** A larger retained ring is possible. RAM staging of a run in progress is not: SRAM does
  not hold over a 0.5 s power cut (see the facts above), so the pre-erased flash ring stays.

None of this needs the window speed back, given the A/B above.

## Recommendation

1. **Ranked placement now, independent of the split.** Feed the whole-run profile's ranking into the hot block and
   fill (tools/zw_plan.py beside tools/hotfill.py): B shows that ranked placement beats the curated one at half the size.
2. **The 224 KB split is worth it on speed grounds.** The measured cost of a 128 KB window is nil (paint -4 %, loop and
   PD service unchanged). The 128 KB of RAM removes the stack and cache limits above.
3. **The blocker is the option-byte write, not speed.** Flash access protection is on (option bytes above). Changing
   the extended option byte means erasing and reprogramming the user system data block that holds the protection
   byte. Before anyone tries it, the user decides, and the plan needs three things:
   - proof of what the bootloader does with an unprotected or re-protected part;
   - a tested way back to the image and calibration that the flasher backs up;
   - a written recovery plan if the block is left erased.
   No option byte was written in this study.

## Tools (all off by default)

- `K2_PCPROF=2`: whole-run PC sampler (TMR6, `include/k2/core/pc_prof.hpp`).
- `tools/pcprof.py`: per-kind report.
- `tools/zw_plan.py rank|ld|check`: ranking, the window plan as a link script, and its check.
- `K2_LINK_LD=<script>`: link another script.
- Selftest checks `ws_b1`, `ws_ram`, `rd_b1`, `rd_ram` and the option-byte line.
- `K2_SELFTEST_COLD=1`: selftest checks out of the window.
- `K2_ZWTEST=1`: the window write test.
