# Selftest (`selftest`)

Updated 2026-12-15: the deadline checks' cold closure is pinned past the window ([The selftest image](#the-selftest-image), "Pinned cold closure"); pd_codec and pd_sink re-baselined once for it. 2026-12-13: checks classed by the zero-wait profile (deadline, hot, io, cold, canary); every check calls only shipping entry points ([Entry points](#entry-points)); fpu_sqrt, scale_div, readout_fmt, pdtrace_ring and lz_pack removed; systick, buttons, ina_read, adc_poll, lfs_read, result_rows, stack_free, trace_body, fusb_read and lcd_paint added.

On-device correctness check and DWT cycle benchmark: the PD decoders, the PD sink and UFCS framing (deadline paths), the clock reads, power and ADC conversion, `mem*`, the TinyUSB FIFO, text rasterisation, the D+/D- waveform reader and the button debounce (hot paths), INA226, FUSB302 and littlefs reads, the stack watermark, the PD trace stream bodies and a panel paint (hardware and live-state reads, class io), the Results row builder, divide helpers, formatting, filtering, blending, fills, sweeps and protocol helpers (cold paths), and flash placement. Each check has a class from the zero-wait profile that decides how the perf gate judges it ([Classes](#classes)).

- Implementation: [`include/k2/core/math_selftest.hpp`](../../include/k2/core/math_selftest.hpp), [`src/core/math_selftest.cpp`](../../src/core/math_selftest.cpp)
- Shell wiring: [`include/k2/core/shell.hpp`](../../include/k2/core/shell.hpp), [`src/core/shell.cpp`](../../src/core/shell.cpp), [`src/core/shell_hw.cpp`](../../src/core/shell_hw.cpp)
- Host tests: [`tests/test_math_selftest.cpp`](../../tests/test_math_selftest.cpp)
- **Build switch**: the selftest is linked only with `K2_SELFTEST=1` (Makefile, default 0). The shipping image takes no CDC word, so the perf gate reports SKIPPED on it. The host tests always compile it. See [The selftest image](#the-selftest-image) for what that image keeps, drops and how it is checked.

## Design

Every check calls production functions that ship out of line, at their shipping size, through a volatile pointer (`opaque()`), so it times the shipping code at its shipping address and the image gains no copy of it ([Entry points](#entry-points)). It feeds them deterministic input laundered through `keep()`, validates the result against an independent reference or invariants, and hashes everything it saw into one FNV-1a sum.

- **Timing source**: CoreDebug `DEMCR.TRCENA` (`0xE000EDFC` bit 24) and DWT `CTRL.CYCCNTENA` (`0xE0001000` bit 0); `DWT->CYCCNT` (`0xE0001004`) is read around each check. On host builds (`!__arm__` or `__unix__`) `read_cycles()` returns `0`. Each check runs with IRQs masked (`primask`), so a cycle count is the check alone; `fusb_read` and `lcd_paint` run with IRQs on (`Case::irq_on`), as the main loop runs them: `lcd::dma_wait` serves USB and the idle hook and times out on `millis()`, which stops while masked. Their cycles include ISRs and the wire.
- **Constant-folding barriers**: `keep()` uses `asm volatile("" : "+r"(v) :: "memory")` (values up to 4 B) or a `volatile` copy, so every loop iteration runs at run time.
- **Golden sums**: a deterministic check passes only when its sum equals the golden in the `kCases` table. The goldens were harvested from the host build of the same source (the host test prints the report with `K2_SELFTEST_REPORT=1`), and `tests/test_math_selftest.cpp` asserts the same constants. A device FAIL (the report adds a `want=0x...` line) therefore means a real host/target difference. `tu_fifo`, `systick` and the io checks (`ina_read` ... `lcd_paint`) exist only on the target; the `tu_fifo` golden is computed from the byte pattern.
- **Tolerance checks**: `one_euro` (float state may round differently) is judged by its two filters' finals (host 5014.95 / 1985.05, window +/-3). The device-only checks are judged by invariants, since their values depend on the time or the device: `systick` (256 `ticks()` and 256 `micros()` reads never step back and `ticks()` advances), `ina_read` (the INA226 sample answers), `adc_poll` (none: it runs), `lfs_read` (the file reads, or is not found after the same walk), `stack_free` (a whole number of words, more than none, no more than lies below the check's frame; the sum is the watermark, taken after `lcd_paint`, so it shows the depth of the repaint the static stack check cannot follow), `trace_body` (a Start body first, then Data bodies only, carrying exactly the ring's bytes; the sum is the record count), `fusb_read` (DEVICE_ID not 0, not 0xFF and the same twice, as the driver's bus check; the sum is the ID), `lcd_paint` (none: it runs).
- **Hardware: reads only** (user decision 2026-12-13: the selftest may read the hardware, never change the link or the user's data). `ina_read` reads two INA226 registers over I2C (shunt and bus voltage; no register clears on a read), once: the INA bus times its half-bits on `systick::ticks()`, which sees one missed SysTick wrap but not two, so a masked read stays well under 1 ms. `lfs_read` reads a littlefs file from the internal flash. `adc_poll` runs `adc::poll()` once on the live DMA ring (it refreshes the reading the main loop refreshes on its next pass). `fusb_read` reads the FUSB302's DEVICE_ID twice and STATUS0..1 over `i2c::read` (none clears on a read; the three interrupt registers stay unread). `stack_free` scans the stack paint; `trace_body` reads the live PD trace ring (read only, IRQs masked so it holds still). `lcd_paint` fills the whole panel once and calls `Ui::repaint`, which paints the current page back (the screen flickers once). The static stack check does not follow the volatile pointer to `Ui::repaint`; by hand: the shell path to `run_math` (840 B) plus `Ui::repaint`'s worst chain (5160 B, `tools/stack_depth.py --root _ZN2k22Ui7repaintEm`, the idle hook under `dma_wait` included) is about 6.0 KB, under the main loop's own worst path (7120 B) in the 10176 B PSP stack; `stack_free`, the next check, reads the watermark on the device. Nothing transmits PD, switches Rd/Ra/VCONN, drives VBUS or D+/D-, or writes or erases flash. The other drawing checks draw into the selftest's own RAM sink through `lcd::set_sink`, and `SinkGuard` puts the previous sink back when the check ends. The PD sink check runs a local `pd::Sink`, never wired to the driver: what it queues never reaches the wire. The arena checks (`text_aa`, `text_big`, `gfx_fill`, `mem_ops`, `pd_sink`, `qr_encode`, `tu_fifo`, `result_rows`) need the scratch arena free and the main-loop context. With the arena held they report FAIL instead of using it.
- **`zw=k/n`**: `k` of the `n` production functions the check names with `touch()` (the canaries: their own loop or table) sit below `0x08040000` (zero-wait flash). A check that names none reports its own body, where its inlined code runs (`1/1` or `0/1`). `k < n`: part of the path runs with flash wait states; see Known gaps. A member function is named with `touch_member()` (its address from the member pointer). A deadline check names the functions of its deadline path, and its accepted gaps ([Known gaps](#known-gaps)).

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
  [PASS] adc_calc     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] power_calc   sum=0xXXXXXXXX  cyc=... zw=4/4
  [PASS] math_opt     sum=0xXXXXXXXX  cyc=... zw=1/4
  [PASS] one_euro     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] blend565     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] text_aa      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] text_big     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] gfx_fill     sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] mem_ops      sum=0xXXXXXXXX  cyc=... zw=4/4
  [PASS] fmt_line     sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] pd_codec     sum=0xXXXXXXXX  cyc=... zw=2/3
  [PASS] pd_sink      sum=0xXXXXXXXX  cyc=... zw=3/4
  [PASS] qr_encode    sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] sweep_sum    sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] fc_classify  sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ufcs_codec   sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] fc_proto     sum=0xXXXXXXXX  cyc=... zw=1/4
  [PASS] result_rows  sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] rd_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] rd_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] tu_fifo      sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] systick      sum=0xXXXXXXXX  cyc=... zw=2/2
  [PASS] buttons      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ina_read     sum=0xXXXXXXXX  cyc=... zw=1/2
  [PASS] adc_poll     sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] lfs_read     sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] trace_body   sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] fusb_read    sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] lcd_paint    sum=0xXXXXXXXX  cyc=... zw=5/6
  [PASS] stack_free   sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ws_fast      sum=0xXXXXXXXX  cyc=... zw=1/1
  [PASS] ws_slow      sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] ws_b1        sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] ws_ram       sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] rd_b1        sum=0xXXXXXXXX  cyc=... zw=0/1
  [PASS] rd_ram       sum=0xXXXXXXXX  cyc=... zw=0/1
