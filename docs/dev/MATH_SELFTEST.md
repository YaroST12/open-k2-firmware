# Selftest (`selftest`)

Updated 2026-12-13: prose pass.

On-device correctness check and DWT cycle benchmark of the hot paths: conversion math, formatting, filtering, RGB565 blending, text rasterisation, rectangle fills, `mem*`, `fmt::format`, the PD codec and request planner, the PD trace ring, the TinyUSB FIFO, and flash placement.

- Implementation: [`include/k2/core/math_selftest.hpp`](../../include/k2/core/math_selftest.hpp), [`src/core/math_selftest.cpp`](../../src/core/math_selftest.cpp)
- Shell wiring: [`include/k2/core/shell.hpp`](../../include/k2/core/shell.hpp), [`src/core/shell.cpp`](../../src/core/shell.cpp), [`src/core/shell_hw.cpp`](../../src/core/shell_hw.cpp)
- Host tests: [`tests/test_math_selftest.cpp`](../../tests/test_math_selftest.cpp)
- **Build switch**: the selftest is linked only with `K2_SELFTEST=1` (Makefile, default 0). The shipping image takes no CDC word, so the perf gate reports SKIPPED on it. The host tests always compile it. See [The selftest image](#the-selftest-image) for what that image keeps, drops and how it is checked.

## Design

Every check calls the production function (not a copy), feeds it deterministic input laundered through `keep()`, validates the result against an independent reference or invariants, and hashes everything it saw into one FNV-1a sum.

- **Timing source**: CoreDebug `DEMCR.TRCENA` (`0xE000EDFC` bit 24) and DWT `CTRL.CYCCNTENA` (`0xE0001000` bit 0); `DWT->CYCCNT` (`0xE0001004`) is read around each check. On host builds (`!__arm__` or `__unix__`) `read_cycles()` returns `0`. Each check runs with IRQs masked (`primask`), so a cycle count is the check alone.
- **Constant-folding barriers**: `keep()` uses `asm volatile("" : "+r"(v) :: "memory")` (values up to 4 B) or a `volatile` copy, so every loop iteration runs at run time.
- **Golden sums**: a deterministic check passes only when its sum equals the golden in the `kCases` table. The goldens were harvested from the host build of the same source (the host test prints the report with `K2_SELFTEST_REPORT=1`), and `tests/test_math_selftest.cpp` asserts the same constants. A device FAIL (the report adds a `want=0x...` line) therefore means a real host/target difference. `tu_fifo` exists only on the target; its golden is computed from the byte pattern.
- **Tolerance checks** (float state may round differently): `fpu_sqrt` is judged by the `512.71765 +/- 0.01` sum range (its printed `qsum` is not compared), `one_euro` by its final `vbus`/`current` ranges (host finals 5003 mV / 1997 mA, window +/-3).
- **No hardware side effects**: nothing touches the LCD, SPI, I2C, USB or FUSB302, and no flash is written. Drawing goes to a `PixelSink` over the scratch arena through `lcd::set_sink`, and `SinkGuard` puts the previous sink back when the check ends. The PD trace check works on a local ring, not the live black box. The arena checks (`text_aa`, `text_big`, `gfx_fill`, `mem_ops`, `pdtrace_ring`, `tu_fifo`) need the scratch arena free and the main-loop context. With the arena held they report FAIL instead of using it.
- **`zw=k/n`**: `k` of the `n` production functions the check names with `touch()` (the canaries: their own loop or table) sit below `0x08040000` (zero-wait flash). A check that names none reports its own body, where its inlined code runs (`1/1` or `0/1`). `k < n`: part of the path runs with flash wait states; see Known gaps.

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
  [PASS] scale_div    sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] adc_calc     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] power_calc   sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] math_opt     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] readout_fmt  sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] fpu_sqrt     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] one_euro     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] blend565     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] text_aa      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] text_big     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] gfx_fill     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] mem_ops      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] fmt_line     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] pd_codec     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] pd_sink      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] pdtrace_ring sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] tu_fifo      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] qr_encode    sum=0xXXXXXXXX  cyc=... zw=?/1
  [PASS] lz_pack      sum=0xXXXXXXXX  cyc=... zw=?/1
  [PASS] sweep_sum    sum=0xXXXXXXXX  cyc=... zw=?/1
  [PASS] rd_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] rd_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] ws_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ws_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
