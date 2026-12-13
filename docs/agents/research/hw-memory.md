# K2 memory system: measured facts (AT32F403A)

Question: is moving the SRAM/window split from 96 KB RAM + 256 KB zero-wait window to 224 KB + 128 KB worth it?
Answer (measured 2026-12-13): the window size is not what limits speed today; placement is. A 128 KB window filled
from a whole-run profile painted 5 % faster than today's hand-curated 256 KB block, with equal PD timing and charger-test
verdicts. Force-keeping whole PD and FC modules in that 128 KB instead cost 9.5 %. The split itself still means an
option-byte rewrite on a part whose flash access protection is on. Recommendation and plan at the end.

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

## Why code from SRAM is slow (2026-12-13, `runs/2026-12-12-hwstudy/zwfetch/run1.txt`)

Build 1.4.2-693-8102c864 (the K2_ZWTEST lab build: `K2_SELFTEST=1 K2_PDSPEC=0 K2_SCREENSHOT=0`, cold selftest checks;
the hw-memory.md edit in the tree marked it dirty). Two position-independent loops, 4096 iterations, IRQs masked, best
of 3. alu: four 32-bit ALU ops + subs + bne, 20 bytes. ld: the same with two 32-bit loads in place of two ALU ops. Each
loop runs from the window, from bank 1 past the window, and from a copy in SRAM. ld reads from SRAM, the window,
bank 1 and bank 2.

| Code runs from | alu | ld from SRAM | ld from window | ld from bank 1 | ld from bank 2 |
| :--- | ---: | ---: | ---: | ---: | ---: |
| Window | 32 793 | 40 985 | 49 177 | 65 562 | 65 562 |
| Bank 1 | 102 428 | 102 428 | 118 812 | 143 388 | 143 388 |
| SRAM | 86 045 | 77 857 | 86 046 | 90 144 | 90 144 |

- The cost is the instruction fetch itself. The pure ALU loop from SRAM takes 21 cycles per iteration against 8 from
  the window, about 4 cycles per fetched 32-bit word. Loads from SRAM do not slow SRAM code further; the ld loop is even
  faster than alu there. Data contention on the system bus is therefore not the cause.
- From the window, each load from SRAM adds about 1 cycle, from the window 2 and from flash past the window 4. This
  matches the table reads above (SRAM 0.92, flash 1.35).
- **Code in SRAM only where it must run while flash is busy** (the flash program and erase helpers, 420 B in .data
  today). Moving hot code to SRAM would cost 2.6x.

## Code-region aliases (same run)

The code region was scanned with fault-proof reads: one per 1 MB block, plus an SRAM marker word looked up through every
64 KB base. Only 0x00000000..0x000FFFFF (the boot alias of flash: 0x0 reads 0x20000660, the same as 0x08000000),
0x08000000..0x080FFFFF and 0x08400000..0x1FFFFFFF answer. The marker shows through no base: SRAM has no alias in the
code region, so SRAM code always fetches over the system bus. A remap selected at reset by the boot pins was not
tested.

## Whole-run profile (2026-12-12, `runs/2026-12-12-hwstudy/prof`)

Method: a `K2_PCPROF=2` build, 1.4.2-686-21c64b01. TMR6 samples the interrupted PC every 3997 us. The period is off
the 1 ms grid on purpose: the main loop sleeps until SysTick, so a sample on SysTick would always land on the wfi.

- **What it sees.** Thread PCs and lower-tier handlers (USB). The tier-0 handlers share its priority, so it never sees
  them; `tools/zw_plan.py` keeps their call-graph closure (2.5 KB) regardless.
- **Workloads**, on the UGREEN 65W on the bottom port: idle on Home, 3 rounds of 11 pages, a light and a medium
  charger test, and PD Spec caps.
- **Phases.** Cut by wall time (`phases.json`); the PD Spec phase was then re-cut by its own [PDSPEC] start and end
  lines (`phases2.json`). The caps run lasted 3 s; the 597 s after it are labelled idle2.