PASS 36/36 checks, total_cyc=...
```

The `zw` values above are what the 2026-12-13 placement gives by the selftest image's symbol table, not device readings (the checks above have not run on a K2 yet). The header prints:

- `arch` (`m4f` / `host`);
- the TU optimization macro (`Os` / `O2+` / `O0`);
- `math_errno` (`off` when compiled with `-fno-math-errno`, `on` otherwise);
- `hot` (`1` when the hot block is linked in, `0` for a `K2_HOT_BLOCK=0` image);
- `fw` (the firmware version of the running image; the shell has no version command, so the perf gate and the bench tools identify the build from this field).

A check the build cannot run prints `  [SKIP] name` (for example `math_opt` on a tree older than `math_opt.hpp`), and the summary reads `PASS 18/18 checks (1 skipped), total_cyc=...`.

## The selftest image

`make docker-build K2_SELFTEST=1` builds it in `build-selftest/` from the shipping image of the same tree in `build/` (run `make docker-build` first: the link refuses a missing or other-version `build/`). `make gate` and `make gate-quick` build and check it on every run (step "K2_SELFTEST=1 variant"), so it cannot stop linking unnoticed again.

- **What it measures**: the shipping code where the shipping image puts it. `tools/zw_place.py --match` (Makefile `K2_ZW_REF`, default `build`) fills the zero-wait window with the functions that start in `build/`'s window, in `build/`'s order, puts the one that crosses `0x08040000` at its `build/` address, and pads the rest of the window, so nothing else enters it. The padding first takes the out-of-line copies of listed (H) code that the shipping image inlines and the checks reach, as many as fit (since the checks call only shipping entry points there are none: 0 copies, 2026-12-13). `link.ld` asserts that this set ends inside the window. The gate then compares both images: every function out of line in both must sit on the same side of `0x08040000` in both (start and end); its line also counts the ones the checks reach (the call-graph closure of the `check_*` functions). The hot block is the same list of pins plus the two canaries (128 B).
- **Why the copy is needed**: the selftest's extra callers change GCC's inlining and cloning, so code before the window end shrinks or grows by a few hundred bytes (2026-12-13: pins -222 B, ranked fill -538 B). The window end falls inside unlisted code (whatever the linker puts after the list), so with the hot list alone `fmt::vformat`, `pd::cable_limits` and `power::sample_now` ran zero-wait in the selftest image and not in the shipping one.
- **What it leaves out**: Device twins (`K2_TWIN=0`, 38 KB; the Makefile refuses `K2_TWIN=1` with `K2_SELFTEST=1`) and every CDC shell word but `selftest` (the parser and its words, about 14 KB; `K2_LAB=1` still builds the whole shell). The checks measure neither. The stored `/twin` library stays (by code reading: `K2_TWIN` gates the page, remote, shell and store calls; the file system's mount migration and scrub, `src/drivers/fs_flash.cpp`, handle the twin store in every build). Compare `k2_remote twin list` before and after the round trip.
- **Check bodies**: a deadline or hot check's body sits in a `.text.selftest_body.<rank>_<name>` section (`K2_ST_BODY` in `math_selftest.cpp`), placed by `zw_place.py --match` alone (nothing is placed by a source mark since 2026-12-16). All of them lie in the zero-wait window, each on a 32 B boundary, in rank order: the helpers inside the timed part (rank `00`: `fnv_step`; `timed`, which masks the IRQs, reads the cycles and calls the check; `touch_at`), the deadline checks, `run_text` beside the text checks (since 2026-12-24: its loop over the pixels is about 70 % of `text_aa` and `text_big` by the CPU model, and past the window the same code read about 16k and 22k cycles more at 8 than at 12 mod 16, inferred from a fetch model over 11 measured images), then the hot checks by profile share. A cold check's body (`K2_ST_COLD`, `.text.selftest_cold.<name>`) stays past the window; a canary keeps its own probe section. The link iterates (`tools/zw_link.py`: up to three relinks after the last link without a placement, the last link checked too, since GCC numbers tables such as `.rodata.CSWTCH.9` per link) until the placement is stable, so a fresh build and an incremental one place the same bodies. A placement that stops linking (one left in an incremental build dir by other code, or one read from a link that still had it, which overflows the window) is dropped once and the loop starts again from a link without it, as a fresh build does. `K2_SELFTEST_COLD=0` in `EXTRA_CFLAGS` leaves every body in its plain section for studies. The gate's selftest step fails when a helper or a deadline or hot body is past the window.
- **Room for the bodies** (2026-12-23): the last functions of the window that the hot list does not name and no check reaches (call graph and disassembly) go past it in this image, as many bytes as the bodies need (61 functions, 6.8 KB), between `__st_evict_start` and `__st_evict_end`. The amount does not look at the slack, so a relink chooses the same ones, and the gate fails if a check reaches one of them. The shipping image reserves nothing (before, 1280 B of padding). Why: the bodies used to share what was left before the function that crosses `0x08040000`, 1.2 to 2 KB by chance. `tu_fifo` (472 B) and `fc_classify` (280 B) took turns in it: on identical shipping code `tu_fifo` read 21442 cycles with its body inside (1.4.3-240, 1.4.3-307) and 51203 past it (1.4.3-357; 50837 to 54077 in the 1.4.2 images), `fc_classify` about 27000 and 42500. The `buttons` body, always past the window, read 377592 at an address of 8 mod 16 (two images) and 387426 at 12 mod 16 (eight images). Every check also read 0 to 5 steps of about 184 cycles more from image to image, on code that ran the same instructions: the `ws_fast` canary, a fixed loop, +369, `ufcs_codec` +553 (over its 1 %). Inferred cause: slow-flash fetches of the runner and `touch` in the timed part, by their addresses; both are in the window now.
- **Is it the code or the place?** `python3 tools/decision_audit.py --domains perf --dry-run --perf-log LOG --perf-base DIR --perf-cur DIR` compares the disassembly of what each slower check runs in two selftest builds and says `placement`, `code` or both; it needs no K2 and, with `--dry-run`, no network. `tools/page_emu.py --calibrate` counts a check's instructions in the CPU model.
- **Pinned cold closure** (2026-12-15): what the deadline checks (class `deadline` in `tools/perf_baseline.json`) reach past the window, code and tables, sits in one block at the first 4 KB boundary past the window (`__st_pin_start`..`__st_pin_end`), sorted by section name, each section on a 32 B boundary. `zw_place.py --match --dis --classes` finds it in `objdump -d` of the link: bl/b targets and literal-pool words from the check bodies on, through code only (a table read as code is never followed), only a word that is a symbol's address, or lies inside a symbol (a pointer into a table), counts (2026-12-16: guessing the symbol after any other word, for a table's biased base or a loop's end pointer, named whatever the last link put there; two links of one tree pinned different blocks and pd_sink moved 1.5k cycles). A table addressed from a biased base is not found: it shows as unpinned data past the window. Why: their wait-state code moved with every unrelated link, and so did their cycles. Code identical by `objdump` read pd_codec 102255..104180 and pd_sink 56829..57416 across 1.4.2-912..934, and a table 68 B longer moved pd_sink 1618 cycles through the code placed after it. Pinned, a 12 B change in `Ui::tick`, the block one 4 KB step later (tried before the 32 B section alignment) and a vendor table of another size each left pd_sink, ufcs_codec and systick unchanged on the K2 (within 1 cycle), and pd_codec too unless its own table changed. The gate's selftest step recomputes the closure from the image and fails on a member past the window outside the block, or a block off its boundary. Sections with generic names (`k2_strpack` strings, the LTO partitions' `.text`) cannot be named in a linker script and stay where they fall.
- **Study builds** that change the window themselves (`K2_ZWTEST=1`, a `K2_LINK_LD` script) pass `K2_ZW_REF=` to use the hot list instead.
- **Size, 2026-12-13** (main 744ec346): shipping text 787608 B, 26784 B free; selftest image text 770732 B, 43660 B free (the gate's "image free"); 7 `K2_HOT` copies in the window slack, 1768 B of padding left. After the class re-rank and the entry-point rule (`k2/selftest-realign`, from 07f042ee): selftest image text 767228 B, 47164 B free (-4736 B against 07f042ee's 771964 B: no inlined-code copies, five checks out, five in); shipping image unchanged (the pinned-version build's sha256 equals 07f042ee's). With the io and Results checks (36 checks): selftest image text 768764 B, 45628 B free.

## Classes

Each check has a class in `tools/perf_baseline.json` (`classes`, set by hand, kept by `make perf-baseline`). The class comes from the zero-wait profile (`tools/zw_hot.txt`, a `K2_PCPROF=2` profile of 2026-12-12; `P` = pinned, `H` = sampled): the functions a check measures (its `touch()` list, plus the production functions it demonstrably runs), their status in the list, and their summed heat as a share of the list's total heat (65151). The share is taken from the call-graph closure of each check minus the harness's own set (the closure of the `ws_ram` canary: the log and USB fail paths) and the LCD stream path the RAM sink never reaches.

- **deadline**: measures code pinned for its timing (PD message handling, the sink's request path, UFCS framing). Cycles within 1 % or 25 cycles (the larger); `zw` must be `n/n` less the check's accepted gaps (`zw_gaps` in the baseline, [Known gaps](#known-gaps)), and must not drop below the baseline.
- **hot**: measures sampled code with a real share (at least 0.1 %), or code pinned for speed (QR, pinned in b38f0e30 from the io profile). Cycles within 2 % or 50 cycles; `zw` must not drop below the baseline.
- **io**: a hardware or live-state read (`ina_read`, `fusb_read`: I2C; `adc_poll`: the live ADC ring; `lfs_read`: flash; `lcd_paint`: SPI; `stack_free`: the stack paint; `trace_body`: the live trace ring). The bus or the device state sets its time, so cycles are info (a notice past 2x); `zw` must not drop below the baseline: a placement guard, not a cycle guard.
- **cold**: no real share. Cycles and `zw` are printed as info and never fail; a change past 2x either way prints a notice.
- **canary** (`ws_*`, `rd_*`): the flash-timing probes, judged as hot.

Every class still fails on a `[FAIL]` row, a `SKIP`, a missing row or an unfinished run: cold code must stay correct. A check without a class is judged as hot, with a notice. The 0.1 % line falls in a gap of the data: the lowest hot check (`buttons`, 0.12 %) runs a function with 76 samples, the highest cold one (`one_euro`, 0.02 %) one with 13; between them only incidental `strlen` samples (`fmt_line` 0.07 %; the removed `scale_div` 0.08 %).

| Check | Class | Measured functions (called; `touch()` names in bold) | Profile | Share |
|---|---|---|---|---|
| `pd_sink` | deadline | a local `pd::Sink`: `trigger` (cold), **`send_request`**, **`queue`**, **`tick`** P, `detach`; `plan_request` (shipping clone, under `trigger`); **`lookup_held`** (accepted gap) | 3 P | 0.06 % |
| `pd_codec` | deadline | **`decode_pdo`**, **`decode_rdo`** P; `current_limit_ma`, `parse_emarker`; **`parse_vdm`** (accepted gap) | 2 P | 0.06 % |
| `ufcs_codec` | deadline | **`encode_control`**, **`frame_crc`** P | 2 P | 0.00 % |
| `systick` | hot | **`systick::ticks`** H 6850, **`systick::micros`** H 231 | 2 H | 10.87 % |
| `power_calc` | hot | **`power::Average::mean`** H 4310, **`raw_to_mv`** H 132, **`raw_to_ma`** H 42, **`mw`** H 30; `Average::push`, `reset` | 4 H | 6.93 % |
| `mem_ops` | hot | **`memset`** H 440, **`memcpy`** H 133, **`strlen`** H 41, **`memmove`** H 26 | 4 H | 0.98 % |
| `tu_fifo` | hot | **`tu_fifo_read_n_access_mode`** H 208, **`tu_fifo_write_n_access_mode`** H 4 | 2 H | 0.33 % |
| `fc_classify` | hot | **`fastcharge::bucket`** H 76 | 1 H | 0.12 % |
| `text_aa` | hot | **`gfx_text`** H; run: `render_rows_fast` 57, `render_row_span` 32, `next_codepoint` 8, `text_width` 5, `blend565` 4, glyph lookup 3 | 8 H | 0.18 % |
| `text_big` | hot | **`gfx_text`** H; the same render path | 8 H | 0.18 % |
| `buttons` | hot | **`ButtonDetector::update`** H 76 | 1 H | 0.12 % |
| `result_rows` | hot | **`result_layout::row_tokens`** H 20 and the row builders under it: `legacy_row` 126, `range_row` 108, `next_fixed` 102, `fixed_chip` 82, `pd_row` 62, `step_label` helpers, ... (`wrap_row_tokens` runs in the grid's paint, not here) | H | 1.77 % (static closure of `row_tokens`, every row kind) |
| `qr_encode` | hot | `qr::encode_placed` and the vendored generator P (pinned for speed, b38f0e30; this profile did not open the share page) | 14 P | 0.00 % |
| `ina_read` | io | **`power::sample_now`** (two INA226 reads: the I2C bit-bang P, `read_reg`), **`power::read`** H 407 | P and H | 54.3 %, nearly all of it the I2C wire |
| `adc_poll` | io | **`adc::poll`** (runs `average_sweeps` H 580 and `make_reading` H 15 on the live ring) | 2 H | 0.91 % |
| `lfs_read` | io | **`fs::Fs::read_file`** (the littlefs read path: `lfs_bd_read` 100, `lfs_dir_fetchmatch`, ...; 12 pins) | P and H | 0.28 % |
| `fusb_read` | io | **`i2c::read`** P on the FUSB302 bus (the same bit-bang pins as `ina_read`) | P | the I2C wire |
| `stack_free` | io | **`k2_stack_free_bytes`** H 419 | 1 H | 0.64 % |
| `trace_body` | io | **`trace_stream::Streamer::next_body<4096>`** H 110; `pdtrace::Ring::read`, `put32` | 1 H | 0.17 % |
| `lcd_paint` | io | **`lcd::fill_rect`** H 2, **`stream_fill`** H 1, **`stream_pixels`**, **`reg::Pin::set`** H 975, **`clear`** H 1213, **`Ui::repaint`** (past the window); `dma_wait` and the page's paint under it | H | the SPI wire |
| `adc_calc` | cold | **`make_reading`** H 15 | 1 H | 0.02 % |
| `one_euro` | cold | **`smoothing::OneEuro::update`** H 13 | 1 H | 0.02 % |
| `blend565` | cold | **`blend565`** H 4 | 1 H | 0.01 % |
| `gfx_fill` | cold | **`gfx_fill`** H 2, **`kit::fill_except`** H 1 | 2 H | 0.00 % |
| `math_opt` | cold | **`math::div_i64_to_i32`** H 2; **`div_u64_u32`**, **`div_u64_u32_slow`**, **`mw_of`**, `div_u64_to_u32` not listed | 1 H | 0.00 % |
| `fmt_line` | cold | **`fmt::format`**, `fmt::vformat` not listed | none | 0.00 % |
| `sweep_sum` | cold | **`ctsweep::summarize`** (the two-segment overload) not listed | none | 0.00 % |
| `fc_proto` | cold | **`qc::qc2_levels`** P (heat 0; the gate's hot block guards its place); **`accp::crc8`**, **`fcp_vout_code`**, **`afc::afc_byte`** not listed | 1 P | 0.00 % |
| `ws_*`, `rd_*` | canary | their own loop or table | - | - |

`fc_proto` is classed by what dominates it: one of its four functions is pinned, and that pin's place is already asserted by the gate's hot block. `ina_read` runs the largest share of the profile, but that share is the I2C wire (`half_bit` waits on the SysTick: one sample is about 0.3 ms, nearly all of it waiting), so it is classed io, not hot. `adc_poll` returns early while the ring fills or while D+/D- belong to UART2, so its cycles depend on the device state: io too. The io checks name only their entry points (`sample_now` sits past the window, `read_file` too), so perf-check guards the placement of those, not of the I2C or littlefs pins under them: the gate's hot step guards the pins. `qr_encode` names nothing (see [Entry points](#entry-points)), so its `zw` reports its body and only its cycles guard it. `stack_free` and `trace_body` are pure code with a share above 0.1 %, but their time follows live state (the scan stops at the watermark; the ring's fill sets the body count), so they are io: placement judged, cycles info. `lcd_paint` measures the SPI wire, ISRs and the idle-hook rounds inside `dma_wait`: a placement guard, never a cycle limit.

### Who guards what

- **The gate's `hot` step** (every build, no K2): the pins (`P` lines) sit in the hot block, which must end inside the window; it prints the fill and the share of the profile's heat the window keeps (info). This guards the shipping image's placement.
- **The gate's selftest step** (`make gate`, not `gate-quick`, no K2): the selftest image places every function out of line in both images on the same side of `0x08040000` as the shipping image (0 functions on another side, those moved out for the bodies left aside), the crossing function at its shipping address; every function a check calls or names is out of line in the shipping image at the same size ([Entry points](#entry-points)); every deadline and hot body and the timed helpers lie in the window (an error since 2026-12-23), and no check reaches a function moved out for them. This guards that the selftest measures the shipping code at its shipping place.
- **`make perf-check`** (on a K2 running the selftest image): `zw` and cycles per check, judged by class. It guards what the placement buys on the device: deadline paths zero-wait (but their accepted gaps) and steady, hot paths no slower and no less zero-wait, hardware reads no less zero-wait; cold paths are reported, never judged.

### Coverage gaps

Profile entries no check measures, by heat (share of 65151), and every pin group:

| Entry | Heat (share) | Kind | Why not measured |
|---|---|---|---|
| `i2c` bit-bang (`half_bit` 28447, `scl_high_stretch` 3372, `write_byte` 1841, `read_byte` 919, `start`, `stop`, `read_once`, ...) | 34934 (53.6 %) | P | run since 2026-12-13 by `ina_read` (INA bus) and `fusb_read` (FUSB302 bus); class io: its time is the wire, so its cycles are info; the gate's hot step guards the pins |
| `reg::Pin` `clear`/`set`/`write`/`mode`/`pull_up` | 2591 (4.0 %) | H | GPIO writes only (`Pin` reads and `clear` ship inlined): `set` runs under `lcd_paint` (the LCD's DC and CS lines) and is named there; `write`, `mode`, `pull_up` drive other lines |
| `mainloop::pass`, `mark`, `sample_buttons`, ... | 1684 (2.6 %) | H | the main loop itself |
| `fusb302::service`, `poll`, `detail::*` (`reread`, `sink`, `iq_running`, ...) | 2520 (3.9 %) | P and H | `service` reads the interrupt registers, which clear on a read. `detail::rd` (P) is out of line but preempts an e-marker retry that holds the chip (`retry_preempt`), so `fusb_read` calls `i2c::read` under it instead |
| `Remote::poll`, `shell_hw::poll`, `usb::poll`, `dbg_hw` | 1073 (1.6 %) | H | USB hardware |
| `result_layout` and `build_grid_row` (45 entries; largest `build_grid_row` 148, `legacy_row` 126, `range_row` 108, `next_fixed` 102, `fixed_chip` 82) | 926 (1.4 %) | H | `result_rows` runs `row_tokens` and the row builders under it; `build_compact` ships only as a clone (`.constprop`) and `build_grid_row` needs the live charger-test page |
| `dpdm` (`play`, `wait_dm`, `set_dp`/`set_dm`, ...) | 626 (1.0 %) | P | D+/D- lines |
| `Ui::feed_chord`, `update_lit`, `tick`; `ChargerTestSession::input`, `poll` | 801 (1.2 %) | H | UI and session objects |
| `trace_stream` `seal_frame` 68 | 68 (0.10 %) | H | ships only as a clone bound to its caller (`.constprop`); `next_body` runs under `trace_body` |
| `pd::Sink` (`do_hard_reset`, `after_ps_rdy`), `pd::Engine` (`on_message`, `apply_rdo`) | part of 168 (0.26 %) | P | `pd_sink` now runs `tick`, `send_request` and `queue` on a local Sink; `after_ps_rdy` needs the source's answers fed through `Sink::on_message` (inlined into the driver); the `Engine` methods ship only as clones bound to the live engine |
| `svooc_trig`, `fctrig` `HwEnv`/`HsHw`, `fc::Engine::keep_alive`, `Sink::queue_epr_control` | 102 (0.16 %) | P | timers and lines |
| `TMR7_GLOBAL_IRQHandler`, `EXTI15_10_IRQHandler` | 0 | P | interrupt handlers |

Added 2026-12-13 (hardware reads allowed): `ina_read` (runs the I2C pins and `power::read`), `adc_poll` (`average_sweeps` on the live ring), `lfs_read` (runs the littlefs read path), `fusb_read` (FUSB302 ID and status over the I2C pins), `stack_free`, `trace_body` (over the live ring: a local `Ring<4096>` does not fit the 3432 B arena and fills only through the inlined `push`), `result_rows` and `lcd_paint`. Not added: GPIO reads (no `Pin` read is out of line).

Removed: `fpu_sqrt`. It timed `vsqrt.f32` on its own; no production path uses `std::sqrt` (the one root, `ripple`'s RMS, is the integer `isqrt32`), and the header's `math_errno` field still shows the flag the check was guarding. `scale_div`, `readout_fmt`, `pdtrace_ring` and `lz_pack`: no shipping entry point to call ([Entry points](#entry-points)).

## Entry points

Rule (user decision 2026-12-13): a check calls only functions the shipping image has out of line, under the same name and at the same size, with canned inputs, so the image gains no copy and the time is the shipping code's at its shipping address. It calls them through a volatile pointer (`opaque()`, `opaque_m()` for a member), so link-time optimisation cannot fold them into the check. Where the shipping image inlines a helper, the check calls the nearest out-of-line caller instead, if that caller is safe to call; hardware reads are allowed, nothing that changes the link or the user's data is. The gate's selftest step enforces it: every function a check calls (`bl`, `b.w`) or names (a literal-pool word that starts a function), following the selftest's own helpers, must be in the shipping image at the same size (`gate.selftest_entries`, `selftest_entry_faults`; an error). 2026-12-13: 0 faults, 0 copies of inlined code in the window slack (was 30 copies, 23 of them with wait states, in 13 checks).

Two shipping functions are specialised for their callers' argument ranges (`qr::encode_placed` knows a non-zero length and a version in range; `pd::parse_emarker` its count): a pointer call or a taken address undoes that and changes their size. `qr_encode` and `pd_codec` call them directly with literal arguments, and `qr_encode` does not name `encode_placed` with `touch()` (its zw reports the check body). The `pd_sink` rig's constructors are inlined into a cold helper (`make_rig`, `flatten`): the shipping image builds its one Sink in place and has no Sink constructor to call.

| Check | Before (2026-12-13, 07f042ee) | Now |
|---|---|---|
| `pd_sink` | `plan_request` (shipping: a clone only), `lookup_held`, `rdo_fixed`/`rdo_pps`/`rdo_avs`, `make_skedb`, `request_cap_mv` (inlined) | a local `pd::Sink`: `trigger`, `tick`, `detach` (`send_request`, `queue` under them); `lookup_held` |
| `pd_codec` | `decode_source_caps`, `apple_model`, `rdo_fixed`/`rdo_pps` (inlined), `cable_limits` (clone only), `decode_pdo`, `decode_rdo`, `parse_vdm`, `parse_emarker` | `decode_pdo`, `decode_rdo`, `current_limit_ma`, `parse_vdm`, `parse_emarker` (direct) |
| `ufcs_codec` | `encode_control`, `encode_data`, `decode`, `decode_caps`, `pick` (the last four clones only), `frame_crc` | `encode_control`, `frame_crc` |
| `adc_calc` | `to_mv`, `vdd_mv`, `ntc_temp` (inlined), `average_sweeps`, `sample_period_ns` (clones only), `make_reading` (another size) | `make_reading` |
| `fc_classify` | `classify`, `handshake_pattern`, `equal_pair_moving` (clones only), `Ring::push`, `dcp_check_*` (inlined), `bucket` | `bucket` |
| `fc_proto` | `accp::read_frame`, `write_frame`, `parse_read`, `scp_caps_decode`, `qc::pulses_for` (inlined), `crc8`, `fcp_vout_code`, `afc_byte`, `qc2_levels` | `crc8`, `fcp_vout_code`, `afc_byte`, `qc2_levels` |
| `text_aa` | `gfx_text`, `gfx_text_rot` (clone only), `make_blend_lut`, `PixelSink` methods (inlined) | `gfx_text` into the selftest's own RAM sink; `blend565` for the ramp |
| `text_big` | `gfx_text`, `make_blend_lut`, `PixelSink` methods | `gfx_text`, own RAM sink |
| `gfx_fill` | `gfx_fill`, `fill_except`, `PixelSink` methods | `gfx_fill`, `fill_except`, own RAM sink |
| `blend565` | `make_blend_lut` (inlined) | `blend565` |
| `one_euro` | `smoothing::Readout::set`, `push` (inlined, clone only) | `OneEuro::update` on two local filters |
| `math_opt` | `div_*`, `mul_div_i32`/`mul_div_u32` (inlined), `mw_of` (inlined into the check) | `div_u64_u32`, `div_u64_u32_slow`, `div_i64_to_i32`, `div_u64_to_u32`, `mw_of` |
| `sweep_sum` | the one-segment `summarize` (not in shipping), `format_summary` (inlined) | the two-segment `summarize` (an empty second segment) |
| `qr_encode` | `encode_placed` (another size), `dark_code` (inlined) | `encode_placed` (direct; judged by its golden) |
| `power_calc`, `mem_ops`, `fmt_line`, `tu_fifo`, `systick`, `buttons` | already shipping entry points | unchanged |
| `ina_read` (new) | - | `power::sample_now`, `power::read` |
| `adc_poll` (new) | - | `adc::poll` |
| `lfs_read` (new) | - | `fs::Fs::read_file` |
| `result_rows` (new) | - | `result_layout::row_tokens` over a canned grid (the grid's constructor inlined into `make_rig`, as for `pd_sink`) |
| `stack_free` (new) | - | `k2_stack_free_bytes` |
| `trace_body` (new) | - | `trace_stream::Streamer::next_body<4096>` over `pdtrace::live_ring()` |
| `fusb_read` (new) | - | `i2c::read` (FUSB302 bus) |
| `lcd_paint` (new) | - | `lcd::fill_rect`, `Ui::repaint` |

Cannot follow the rule, removed: `scale_div` and `readout_fmt` (`readout::power_half` and `fmt3` ship inlined into the pages that paint them, and a page paint needs the live UI), `lz_pack` (`lz::compress` ships only as a clone bound to the share record), `pdtrace_ring` (the shipping `Ring<4096>` push writes the live Black Box, the user's capture). Reached only through what the rule keeps out: the UFCS decode, `encode_data` and `pick`, the D+/D- classifier and the ACCP frame helpers (only the fast-charge engine, which drives D+/D-, calls them), `pd::Engine::on_message` (a clone bound to the live engine), `result_layout::build_compact` and `trace_stream::seal_frame` (clones only), `line_pick`, `collapsed_pick` and the `Pin` reads (inlined).

Moved to real callers because hardware reads are allowed: `adc_poll` (`adc::poll`, which runs `average_sweeps` on the live ring; `adc_calc` keeps `make_reading` on canned sweeps), `ina_read` (`power::sample_now` over I2C, `power::read`) and `lfs_read` (`Fs::read_file`); `fusb_read` and `lcd_paint` with the hardware rule's second step (user 2026-12-13: reads and paints, each check leaves the device as it found it). None of these has run on a K2 yet.

## Kernel coverage

| Kernel | What it verifies and benchmarks | Hot path covered |
|---|---|---|
| `adc_calc` | `adc::make_reading` over 32 canned averaged sweeps (VDD from the reference, aux, D+, temperature) | ADC conversion |
| `power_calc` | signed `power::mw`, 64 swept `Ina226`/`Ina228`/`Ina237` conversions; mV x mA above 2^32 (`udiv64_by_u16` with `hi != 0`), the `raw_to_ma` clamp rows (`|raw| >= 20'000'000` and the rounding clamp), `Average` over 5 samples past 2^32, negative, and a full 128 ring | Reciprocal multiplies, signed scaling, 64-bit slow paths, clamps |
| `math_opt` | `div_u64_u32` and `div_u64_u32_slow` over eight dividends (multiply-back check, no 64-bit divide), den = 0 and num < den, `div_i64_to_i32`, `mw_of`, `div_u64_to_u32` | The 64-bit divide helpers the loops above stay clear of |
| `one_euro` | `smoothing::OneEuro::update` (`Preset::Low`) on two filters over 32 alternating `+/-15` samples at 10 ms; tolerance | Hard-float filtering |
| `blend565` | `blend565` across 6 colour pairs x 16 alpha levels, bit-exact against `(f*a + b*(15-a) + 7) / 15` | Blend ramp |
| `text_aa` | `gfx_text` with `font_16` ("9.0V 3A", degree and ohm signs) and `font_12`, into the selftest's RAM sink: every pixel one of the 16 blend levels, no cell left unwritten, no missing glyph | Compressed-font decode, glyph blend, UTF-8 path |
| `text_big` | `font_24` "5.00V", `font_48` "-1" and "8", same checks (no `font_64`: the shipping image does not link it) | Big-digit fonts |
| `gfx_fill` | `kit::fill_except` with four overlapping and clipped holes, `gfx_fill` with three edge-clipped rectangles, against a per-pixel reference | Fill and clip |
| `mem_ops` | `memcpy` (7 to 1024 B, aligned and not), `memset`, forward and backward `memmove`, `strlen`, against a volatile byte loop | Pinned libc helpers |
| `fmt_line` | `fmt::format` literals (`%d %u %x %X %s %c %%`, widths, zero pad, `INT_MIN`, null `%s`, truncation) + 24 status lines against a 32-bit reference formatter | `fmt::format` |
| `pd_codec` | `decode_pdo` (24 rounds over five PDOs; Fixed, PPS, EPR AVS and SPR AVS), `current_limit_ma`, `decode_rdo` on a fixed and a PPS RDO, `parse_vdm` (Identity, SVIDs, Modes), `parse_emarker` | PD message decode |
| `pd_sink` | a local `pd::Sink` bound to five PDOs and an EPR AVS PDO: `trigger` over 13 rows (Fixed, PPS, over-cap, bad position, hunt clamps, an EPR position that queues the EPR entry), the planned RDO and state, `tick`, `detach`; an unanswered Request timed out by `tick` (no Hard Reset: `set_never_hard_reset`); no caps; `lookup_held` | The sink's request path |
| `systick` (device only) | 256 `systick::ticks()` and 256 `micros()` reads with IRQs masked: never step back, `ticks()` advances; invariants, no golden | The clock every wait and deadline loop polls |
| `buttons` | `ButtonDetector::update` over a 2 ms-step timeline (a 6 ms bounce, a short press, a long press, a 5 s hold): one Short, two Long, one Hold, released at the end | Key debounce |
| `tu_fifo` (device only) | TinyUSB `tu_fifo_config`, wrap-around `tu_fifo_write_n` / `tu_fifo_read_n`, overflow refused | HID log / CDC FIFO |
| `qr_encode` | `qr::encode_placed` (the share page's encoder and the vendored generator under it, all eight mask candidates) on a 14-byte text: a version 1 symbol, judged by its golden. A share link (version 13..21) costs about 10..25x this | Fast-flash candidate |
| `sweep_sum` | `ctsweep::summarize` (two-segment) over a 178-point 3.3-21 V sweep with the FH22 fold-back | Fast-flash candidate |
| `fc_classify` | `fastcharge::bucket` over six steady D+/D- levels, a pulse train and a rail with ripple | D+/D- waveform reader |
| `ufcs_codec` | `ufcs::encode_control` over 16 commands and `frame_crc` over each and a 16-byte payload | UFCS framing |
| `fc_proto` | `accp::crc8`, `fcp_vout_code`, `afc::afc_byte`, `qc::qc2_levels` at 9 V | Protocol helpers |
| `ina_read` (device only) | `power::sample_now` once (two INA226 register reads over I2C), `power::read` | INA226 reads (class io) |
| `adc_poll` (device only) | `adc::poll` once on the live DMA ring | ADC averaging (class io) |
| `lfs_read` (device only) | `fs::Fs::read_file("/prefs.cfg")` through littlefs on the internal flash | littlefs read path (class io) |
| `result_rows` | `result_layout::row_tokens` over five canned grid rows (a header, the PD row of a 5-level fixed + 2-APDO PPS charger with a failed, a skipped and a cable-limited level, an FCP legacy row, a folded "Skipped" row of QC2/QC3): label, tones and each token's text, tone, chip, kind and level | Results row builder |
| `stack_free` (device only) | `k2_stack_free_bytes` once: the PSP stack paint scan | Heartbeat watermark (class io) |
| `trace_body` (device only) | `Streamer::next_body` from the oldest record of the live PD trace ring to its head | PD trace stream (class io) |
| `fusb_read` (device only, IRQs on) | `i2c::read` of the FUSB302 DEVICE_ID (twice) and STATUS0..1 | FUSB302 bus (class io) |
| `lcd_paint` (device only, IRQs on) | `lcd::fill_rect` over the whole panel, then `Ui::repaint` of the current page | SPI paint and DMA wait (class io) |
| `rd_fast` / `rd_slow` | The same 128 B table read byte by byte, 32 passes, once from the hot block (`K2_HOT_DATA`) and once from `.cold_probe.data` past `0x08040000`. Sums are identical; the `cyc` ratio is what a data read from wait-state flash costs (font bitmaps and other `K2_HOT_DATA` candidates). The check fails if either table is not where it should be | Data placement canary |
| `ws_fast` / `ws_slow` | The same integer loop, once in the hot block and once in `.cold_probe` at the end of `.text` (above `0x08040000`; `link.ld` asserts it). Sums are identical; the `cyc` ratio is the wait-state cost. The check fails if either function is not where it should be | Placement canary |

## Known gaps

- Not covered: the Sink's answer paths (`Sink::on_message` ships inlined into the driver; the `Fake`-env tests cover them on the host), the Black Box writes (`pdtrace`: the user's capture; `trace_body` only reads the ring), and the paths of [Coverage gaps](#coverage-gaps).
- Accepted gaps: none since 2026-12-16 (`zw_gaps` is empty). `pd::parse_vdm` and `pd::lookup_held`, the two accepted on 2026-12-13, are P-pinned (callees of the pinned `pd::Engine::on_message` and the `pd::Sink` paths). The baseline's cycle numbers for pd_codec and pd_sink are from before the pin and are unchanged; pd_sink's `zw` field reads the old `3/4` until its next `make perf-baseline` (pd_codec's `3/3` is current); the rule now needs `n/n` of every deadline check.
- Placement (since 2026-12-13): `tools/zw_hot.txt` decides what runs zero-wait (pins, then the code a `K2_PCPROF=2` profile sampled, hottest first; docs/dev/HANDOFF.md). A check whose code the profile did not sample may read `zw=0`; that is the list, not a slip. Pin it in the list (`P` line) if it has a deadline. `ws_slow` reads 0 on purpose. `systick::delay_*` is never placed: its timing is calibrated against flash speed.
- Goldens come from the host. A mismatch on the device is a finding about host versus target, not a flaw of the check.
- Code the shipping image inlines has no shipping place, so no check calls it ([Entry points](#entry-points)); the gate fails on a check that does. The gate's selftest step still lists functions inlined in shipping that run with wait states in the selftest image (`build-selftest/selftest_ws.json`, `[may read slow]` in `make perf-check`); 2026-12-13 that list holds what the shipping callees themselves inline, not selftest copies.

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

`K2_HOT_BLOCK=0` makes `K2_HOT_DATA` expand to nothing and drops the hot block and the ranked fill (the `K2_HOT_BLOCK_*` and `K2_HOT_FILL_*` regions of `link.ld`, filtered into `$(BUILD_DIR)/link_nohot.ld`) from the link; the gate skips its `hot` step for such a build and says so. The default is `1`. Give B its own `BUILD_DIR` and a distinct version label so it never overwrites or masquerades as C.

### Perf gate

`make hard-gate` ends with a `perf` step that guards against swings in the per-check cycle counts of the selftest image (`make perf-check` runs it alone). The step never flashes. It runs only when a K2 answers on the shell port of the K2 that `K2_DEVICE` selects, or of the only one (override with `K2_PORT`) and its `fw=` equals the version of the image the gate just built. Otherwise the step prints `SKIPPED (reason)`, and the gate summary repeats it under `*** SKIPPED`. Skip reasons: `unseeded` (no baseline yet), `no device`, `version mismatch`, `device busy` (another tool holds `/tmp/k2-device.lock`), `not built into this image` (the K2 runs the shipping image: flash `build-selftest/open_k2.k2`). The selftest image carries the version of `build/`, so a version match means "the selftest image of this tree".

- **Baseline**: `tools/perf_baseline.json`, per check the minimum `cyc` over the baseline runs, its `zw` and `zw_n`, and an optional `tol` (twice the run-to-run spread when that exceeds the class tolerance); `classes` maps each check to its [class](#classes); `zw_gaps` lists a deadline check's accepted out-of-window functions ([Known gaps](#known-gaps)). Class tolerance: deadline the larger of 1 % and 25 cycles, hot and canary the larger of 2 % and 50 cycles, io and cold none.
- **Measure**: 3 runs under the device lock, per-check minimum, compared with the baseline.
- **Fails on**: any `[FAIL]` row or a run that does not reach its summary line; a check that is `SKIP` or missing against the baseline (every class). Deadline: `zw` below `n` minus its `zw_gaps`, a `zw` count below the baseline's, or slower than baseline + tolerance. Hot and canary: a `zw` count below the baseline's (same `n`), or slower than baseline + tolerance. Io: a `zw` count below the baseline's, never on cycles. Cold: never on cycles or `zw`.
- **Notices (no failure)**: a check faster than baseline - tolerance (refresh the baseline), a check not in the baseline yet, a check that names another number of functions than the baseline, a check without a class (judged as hot), a cold or io check whose cycles moved past 2x either way. A baseline `zw` without `zw_n` (the old 0/1 flag, before 2026-12-13) is not compared.
- **The deadline tolerance** (1 %) holds because a deadline check's cycles move only when its code does: its bodies run zero-wait or in the pinned cold closure ([The selftest image](#the-selftest-image)), whose place does not follow other code. Before the pin (to 2026-12-15) unrelated commits moved `pd_codec` and `pd_sink` by up to 1.9 % and 1.4 %.
- **The 2026-12-15 refresh of `pd_codec` and `pd_sink`** (only those two) is allowed although neither code got faster: their old numbers carried the placement of the cold code of 1.4.2-910, which no build can reproduce, and the pin ends that. `ufcs_codec` and `systick` kept their 1.4.2-910 numbers.
- **Refresh**: flash the selftest image (`build-selftest/open_k2.k2`), then `make perf-baseline` (5 runs, minimum; refuses unless the device runs the built image and every run passes). It keeps `classes`, `zw_gaps` and `accepted` (one line per slowdown taken on purpose: build, check, reason) and names the checks that have no class; a new check gets its class by hand, with its body section (`K2_ST_BODY` for deadline and hot, `K2_ST_COLD` for io and cold; `tests/test_gate.py` checks they agree, and that each gap is still named by its check). Commit the file in its own commit, with the reason.
- **Check without a full gate**: `make gate` (or `make docker-build` then `make docker-build K2_SELFTEST=1`), flash `build-selftest/open_k2.k2`, `make perf-check` (`python3 tools/gate.py --perf-only`), then flash `build/open_k2.k2` back.
- The baseline is seeded from the device, not from the host: host `cyc` is 0. An `unseeded` file keeps the step at `SKIPPED (unseeded)`.
- Tests: `tests/test_gate.py` (parser, comparison, judging by class and gaps, skip paths, baseline refresh, the class map against the check bodies' sections, the entry-point check on synthesised `objdump` and `readelf` text, with synthesised `selftest` text and a fake serial runner and lock).
