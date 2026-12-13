# Selftest (`selftest`)

Updated 2026-12-13: checks classed by the zero-wait profile (deadline, hot, cold, canary); fpu_sqrt removed, systick and buttons added.

On-device correctness check and DWT cycle benchmark: the PD and UFCS codecs and the request planner (deadline paths), the clock reads, power and ADC averaging, `mem*`, the TinyUSB FIFO, text rasterisation, fast-charge classification and the button debounce (hot paths), conversion math, formatting, filtering, blending, fills, the PD trace ring, packing and sweeps (cold paths), and flash placement. Each check has a class from the zero-wait profile that decides how the perf gate judges it ([Classes](#classes)).

- Implementation: [`include/k2/core/math_selftest.hpp`](../../include/k2/core/math_selftest.hpp), [`src/core/math_selftest.cpp`](../../src/core/math_selftest.cpp)
- Shell wiring: [`include/k2/core/shell.hpp`](../../include/k2/core/shell.hpp), [`src/core/shell.cpp`](../../src/core/shell.cpp), [`src/core/shell_hw.cpp`](../../src/core/shell_hw.cpp)
- Host tests: [`tests/test_math_selftest.cpp`](../../tests/test_math_selftest.cpp)
- **Build switch**: the selftest is linked only with `K2_SELFTEST=1` (Makefile, default 0). The shipping image takes no CDC word, so the perf gate reports SKIPPED on it. The host tests always compile it. See [The selftest image](#the-selftest-image) for what that image keeps, drops and how it is checked.

## Design

Every check calls the production function (not a copy), feeds it deterministic input laundered through `keep()`, validates the result against an independent reference or invariants, and hashes everything it saw into one FNV-1a sum.

- **Timing source**: CoreDebug `DEMCR.TRCENA` (`0xE000EDFC` bit 24) and DWT `CTRL.CYCCNTENA` (`0xE0001000` bit 0); `DWT->CYCCNT` (`0xE0001004`) is read around each check. On host builds (`!__arm__` or `__unix__`) `read_cycles()` returns `0`. Each check runs with IRQs masked (`primask`), so a cycle count is the check alone.
- **Constant-folding barriers**: `keep()` uses `asm volatile("" : "+r"(v) :: "memory")` (values up to 4 B) or a `volatile` copy, so every loop iteration runs at run time.
- **Golden sums**: a deterministic check passes only when its sum equals the golden in the `kCases` table. The goldens were harvested from the host build of the same source (the host test prints the report with `K2_SELFTEST_REPORT=1`), and `tests/test_math_selftest.cpp` asserts the same constants. A device FAIL (the report adds a `want=0x...` line) therefore means a real host/target difference. `tu_fifo` and `systick` exist only on the target; the `tu_fifo` golden is computed from the byte pattern.
- **Tolerance checks**: `one_euro` (float state may round differently) is judged by its final `vbus`/`current` ranges (host finals 5003 mV / 1997 mA, window +/-3); `systick` (device only) by invariants, since its values depend on the time: 256 `ticks()` and 256 `micros()` reads never step back and `ticks()` advances.
- **No hardware side effects**: nothing touches the LCD, SPI, I2C, USB or FUSB302, and no flash is written. Drawing goes to a `PixelSink` over the scratch arena through `lcd::set_sink`, and `SinkGuard` puts the previous sink back when the check ends. The PD trace check works on a local ring, not the live black box. The arena checks (`text_aa`, `text_big`, `gfx_fill`, `mem_ops`, `pdtrace_ring`, `tu_fifo`) need the scratch arena free and the main-loop context. With the arena held they report FAIL instead of using it.
- **`zw=k/n`**: `k` of the `n` production functions the check names with `touch()` (the canaries: their own loop or table) sit below `0x08040000` (zero-wait flash). A check that names none reports its own body, where its inlined code runs (`1/1` or `0/1`). `k < n`: part of the path runs with flash wait states; see Known gaps. A member function is named with `touch_member()` (its address from the member pointer). A deadline check names the functions of its deadline path only (`ufcs_codec` runs `decode_caps` and `pick` without naming them: they run from the fast-charge engine, not under wire timing).

## Running on the K2

1. Set the K2 USB mode to **HID** or **WebUSB** in **Settings > USB Link**, so the CDC debug shell exists.
2. Disconnect non-essential power sources and loads as your A/B protocol requires, and check that no other CDC stream reader (`picocom`, `sniff stream`, etc.) holds the serial port.
3. Send `selftest` over the USB CDC serial port (e.g. `/dev/ttyACM0`), from the main loop context with no menu holding the scratch arena:

```text
selftest
```

### Example output format

```text
math selftest (arch=m4f opt=Os math_errno=off hot=1 fw=1.0.1-105-aaaa1111):
  [PASS] scale_div    sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] adc_calc     sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] power_calc   sum=0xXXXXXXXX  cyc=... zw=4/4
  [PASS] math_opt     sum=0xXXXXXXXX  cyc=... zw=1/5
  [PASS] readout_fmt  sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] one_euro     sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] blend565     sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] text_aa      sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] text_big     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] gfx_fill     sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] mem_ops      sum=0xXXXXXXXX  cyc=... zw=4/4
  [PASS] fmt_line     sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] pd_codec     sum=0xXXXXXXXX  cyc=... zw=3/4
  [PASS] pd_sink      sum=0xXXXXXXXX  cyc=... zw=5/6
  [PASS] pdtrace_ring sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] qr_encode    sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] lz_pack      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] sweep_sum    sum=0xXXXXXXXX  cyc=... zw=0/2
  [PASS] fc_classify  sum=0xXXXXXXXX  cyc=... zw=3/6
  [PASS] ufcs_codec   sum=0xXXXXXXXX  cyc=... zw=4/4
  [PASS] fc_proto     sum=0xXXXXXXXX  cyc=... zw=1/8
  [PASS] rd_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] rd_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] tu_fifo      sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] systick      sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] buttons      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ws_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ws_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] ws_b1        sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] ws_ram       sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] rd_b1        sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] rd_ram       sum=0xXXXXXXXX  cyc=... zw=0/1
PASS 32/32 checks, total_cyc=...
```

The `zw` values above are what the 2026-12-13 placement is expected to give (from the selftest image's symbol table), not device readings. The header prints:

- `arch` (`m4f` / `host`);
- the TU optimization macro (`Os` / `O2+` / `O0`);
- `math_errno` (`off` when compiled with `-fno-math-errno`, `on` otherwise);
- `hot` (`1` when the hot block is linked in, `0` for a `K2_HOT_BLOCK=0` image);
- `fw` (the firmware version of the running image; the shell has no version command, so the perf gate and the bench tools identify the build from this field).

A check the build cannot run prints `  [SKIP] name` (for example `math_opt` on a tree older than `math_opt.hpp`), and the summary reads `PASS 18/18 checks (1 skipped), total_cyc=...`.

## The selftest image

`make docker-build K2_SELFTEST=1` builds it in `build-selftest/` from the shipping image of the same tree in `build/` (run `make docker-build` first: the link refuses a missing or other-version `build/`). `make gate` and `make gate-quick` build and check it on every run (step "K2_SELFTEST=1 variant"), so it cannot stop linking unnoticed again.

- **What it measures**: the shipping code where the shipping image puts it. `tools/zw_place.py --match` (Makefile `K2_ZW_REF`, default `build`) fills the zero-wait window with the functions that start in `build/`'s window, in `build/`'s order, puts the one that crosses `0x08040000` at its `build/` address, and pads the rest of the window, so nothing else enters it. The padding first takes the out-of-line copies of `K2_HOT` code that the shipping image inlines and the checks reach (the selftest forces the copies), as many as fit, the ones most checks reach first. `link.ld` asserts that this set ends inside the window. The gate then compares both images: every function out of line in both must sit on the same side of `0x08040000` in both (start and end); its line also counts the ones the checks reach (the call-graph closure of the `check_*` functions). The hot block is the same list of pins plus the two canaries (128 B).
- **Why the copy is needed**: the selftest's extra callers change GCC's inlining and cloning, so code before the window end shrinks or grows by a few hundred bytes (2026-12-13: pins -222 B, ranked fill -538 B). The window end falls inside unlisted `K2_HOT` code, so with the hot list alone `fmt::vformat`, `pd::cable_limits` and `power::sample_now` ran zero-wait in the selftest image and not in the shipping one.
- **What it leaves out**: Device twins (`K2_TWIN=0`, 38 KB; the Makefile refuses `K2_TWIN=1` with `K2_SELFTEST=1`) and every CDC shell word but `selftest` (the parser and its words, about 14 KB; `K2_LAB=1` still builds the whole shell). The checks measure neither. The stored `/twin` library stays (by code reading: `K2_TWIN` gates the page, remote, shell and store calls; the file system's mount migration and scrub, `src/drivers/fs_flash.cpp`, handle the twin store in every build). Compare `k2_remote twin list` before and after the round trip.
- **Check bodies**: a deadline or hot check's body sits in a `.text.selftest_body.<rank>_<name>` section (`K2_ST_BODY` in `math_selftest.cpp`), not `K2_HOT`: as `K2_HOT` code the bodies joined the fill's catch-all and pushed shipping code past the window. `zw_place.py --match` puts them in the window slack after the `K2_HOT` copies, in rank order, skipping one that does not fit for a smaller one after it. Rank: `fnv_step` (the hash helper most loops call), the deadline checks (`pd_sink`, `pd_codec`, `ufcs_codec`), then the hot checks by profile share (`systick`, `power_calc`, `mem_ops`, `adc_calc`, `tu_fifo`, `fc_classify`, `text_aa`, `text_big`, `buttons`, `qr_encode`). A cold check's body (`K2_ST_COLD`, `.text.selftest_cold.<name>`) never takes the slack; a canary keeps its own probe section. 2026-12-13: the slack is about 1756 B; `fnv_step`, `pd_sink` (1158 B), `systick`, `adc_calc` and `text_big` fit (32 B left); `pd_codec` (1296 B) and `ufcs_codec` (672 B) do not fit beside `pd_sink`, so they and the other hot bodies run with wait states: their cycles carry a fixed harness share, and a regression in the measured code shows smaller in percent. The gate's selftest step lists the deadline and hot bodies past the window. `tests/test_gate.py` checks that every check's class and body section agree. The link iterates (at most three links) until the placement is stable, so a fresh build and an incremental one place the same bodies. `K2_SELFTEST_COLD=0` in `EXTRA_CFLAGS` makes them `K2_HOT` for studies.
- **Study builds** that change the window themselves (`K2_ZWTEST=1`, a `K2_LINK_LD` script) pass `K2_ZW_REF=` to use the hot list instead.
- **Size, 2026-12-13** (main 744ec346): shipping text 787608 B, 26784 B free; selftest image text 770732 B, 43660 B free (the gate's "image free"); 7 `K2_HOT` copies in the window slack, 1768 B of padding left. After the class re-rank (`k2/selftest-realign`, from 07f042ee): selftest image text 771836 B, 42556 B free (-128 B against 07f042ee's 771964 B: fpu_sqrt out, systick and buttons in); shipping image unchanged.

## Classes

Each check has a class in `tools/perf_baseline.json` (`classes`, set by hand, kept by `make perf-baseline`). The class comes from the zero-wait profile (`tools/zw_hot.txt`, a `K2_PCPROF=2` profile of 2026-12-12; `P` = pinned, `H` = sampled): the functions a check measures (its `touch()` list, plus the production functions it demonstrably runs), their status in the list, and their summed heat as a share of the list's total heat (65151). The share is taken from the call-graph closure of each check minus the harness's own set (the closure of the `ws_ram` canary: the log and USB fail paths) and the LCD stream path the RAM sink never reaches.

- **deadline**: measures code pinned for its timing (PD message handling, request planning, UFCS framing). Cycles within 1 % or 25 cycles (the larger); `zw` must be `n/n`.
- **hot**: measures sampled code with a real share (at least 0.1 %), or code pinned for speed (QR, pinned in b38f0e30 from the io profile). Cycles within 2 % or 50 cycles; `zw` must not drop below the baseline.
- **cold**: no real share. Cycles and `zw` are printed as info and never fail; a change past 2x either way prints a notice.
- **canary** (`ws_*`, `rd_*`): the flash-timing probes, judged as hot.

Every class still fails on a `[FAIL]` row, a `SKIP`, a missing row or an unfinished run: cold code must stay correct. A check without a class is judged as hot, with a notice. The 0.1 % line falls in a gap of the data: the lowest hot check (`buttons`, 0.12 %) runs a function with 76 samples, the highest cold one (`one_euro`, 0.02 %) one with 13; between them only incidental `strlen` samples (`scale_div` 0.08 %, `fmt_line` 0.07 %).

| Check | Class | Measured functions (named with `touch()`, or run) | Profile | Share |
|---|---|---|---|---|
| `pd_sink` | deadline | `plan_request` P; `decode_pdo`, `decode_rdo` P (run); `lookup_held` (K2_HOT, not listed, past the window); `rdo_fixed`/`rdo_pps`/`rdo_avs`/`make_skedb` inlined in shipping (copies in the slack) | 3 P | 0.06 % |
| `pd_codec` | deadline | `decode_pdo`, `decode_rdo` P; `decode_source_caps` inlined in shipping (copy in the slack); `parse_vdm` (K2_HOT, called from `pd::Engine::on_message`, not listed, past the window) | 2 P | 0.06 % |
| `ufcs_codec` | deadline | `frame_crc`, `encode_control`, `encode_data`, `decode` P; `decode_caps`, `pick` run, not named (fast-charge engine, not listed) | 4 P | 0.00 % |
| `systick` | hot | `systick::ticks` H 6850, `systick::micros` H 231 | 2 H | 10.87 % |
| `power_calc` | hot | `power::Average::mean` H 4310, `raw_to_mv` H 132, `raw_to_ma` H 42, `mw` H 30 | 4 H | 6.93 % |
| `mem_ops` | hot | `memset` H 440, `memcpy` H 133, `strlen` H 41, `memmove` H 26 | 4 H | 0.98 % |
| `adc_calc` | hot | `adc::average_sweeps` H 580, `make_reading` H 15 | 2 H | 0.91 % |
| `tu_fifo` | hot | `tu_fifo_read_n_access_mode` H 208, `tu_fifo_write_n_access_mode` H 4 | 2 H | 0.33 % |
| `fc_classify` | hot | `equal_pair_moving` H 89, `bucket` H 76, `classify` H 12; `handshake_pattern`, `dcp_check_*` not listed | 3 H | 0.27 % |
| `text_aa` | hot | `gfx_text`, `gfx_text_rot` H; run: `render_rows_fast` 57, `render_row_span` 32, `next_codepoint` 8, `text_width` 5, `blend565` 4, glyph lookup 3 | 9 H | 0.18 % |
| `text_big` | hot | `gfx_text` H; the same render path | 8 H | 0.18 % |
| `buttons` | hot | `ButtonDetector::update` H 76 | 1 H | 0.12 % |
| `qr_encode` | hot | `qr::encode_placed` and the vendored generator P (pinned for speed, b38f0e30; this profile did not open the share page) | 14 P | 0.00 % |
| `one_euro` | cold | `smoothing::OneEuro::update` H 13 | 1 H | 0.02 % |
| `scale_div` | cold | `readout::power_half` (inlined in shipping); `readout` helpers H 6 | 2 H | 0.01 % |
| `readout_fmt` | cold | `readout::fmt3` (inlined in shipping); `readout` helpers H 6 | 2 H | 0.01 % |
| `blend565` | cold | `make_blend_lut` (inlined), `blend565` H 4 | 1 H | 0.01 % |
| `gfx_fill` | cold | `gfx_fill` H 2, `kit::fill_except` H 1, `lcd::fill_rect` H 2 | 3 H | 0.01 % |
| `math_opt` | cold | `math::div_i64_to_i32` H 2; the other four not listed | 1 H | 0.00 % |
| `fmt_line` | cold | `fmt::format`, `fmt::vformat` not listed | none | 0.00 % |
| `pdtrace_ring` | cold | `pdtrace::Ring<1024>`, `Collapse<1024>`: selftest-only instances; the shipping `Ring<4096>` push is not listed | none | 0.00 % |
| `lz_pack` | cold | `lz::compress` not listed | none | 0.00 % |
| `sweep_sum` | cold | `ctsweep::summarize`, `format_summary` not listed | none | 0.00 % |
| `fc_proto` | cold | `qc::qc2_levels` P (heat 0; the gate's hot block guards its place); `accp`, `afc`, `qc::pulses_for` not listed | 1 P | 0.00 % |
| `ws_*`, `rd_*` | canary | their own loop or table | - | - |

`fc_proto` is classed by what dominates it: one of its eight functions is pinned, and that pin's place is already asserted by the gate's hot block. The cold checks stay because each covers code a user action reaches (readouts, the share record, charger-test sweeps and protocol frames, the Black Box).

### Who guards what

- **The gate's `hot` step** (every build, no K2): the pins (`P` lines) sit in the hot block, which must end inside the window; it prints the fill and the share of the profile's heat the window keeps (info). This guards the shipping image's placement.
- **The gate's selftest step** (`gate`, `gate-quick`, no K2): the selftest image places every function out of line in both images on the same side of `0x08040000` as the shipping image (0 functions on another side), the crossing function at its shipping address; it lists the deadline and hot bodies that did not fit the slack. This guards that the selftest measures the shipping placement.
- **`make perf-check`** (on a K2 running the selftest image): `zw` and cycles per check, judged by class. It guards what the placement buys on the device: deadline paths fully zero-wait and steady, hot paths no slower and no less zero-wait; cold paths are reported, never judged.

### Coverage gaps

Profile entries no check measures, by heat (share of 65151), and every pin group:

| Entry | Heat (share) | Kind | Why not measured |
|---|---|---|---|
| `i2c` bit-bang (`half_bit` 28447, `scl_high_stretch` 3372, `write_byte` 1841, `read_byte` 919, `start`, `stop`, `read_once`, ...) | 34934 (53.6 %) | P | drives the I2C lines; its timing is the DWT delay, not the code |
| `reg::Pin` `clear`/`set`/`write`/`mode`/`pull_up` | 2591 (4.0 %) | H | GPIO writes |
| `mainloop::pass`, `mark`, `sample_buttons`, ... | 1684 (2.6 %) | H | the main loop itself |
| `fusb302::service`, `poll`, `detail::*` (`reread`, `sink`, `iq_running`, ...) | 2520 (3.9 %) | P and H | FUSB302 over I2C |
| `Remote::poll`, `shell_hw::poll`, `usb::poll`, `dbg_hw` | 1073 (1.6 %) | H | USB hardware |
| `result_layout` and `build_grid_row` (45 entries; largest `build_grid_row` 148, `legacy_row` 126, `range_row` 108, `next_fixed` 102, `fixed_chip` 82) | 926 (1.4 %) | H | pure; needs a charger-test result fixture (proposed below) |
| `k2_stack_free_bytes` | 419 (0.64 %) | H | reads the live stack; device only (proposed below) |
| `power::read` | 407 (0.62 %) | H | INA over I2C |
| `dpdm` (`play`, `wait_dm`, `set_dp`/`set_dm`, ...) | 626 (1.0 %) | P | D+/D- lines |
| `Ui::feed_chord`, `update_lit`, `tick`; `ChargerTestSession::input`, `poll` | 801 (1.2 %) | H | UI and session objects |
| `trace_stream` `next_body` 110, `seal_frame` 68 | 178 (0.27 %) | H | pure over a ring (proposed below) |
| `pd::Sink` (`tick`, `send_request`, `do_hard_reset`, `after_ps_rdy`, `queue`), `pd::Engine` (`on_message`, `apply_rdo`) | 168 (0.26 %) | P | the Sink state machine needs a live FUSB302 or a full fake wire |
| littlefs read path (`lfs_bd_read` 100, `lfs_dir_fetchmatch`, `lfs_dir_getslice`, ...) | 180 (0.28 %; 12 pins) | P (speed) and H | needs a mounted file system (proposed below) |
| `svooc_trig`, `fctrig` `HwEnv`/`HsHw`, `fc::Engine::keep_alive`, `Sink::queue_epr_control` | 102 (0.16 %) | P | timers and lines |
| `TMR7_GLOBAL_IRQHandler`, `EXTI15_10_IRQHandler` | 0 | P | interrupt handlers |

Proposed, not added (larger than a check body): `result_rows` (the `result_layout` builders over a fixed charger-test result, 1.4 %; a fixture as in `tests/test_ui_charger_test.cpp`), `stack_free` (`k2_stack_free_bytes` on the live stack, device only, invariants), `trace_body` (`trace_stream` framing over a local ring), `lfs_read` (a littlefs mount and file read on a RAM block device in the scratch arena; covers the pinned read path), and a PD Sink run over the host's `Fake` wire (covers `Sink::tick` and `Engine::on_message`; about the size of the host test harness).

Removed: `fpu_sqrt`. It timed `vsqrt.f32` on its own; no production path uses `std::sqrt` (the one root, `ripple`'s RMS, is the integer `isqrt32`), and the header's `math_errno` field still shows the flag the check was guarding.

## Kernel coverage

| Kernel | What it verifies and benchmarks | Hot path covered |
|---|---|---|
| `scale_div` | `readout::power_half` exact strings (`PD 100W`, `PD 240W`, `5V 15W`) + 64 swept `(mv, ma)` iterations | 32-bit `UDIV` fast-path vs `__aeabi_uldivmod` |
| `adc_calc` | `adc::to_mv`, `vdd_mv`, `ntc_temp` bounds + 32 iterations of `average_sweeps`, `make_reading`, `sample_period_ns` | ADC conversion scaling |
| `power_calc` | `implied_shunt_uohm`, signed `power::mw`, 64 swept `Ina226`/`Ina228`/`Ina237` conversions; mV x mA above 2^32 (`udiv64_by_u16` with `hi != 0`), the `raw_to_ma` clamp rows (`|raw| >= 20'000'000` and the rounding clamp), `Average` over 5 samples past 2^32, negative, and a full 128 ring | Reciprocal multiplies, signed scaling, 64-bit slow paths, clamps |
| `math_opt` | `div_u64_u32` and `div_u64_u32_slow` over eight dividends (multiply-back check, no 64-bit divide), den = 0 and num < den, `div_i64_to_i32`, `mul_div_i32`, `mul_div_u32`, `mw_of`, `div_u64_to_u32` | The 64-bit divide helpers the loops above stay clear of |
| `readout_fmt` | `readout::fmt3` strings + 32 swept calls | `div_u64_to_u32` above 99950 |
| `one_euro` | `smoothing::Readout` (`Preset::Low`) over 32 alternating `+/-15` ticks; tolerance | Hard-float filtering |
| `blend565` | `make_blend_lut` across 6 colour pairs x 16 alpha levels, bit-exact against `(f*a + b*(15-a) + 7) / 15` | Blend ramp |
| `text_aa` | `gfx_text` with `font_16` ("9.0V 3A", degree and ohm signs), `font_12`, and `gfx_text_rot` Ccw and Cw, into a RAM sink: every pixel one of the 16 blend levels, no cell left unwritten, no missing glyph | Compressed-font decode, glyph blend, UTF-8 path |
| `text_big` | `font_24` "5.00V", `font_48` "-1" and "8", same checks (no `font_64`: the shipping image does not link it) | Big-digit fonts |
| `gfx_fill` | `kit::fill_except` with four overlapping and clipped holes, `gfx_fill` with three edge-clipped rectangles, against a per-pixel reference | Fill and clip |
| `mem_ops` | `memcpy` (7 to 1024 B, aligned and not), `memset`, forward and backward `memmove`, `strlen`, against a volatile byte loop | Pinned libc helpers |
| `fmt_line` | `fmt::format` literals (`%d %u %x %X %s %c %%`, widths, zero pad, `INT_MIN`, null `%s`, truncation) + 24 status lines against a 32-bit reference formatter | `fmt::format` |
| `pd_codec` | `decode_source_caps` (24 rounds of 1..5 PDOs, reuse), `decode_pdo` for Fixed, PPS, EPR AVS and SPR AVS, `current_limit_ma`, RDO round trips, `parse_vdm` (Identity, SVIDs, Modes), `parse_emarker` and `cable_limits` | PD message decode |
| `pd_sink` | `plan_request` over 17 rows (Fixed, PPS, SPR and EPR AVS, over-cap, bad position, hunt clamps, mismatch, no caps), `lookup_held`, `request_cap_mv`, `rdo_fixed` / `rdo_pps` / `rdo_avs` against the bit layout, `make_skedb` bytes | Request planning |
| `pdtrace_ring` | A wrapped `Ring<1024>` (150 records, 102 resident, order and payload), `Collapse` folding six Source_Capabilities rounds into one record plus a repeat count, `flush`, `cursor_for_last`, on a local ring | Black Box push and collapse |
| `systick` (device only) | 256 `systick::ticks()` and 256 `micros()` reads with IRQs masked: never step back, `ticks()` advances; invariants, no golden | The clock every wait and deadline loop polls |
| `buttons` | `ButtonDetector::update` over a 2 ms-step timeline (a 6 ms bounce, a short press, a long press, a 5 s hold): one Short, two Long, one Hold, released at the end | Key debounce |
| `tu_fifo` (device only) | TinyUSB `tu_fifo_config`, wrap-around `tu_fifo_write_n` / `tu_fifo_read_n`, overflow refused | HID log / CDC FIFO |
| `qr_encode` | `qr::encode_placed` (the share page's encoder and the vendored generator under it, all eight mask candidates) on a 14-byte text: a version 1 symbol, finder corners checked. Called through a volatile pointer so the out-of-line production code is timed. A share link (version 13..21) costs about 10..25x this | Fast-flash candidate |
| `lz_pack` | `lz::compress` (the share record packer) on 512 bytes of 16-byte record-shaped entries | Fast-flash candidate |
| `sweep_sum` | `ctsweep::summarize` + `format_summary` over a 178-point 3.3-21 V sweep with the FH22 fold-back | Fast-flash candidate |
| `rd_fast` / `rd_slow` | The same 256 B table read byte by byte, 16 passes, once from the hot block (`K2_HOT_DATA`) and once from `.cold_probe.data` past `0x08040000`. Sums are identical; the `cyc` ratio is what a data read from wait-state flash costs (font bitmaps and other `K2_HOT_DATA` candidates). The check fails if either table is not where it should be | Data placement canary |
| `ws_fast` / `ws_slow` | The same integer loop, once in the hot block and once in `.cold_probe` at the end of `.text` (above `0x08040000`; `link.ld` asserts it). Sums are identical; the `cyc` ratio is the wait-state cost. The check fails if either function is not where it should be | Placement canary |

## Known gaps

- Not covered: the Sink state machine (it needs a live FUSB302 or a full fake wire; the `Fake`-env tests cover it on the host), `pdtrace::Captures` (flash-backed), and the hardware paths of [Coverage gaps](#coverage-gaps).
- Deadline paths past the window (2026-12-13, shipping image): `pd::parse_vdm` (called from the pinned `pd::Engine::on_message`) and `pd::lookup_held` (called from the pinned `pd::Sink` paths) are `K2_HOT` but not pinned, and plan C ranks them past `0x08040000`, so `pd_codec` reads `zw=3/4` and `pd_sink` `5/6`. The deadline rule (`n/n`) fails on them until both are pinned (a shipping placement change).
- Placement (since 2026-12-13): `tools/zw_hot.txt` decides what runs zero-wait (pins, then the code a `K2_PCPROF=2` profile sampled, hottest first; docs/dev/HANDOFF.md). A check whose code the profile did not sample may read `zw=0`; that is the list, not a slip. Pin it in the list (`P` line) if it has a deadline. `ws_slow` reads 0 on purpose. `systick::delay_*` is never placed: its timing is calibrated against flash speed.
- Goldens come from the host. A mismatch on the device is a finding about host versus target, not a flaw of the check.
- Code the shipping image inlines has no shipping place. The selftest image keeps an out-of-line copy of it (2026-12-13: 30 measured functions, about 3 KB). The `K2_HOT` ones (7, e.g. `pd::decode_source_caps`, `pd::rdo_*`) go into the window slack; the rest run with wait states (2026-12-13: 23 functions in 13 checks, e.g. `math::mul_div_u32`, `accp::read_frame`, `make_blend_lut`, `PixelSink::window`). The gate's selftest step lists the checks that reach them and writes `build-selftest/selftest_ws.json`; `make perf-check` marks those checks `[may read slow]` when the K2 runs that build. Where the shipping image inlines that code into wait-state hosts too, the check reads the same speed. Which copies exist depends on GCC's inlining, so a change in that set moves those checks' numbers.

## A/B comparison workflow

1. Flash the baseline build and run `selftest`: record `math_errno`, per-kernel `cyc`, `zw`, `total_cyc`.
2. Flash the build under test and run `selftest`: confirm `PASS n/n checks` (the goldens must match without edits), then compare per-kernel `cyc` and `total_cyc`. A check that appears only on one side is new coverage, not a regression.
3. Only `src/core/math_selftest.cpp` itself compiles with the global flags (`-Os`); speed-tiered translation units (`adc_calc.o`, `power_calc.o`, `fastcharge_classify.o` at `-O3`; `battery.o`, `dpsniff.o` at `-O2`; `power_monitor.o` stays at `-Os`: its -Ofast was removed because the One Euro filter is one shared out-of-line copy built at `-Os`) run inside the corresponding calls.

### Three-way bench (pre / no placement / all)

The same `src/core/math_selftest.cpp` compiles on three trees, so one suite compares them:

| Image | Build | What it isolates |
|---|---|---|
| A `pre` | branch `k2/bench-pre` (the pre-optimisation baseline plus this suite; `math_opt` reports `SKIP`) | the unoptimised code |
| B `noplace` | `make docker-build K2_HOT_BLOCK=0 BUILD_DIR=build/noplace K2_FW_VERSION=<version>-noplace` | the optimised code without the zero-wait placement |
| C `all` | `make docker-build` | optimised code and placement |

`K2_HOT_BLOCK=0` makes `K2_HOT` / `K2_HOT_DATA` expand to nothing and drops the hot block and the ranked fill (the `K2_HOT_BLOCK_*` and `K2_HOT_FILL_*` regions of `link.ld`, filtered into `$(BUILD_DIR)/link_nohot.ld`) from the link; the gate skips its `hot` step for such a build and says so. The default is `1`. Give B its own `BUILD_DIR` and a distinct version label so it never overwrites or masquerades as C.

### Perf gate

`make hard-gate` ends with a `perf` step that guards against swings in the per-check cycle counts of the selftest image (`make perf-check` runs it alone). The step never flashes. It runs only when a K2 answers on `/dev/ttyACM0` (override with `K2_PORT`) and its `fw=` equals the version of the image the gate just built. Otherwise the step prints `SKIPPED (reason)`, and the gate summary repeats it under `*** SKIPPED`. Skip reasons: `unseeded` (no baseline yet), `no device`, `version mismatch`, `device busy` (another tool holds `/tmp/k2-device.lock`), `not built into this image` (the K2 runs the shipping image: flash `build-selftest/open_k2.k2`). The selftest image carries the version of `build/`, so a version match means "the selftest image of this tree".

- **Baseline**: `tools/perf_baseline.json`, per check the minimum `cyc` over the baseline runs, its `zw` and `zw_n`, and an optional `tol` (twice the run-to-run spread when that exceeds the class tolerance); `classes` maps each check to its [class](#classes). Class tolerance: deadline the larger of 1 % and 25 cycles, hot and canary the larger of 2 % and 50 cycles, cold none.
- **Measure**: 3 runs under the device lock, per-check minimum, compared with the baseline.
- **Fails on**: any `[FAIL]` row or a run that does not reach its summary line; a check that is `SKIP` or missing against the baseline (every class). Deadline: `zw` below `n`, or slower than baseline + tolerance. Hot and canary: a `zw` count below the baseline's (same `n`), or slower than baseline + tolerance. Cold: never on cycles or `zw`.
- **Notices (no failure)**: a check faster than baseline - tolerance (refresh the baseline), a check not in the baseline yet, a check that names another number of functions than the baseline, a check without a class (judged as hot), a cold check whose cycles moved past 2x either way. A baseline `zw` without `zw_n` (the old 0/1 flag, before 2026-12-13) is not compared.
- **The deadline tolerance is unproven on hardware**: 1 % assumes a deadline check's cycles barely move between builds. Only `pd_sink`'s body runs zero-wait; `pd_codec`'s and `ufcs_codec`'s bodies run with wait states and shift with the cold code before them. If a K2 shows false failures across builds, widen `DEADLINE_PCT` (`tools/perf_gate.py`).
- **Refresh**: flash the selftest image (`build-selftest/open_k2.k2`), then `make perf-baseline` (5 runs, minimum; refuses unless the device runs the built image and every run passes). It keeps `classes` and names the checks that have none; a new check gets its class by hand, with its body section (`K2_ST_BODY` for deadline and hot, `K2_ST_COLD` for cold; `tests/test_gate.py` checks they agree). Commit the file in its own commit, with the reason.
- **Check without a full gate**: `make gate` (or `make docker-build` then `make docker-build K2_SELFTEST=1`), flash `build-selftest/open_k2.k2`, `make perf-check` (`python3 tools/gate.py --perf-only`), then flash `build/open_k2.k2` back.
- The baseline is seeded from the device, not from the host: host `cyc` is 0. An `unseeded` file keeps the step at `SKIPPED (unseeded)`.
- Tests: `tests/test_gate.py` (parser, comparison, judging by class, skip paths, baseline refresh, the class map against the check bodies' sections, with synthesised `selftest` text and a fake serial runner and lock).