- **Coverage.** 220 713 samples, 250 per second, none dropped and no line lost; every log line carries a running
  sequence.
- **Scoring.** `zw_plan.py rank` (`rank2.txt`) divides each sample taken past the window by 3.07, so every
  section is scored at window speed.

Findings:

- **Idle.** 61 % of all samples are the main loop in wfi; 47 % during the medium charger test.
- **I2C wait.** The bit-banged I2C wait (`i2c::half_bit` + `systick::ticks` + `reg::Pin` set/clear) is about 17 %
  of all samples, the largest consumer in the main loop.
- **Sampled code is 208 KB in 686 sections, and 113.5 KB of it runs past today's window.** Among it are the
  second-hottest code of the whole run, `reg::Pin::clear/set/write` (12 B each, 7 800 samples), `Remote::poll`,
  `mainloop::mark`, `k2_stack_free_bytes` and `fusb302::detail::reread`. At the same time, today's 238 KB hot
  block holds 143 KB that was never sampled.
- **A 128 KB plan.** The hottest 113.5 KB (what a 128 KB window leaves after the bootloader) hold 99.5 % of the busy
  samples. This includes the hot block's 16.4 KB of data (fonts 13.8 KB), which PC samples cannot see.

## A/B on the K2 (2026-12-13, `runs/2026-12-12-hwstudy/ab2`)

Builds from 1.4.2-692-44a72cd7, all at the same commit. `zw_plan.py ld` writes a link.ld variant, linked with
`make docker-build BUILD_DIR=... K2_LINK_LD=...`. In both B builds the window's back half (0x08020000..0x0803FFFF) is
padded with never-sampled code taken from past 0x08040000, and every sampled section left out sits right past the
window, so on today's chip the image runs as a 128 KB window would. `zw_plan.py check` finds no sampled section in
the padded zone.

- **A, A2:** the default link, run twice to measure noise.
- **B2:** the profile-ranked 113.5 KB only.
- **B3:** B2 with 87 KB force-kept by `--force`: every section of fusb302, pd_sink/engine, pd::Sink/Link/Limiter,
  fc::Engine, svooc_trig, ufcs, qc/afc/accp, dpsniff, pdtrace, the USB stack and the tier-0 drivers. The rest of the
  budget goes by profile.

Each build ran the same workload with the UGREEN 65W on the bottom port: 30 s idle on Home, 3 rounds of 11 pages, the
medium charger test, and the full PD Spec (`pd_spec.py run --families all --cable off`, about 10.5 min).

| Measure | A | A2 | B2 | B3 |
| :--- | ---: | ---: | ---: | ---: |
| Paint, 33 page switches (ms) | 1457 | 1466 | 1383 | 1596 |
| Idle: loop max / service max (ms) | 10 / 3 | 10 / 4 | 13 / 3 | 20 / 5 |
| Pages: loop max / service max (ms) | 97 / 92 | 106 / 104 | 78 / 71 | 175 / 166 |
| Charger test: loop max / service max / ui stage peak (ms) | 56 / 42 / 96 | 58 / 47 / 96 | 57 / 42 / 82 | 77 / 59 / 113 |
| Charger test: stages over 20 ms | 169 | 167 | 114 | 188 |
| Charger test verdicts (PD, PPS, QC2/3, UFCS, FCP, SCP, AFC) | all as A | same | same | same |
| PD Spec score / pass / fail | 147 / 41 / 13 | 138 / 43 / 11 | 133 / 43 / 11 | 147 / 43 / 11 |
| accept_time worst (ms) | 12.7 | 12.8 | 12.6 | 12.9 |
| ps_rdy_time / avs_ps_rdy worst (ms) | 289.8 / 41.1 | 289.5 / 38.5 | 289.3 / 39.7 | 289.0 / 38.3 |
| pps_keepalive (ms) | 13 635 | 13 635 | 13 636 | 13 635 |
| hr_safe0v / hr_recover / hr_caps (ms) | 180 / 780 / 140 | 180 / 780 / 140 | 180 / 780 / 120 | 180 / 780 / 140 |
| pps_ps_rdy worst (ms) | 279.3 | 118.8 | 120.7 | 276.5 |
| pps_step worst (V) | 0.120 | 0.897 | 0.896 | 0.600 |