PASS 24/24 checks, total_cyc=...
```

The `zw` values above are what the placement is expected to give, not measurements (`?`: the fast-flash candidates report where the hot list (`tools/zw_hot.txt`) put them). The header prints:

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
- **Check bodies**: in `.text.selftest_body.<rank>_<name>` sections (`K2_ST_BODY` in `math_selftest.cpp`), not `K2_HOT`: as `K2_HOT` code they joined the fill's catch-all and pushed shipping code past the window. `zw_place.py --match` puts them in the window slack after the `K2_HOT` copies, in rank order, skipping one that does not fit for a smaller one after it. Rank: `fnv_step` (the hash helper most loops call), then the least real work first (the 2026-12-06 all-zero-wait cycles: fc_proto, fpu_sqrt, ufcs_codec, math_opt, one_euro, ...), where the harness's wait states hide the most of the measured code. 2026-12-13: `fnv_step`, fc_proto, fpu_sqrt and ufcs_codec fit (1600 B, 156 B left); the other 20 run with wait states, so their cycles carry a fixed harness share and a regression in the measured code shows smaller in percent. The gate's selftest step lists them. The link iterates (at most three links) until the placement is stable, so a fresh build and an incremental one place the same bodies. `K2_SELFTEST_COLD=0` in `EXTRA_CFLAGS` makes them `K2_HOT` for studies.
- **Study builds** that change the window themselves (`K2_ZWTEST=1`, a `K2_LINK_LD` script) pass `K2_ZW_REF=` to use the hot list instead.
- **Size, 2026-12-13** (main 744ec346): shipping text 787608 B, 26784 B free; selftest image text 770732 B, 43660 B free (the gate's "image free"); 7 `K2_HOT` copies in the window slack, 1768 B of padding left.

## Kernel coverage

| Kernel | What it verifies and benchmarks | Hot path covered |
|---|---|---|
| `scale_div` | `readout::power_half` exact strings (`PD 100W`, `PD 240W`, `5V 15W`) + 64 swept `(mv, ma)` iterations | 32-bit `UDIV` fast-path vs `__aeabi_uldivmod` |
| `adc_calc` | `adc::to_mv`, `vdd_mv`, `ntc_temp` bounds + 32 iterations of `average_sweeps`, `make_reading`, `sample_period_ns` | ADC conversion scaling |
| `power_calc` | `implied_shunt_uohm`, signed `power::mw`, 64 swept `Ina226`/`Ina228`/`Ina237` conversions; mV x mA above 2^32 (`udiv64_by_u16` with `hi != 0`), the `raw_to_ma` clamp rows (`|raw| >= 20'000'000` and the rounding clamp), `Average` over 5 samples past 2^32, negative, and a full 128 ring | Reciprocal multiplies, signed scaling, 64-bit slow paths, clamps |
| `math_opt` | `div_u64_u32` and `div_u64_u32_slow` over eight dividends (multiply-back check, no 64-bit divide), den = 0 and num < den, `div_i64_to_i32`, `mul_div_i32`, `mul_div_u32`, `mw_of`, `div_u64_to_u32` | The 64-bit divide helpers the loops above stay clear of |
| `readout_fmt` | `readout::fmt3` strings + 32 swept calls | `div_u64_to_u32` above 99950 |
| `fpu_sqrt` | `std::sqrt` on four Pythagorean triples + a 64-step loop; tolerance | `vsqrt.f32` vs `sqrtf` |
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
| `tu_fifo` (device only) | TinyUSB `tu_fifo_config`, wrap-around `tu_fifo_write_n` / `tu_fifo_read_n`, overflow refused | HID log / CDC FIFO |
| `qr_encode` | `qr::encode_placed` (the share page's encoder and the vendored generator under it, all eight mask candidates) on a 14-byte text: a version 1 symbol, finder corners checked. Called through a volatile pointer so the out-of-line production code is timed. A share link (version 13..21) costs about 10..25x this | Fast-flash candidate |
| `lz_pack` | `lz::compress` (the share record packer) on 512 bytes of 16-byte record-shaped entries | Fast-flash candidate |
| `sweep_sum` | `ctsweep::summarize` + `format_summary` over a 178-point 3.3-21 V sweep with the FH22 fold-back | Fast-flash candidate |
| `rd_fast` / `rd_slow` | The same 256 B table read byte by byte, 16 passes, once from the hot block (`K2_HOT_DATA`) and once from `.cold_probe.data` past `0x08040000`. Sums are identical; the `cyc` ratio is what a data read from wait-state flash costs (font bitmaps and other `K2_HOT_DATA` candidates). The check fails if either table is not where it should be | Data placement canary |
| `ws_fast` / `ws_slow` | The same integer loop, once in the hot block and once in `.cold_probe` at the end of `.text` (above `0x08040000`; `link.ld` asserts it). Sums are identical; the `cyc` ratio is the wait-state cost. The check fails if either function is not where it should be | Placement canary |

## Known gaps

- Not covered: the Sink state machine (it needs a live FUSB302 or a full fake wire; the `Fake`-env tests cover it on the host) and `pdtrace::Captures` (flash-backed).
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

- **Baseline**: `tools/perf_baseline.json`, per check the minimum `cyc` over the baseline runs, its `zw` and `zw_n`, and an optional `tol` (twice the run-to-run spread when that exceeds the default). Default tolerance: the larger of 2 % and 50 cycles.
- **Measure**: 3 runs under the device lock, per-check minimum, compared with the baseline.
- **Fails on**: any `[FAIL]` row or a run that does not reach its summary line; a check that is `SKIP` or missing against the baseline; a `zw` count below the baseline's (same `n`); a check slower than baseline + tolerance.
- **Notices (no failure)**: a check faster than baseline - tolerance (refresh the baseline), a check not in the baseline yet, a check that names another number of functions than the baseline. A baseline `zw` without `zw_n` (the old 0/1 flag, before 2026-12-13) is not compared.
- **Refresh**: flash the selftest image (`build-selftest/open_k2.k2`), then `make perf-baseline` (5 runs, minimum; refuses unless the device runs the built image and every run passes). Commit the file in its own commit, with the reason.
- **Check without a full gate**: `make gate` (or `make docker-build` then `make docker-build K2_SELFTEST=1`), flash `build-selftest/open_k2.k2`, `make perf-check` (`python3 tools/gate.py --perf-only`), then flash `build/open_k2.k2` back.
- The baseline is seeded from the device, not from the host: host `cyc` is 0. An `unseeded` file keeps the step at `SKIPPED (unseeded)`.
- Tests: `tests/test_gate.py` (parser, comparison, skip paths, baseline refresh, with synthesised `selftest` text and a fake serial runner and lock).