- **PD Spec noise.** The rows that move between builds are the charger's PPS rows (pps_step, pps_ps_rdy,
  pps_rdy_early, pps_monotonic). They move as much between A and A2, the same image, so they are the charger, not the
  placement. The K2-side timing rows (accept, PS_RDY, Hard Reset, keep-alive) agree within 1 ms or one 20 ms sample.
- **B2, the 128 KB profile plan, is faster than today's 256 KB placement:** paint -5 %, pages loop peak -20 %, 32 % fewer
  charger-test stages over 20 ms. The cause is the profile above: today's block keeps cold code while hot code runs
  past the window.
- **B3 loses 9.5 % of paint and doubles the pages loop peak.** Force-keeping 87 KB of PD, FC and USB code by module
  pushes the paint code out of a 128 KB window. Its PD timing is no better than B2's, because the PD paths that run were
  already sampled and kept.

**Not covered by this A/B:** SVOOC trigger (no VOOC charger), EPR keep-alive and EPR AVS (the UGREEN has no EPR), PD
Stress (off in the default build), inline sniffing (dpsniff), and Black Box/QR Share. B2 demotes 47 KB of
latency-class code from today's hot block (`runs/hw-zw-study/latency.py`): fusb302 8.8 + 5.3 KB, fc::Engine 8.0 KB,
pd_sink 4.3 KB, dpsniff 3.4 KB, pd_engine 2.3 KB, ufcs 2.1 KB, tud_task 2.0 KB, pd::Sink/Limiter/Link 4.2 KB, pdtrace
1.5 KB. The parts of that code that ran in this workload were sampled and kept. The rest is rare paths, and their
deadlines need a check before any plan demotes them.

### Latency pins (code kept for a deadline, not for heat)

Any profile-driven plan, at 256 KB or 128 KB, must pin these by name (`zw_plan.py --force`). Sizes are from today's
build.

| Path | Deadline | Code | Bytes |
| :--- | :--- | :--- | ---: |
| PD RX/TX and FUSB302 alert, Hard Reset | GoodCRC is the FUSB302's own (auto-CRC); Request within about 25 ms of Source_Capabilities | the tier-0 closure (already kept) + the K2_HOT parts of fusb302, pd_sink and pd_engine, `pd::Sink` | 26 000 |
| SVOOC trigger | sub-millisecond bit timing | `svooc_trig` | 4 472 |
| UFCS, QC/AFC/FCP handshakes, the FC trigger | bit and byte timing on D+/D- | `ufcs`, `qc`, `afc`, `accp`, `fc::Engine`, fctrig's K2_HOT part | 10 600 |
| EPR keep-alive, PPS keep-alive | 0.5 s / 10 s windows (loose) | pd_sink keep-alive timers | in pd_sink |
| USB ISR | tier 4, no hard deadline | the K2_HOT part of usb, `dcd_`, `tu_fifo`, `tu_edpt` | 4 400 |
| Inline sniffing | per-message capture | dpsniff | 4 200 |

The pins regex (`runs/2026-12-12-hwstudy/prof/pins-regex.txt`) matches 49 916 B, against 87 KB for
B3's module-wide set: the unsampled non-K2_HOT code of fusb302, pdtrace, the I2C and ADC drivers and the rest of the
USB stack is left out. A 128 KB plan with these pins keeps 98.5 % of the busy samples (`prof/rank-pins.txt`). The
predicted cost against the all-window ideal is +0.4 to +1.5 % per workload, against +0.1 to +0.6 % for B2. This is
not measured; the prediction undershoots paint (it gave B3 +2 to +4 %, and B3 measured +15 % against B2), so a pinned
plan needs its own A/B.

## Recommendation and plan

1. **Profile-guided placement, now, at today's 256 KB window.** Generate the hot block and fill from a whole-run
   profile with `tools/zw_plan.py`, plus the latency pins above, instead of curating by hand. Today's block holds
   143 KB that was never sampled, while 113.5 KB of sampled code runs past the window. Expected gain: at least B2's
   (paint -5 %, pages loop peak -20 %, a third fewer charger-test stalls), because at 256 KB every sampled section (208 KB),
   the block's data (16.4 KB) and the pins fit with about 20 KB to spare. Bytes freed: none needed. Do this first. It needs a profile refresh per release
   (one `K2_PCPROF=2` run, about 15 min) and a link.ld generator step in place of the hand-kept `hotfill.py` list.
2. **Hot/cold splitting inside functions: not worth it now.**
   - GCC 14.2 (`arm-none-eabi` 14.2.rel1) with `-freorder-blocks-and-partition` and no profile split only 3
     sections; the hot block grew 1.2 KB and the image 4.2 KB. GCC also never partitions functions that carry an
     explicit section, which every `K2_HOT` function does.
   - AutoFDO (`-fauto-profile`) exists in GCC 14 and needs no compiler patch. It would need a converter from our PC
     samples to its gcov format (per source line, with inline stacks, from the DWARF in our `-g3` ELF); Google's
     create_gcov expects perf data with branch records, which we lack. It is untested with LTO on Cortex-M.
   - Upper bound on what splitting could move: of the 100 KB of kept code, 48 % of the 32-byte chunks got at least one
     sample. At 250 samples per second an unsampled chunk is not proof of cold code, so the real cold share is unknown
     and smaller than 52 KB.
   - gcov instrumentation (`-fprofile-generate`) cannot run on the K2. It needs a 64-bit counter per arc: the image
     has 26 963 conditional branches, so 215-320 KB of RAM for counters (96 KB exists), and it adds about 10 B of code
     per counter, about 300 KB more than the 18 KB of free flash.
3. **Data placement by the measured ratios** (load from SRAM 0.92, window 1.0, flash past the window 1.35, about 4
   extra cycles per load):
   - The fonts and glyph tables (13.8 KB) and `kCrcByte` (1 KB) stay in the window: every pixel of a paint and every
     littlefs byte reads them, and SRAM would save only 8 %.
   - No hot table belongs in SRAM at 96 KB.
   - Hot tables past the window go into the window by the same profile, as data heat (PC samples cannot see loads; the
     selftest `rd_` checks and the paint benchmark can).
4. **Code in RAM only where it must run while flash is busy:** today's two flash helpers (420 B). SRAM code costs 2.6x
   (above), so no hot code moves there.
5. **The 224 KB RAM split:** speed no longer argues against it, given B2 and the pins estimate. The blocker is the
   option-byte rewrite with access protection on (option bytes above). That decision is the user's and needs:
   - proof of what the bootloader does with an unprotected or re-protected part;
   - a tested way back to the image and calibration that the flasher backs up;
   - a recovery plan if the block is left erased.
   No option byte was written in this study.

GCC does not need patching for any of this.

## RAM audit (96 KB, default build 1.4.2-692)

| Region | Bytes | Notes |
| :--- | ---: | :--- |
| .data | 980 | small initialised state + the two flash helpers (420 B, must be RAM); no const table to move |
| mode overlay | 16 388 | dpsniff 16 384 / transcap 15 892 / net 4, one tenant at a time |
| .bss | 59 792 | |
| .noinit | 10 840 | pdtrace ring 10 360 (survives resets), battery checkpoint 352, rdcomeback 128 |
| stack guard | 128 | |
| PSP | 8 448 | static worst path 7 288 + nested ISR; 1 056 free after the worst path |
| MSP | 1 664 | |

Top 20 objects:

| Object | Bytes | Owner | Move or share? |
| :--- | ---: | :--- | :--- |
| `g_ui` page arena | 24 224 | ui | already shared by every page |
| `dpsniff::g_buf` | 16 384 | inline sniff | already in the mode overlay |
| `transcap::g_rec` | 15 892 | capture | already in the mode overlay |
| `pdtrace::g_nv` | 10 360 | Black Box ring, .noinit | could shrink; ring size is a user decision (Black Box web-only, 2026-12-12) |
| `fusb302::detail::g_st` | 4 512 | PD driver | always live |
| `usb::g_st` | 4 236 | USB stack | always live |
| `scratch::g_arena` | 3 432 | shared transient pool | is the share target |
| `report_card::hw::g_store` | 2 072 | card store | live during a test and its save; candidate for the scratch arena only if the arena grows, check the lease overlap first |
| `lcd::g_ping` | 2 048 | LCD DMA ping-pong | live during paints only; could share with the paint line buffers below (lifetime to verify) |
| `adc::g_dma` | 1 600 | ADC DMA ring | always live |
| `pd::diag::live::g_st` | 1 528 | PD diag page data | live with the page; candidate for the page arena (about -1.5 KB) |
| `fs::g_fs` | 1 436 | littlefs caches | always live |
| `power::g_st` | 1 072 | power averages | always live |
| `fctrig::g_engine` | 744 | FC trigger | live during FC tests only; candidate for the overlay or arena |
| `boottrace::g_st` | 712 | boot trace | read by the remote after boot; could move to the arena once reported |
| `emk_spoof::g_st` | 652 | e-marker spoof | live while spoofing |
| `fctrig::g_prober` | 544 | FC trigger | as `g_engine` |
| `held::g_held` | 528 | held readings | always live |
| `report_card::hw::ext` buffer | 505 | card text | transient; candidate for the scratch arena |
| `_vendord_itf` | 500 | WebUSB | always live |
| `g_line` / `g_fast_line` | 480 + 480 | paint lines | live during paints only |

The candidates add up to about 4-5 KB (diag live 1.5, the fctrig pair 1.3, boottrace 0.7, the ext buffer 0.5, part of
the ping buffer), each pending a lifetime check. The overlay and the page arena already take the large tenants. With
224 KB, none of this sharing is needed.

## What 128 KB more RAM would buy (estimates from today's numbers)

- **Stack margin.** The gate's 1 KB floor would stop being the binding limit. Moving the 16 KB mode overlay to
  dedicated buffers would end the one-tenant-per-session refusals.
- **littlefs caches.** Today the read, program and file caches are 256 B each. A card save reads about 85 KB of flash
  to write a few hundred bytes, mostly re-reading the same 2 KB metadata blocks. Its split is busy 27 ms = read 4 +
  CRC 2 + other 19. Caches of one block (+3.5 KB) would serve those re-reads from RAM. Upper bound on the saving: the
  read share plus part of the CRC share, about 20 % of a save. littlefs's own CPU time stays.
- **In-RAM index of the stores** (cards, cables, twins): a few KB. It replaces directory walks; `fs check` walks
  34.7 ms today.
- **Black Box.** A larger retained ring is possible. RAM staging of a run in progress is not: SRAM does not hold over a
  0.5 s power cut, so the pre-erased flash ring stays.

## Tools (all off by default)

- `K2_PCPROF=2`: whole-run PC sampler (TMR6, `include/k2/core/pc_prof.hpp`).
- `tools/pcprof.py`: per-kind report.
- `tools/zw_plan.py rank|ld|check`: ranking, the window plan as a link script, and its check. Use `--force` for the
  latency pins.
- `K2_LINK_LD=<script>`: link another script.
- Selftest checks `ws_b1`, `ws_ram`, `rd_b1`, `rd_ram` and the option-byte line.
- `K2_SELFTEST_COLD=1`: selftest checks out of the window.
- `K2_ZWTEST=1`: the window write test, the fetch split and the alias scan.

Withdrawn: a first 128 KB A/B (2026-12-13, `runs/2026-12-12-hwstudy/ab`) padded the window's back half with
unsampled code from today's hot block, so code it demoted kept running zero-wait. It is replaced by the A/B above.
