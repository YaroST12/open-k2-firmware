# Optimization playbook

Status: **2026-12-31** — consolidated reference of every ROM (flash), RAM/stack, CPU/zero-wait-state, and protocol-latency optimization technique proven on `open-k2-firmware` (AT32F403A Cortex-M4F, PLL 240 MHz, core at 120 MHz by default and 240 MHz where a deadline or a page switch wants it, 256 KB zero-wait flash window `0x08000000..0x08040000`, 817,152 B app slot `0x08003800..0x080CB000`, 96 KB SRAM, bare-metal C++23, GCC 14 `arm-none-eabi`).

For work on this repo and on other small bare-metal Cortex-M targets. See [the doc index](../README.md), [how to work](HANDOFF.md), [roadmap](../ROADMAP.md), and [charger quirks](../features/CHARGER_QUIRKS.md) for living project docs.

---

## 1. Executive Summary

### Headline Results

| Wave | Baseline | Result | Delta | Scope |
|---|---|---|---|---|
| `size-50k` ROM campaign (`10a40b5f` -> `b6b3abfd`) | 813,224 B | 773,740 B | **-39,484 B** | Flags, `Env` devirt, member reorder, `get/put`, `diag` bytecode, `K2_BSS_OBJ` — zero feature, UI, or format changes |
| `size2-1224` follow-on (`5bf16675`) | — | — | **-3.1 KB** | Enum name count prefix, `math::min3`, scalar-first structs, `noinline` merges |
| Link-time `memset` zero-load join (`319f9396`) | 796,004 B | 794,852 B | **-1,152 B** | `tools/asm_memzero.py`, 567 sites, -48 B hot block (+56 B restored for 30 deadline sites in `87205162`) |
| Link-time cold-code outliner (`57a4f013`) | 803,164 B | 795,468 B | **-7,696 B** | `tools/asm_outline.py`, 4,644 sites -> 806 pieces, independently proved by `tools/outline_check.py` |
| `size-1230` / `1230b` micro-passes | 799,620 B | 798,904 B | **-716 B** | `K2_SIZE` (`-Oz` on 7 cold speed-file functions), shared `dec_digits`/`hex4`/`Recorder()`, 4 `noinline` winners |
| Zero-wait profile refresh (`0137d312`) | 18.6% idle / 34.8% Medium charger test busy | 14.2% / 29.4% busy | **-4.4 / -5.4 percentage points** | Fresh `K2_PCPROF=2` profile; `pd_codec` 32,117 -> 27,856 cycles, `pd_sink` 48,518 -> 45,101 cycles (+28 B image) |
| Charger-test wall time (1.4.3-790 `be5e88fe`, Baseus 140W, 48 V K2; 1.4.3-793 reads 5.8 / 29.3 / 45.3 s) | 15.1 / 64.9 / 95.7 s | 5.9 / 29.3 / 45.0 s | **-53% to -61%** | Light / Medium / Deep (Huawei/Samsung off); On: -50% to -54%. 15/15 runs identical verdicts |

> **Verification honesty note:** Individual commit deltas above are recorded on each commit's own base image; image sizes drift across feature additions, and two builds of identical source can vary by up to 4 B. Techniques marked "hardware-verified" were run on a real K2; host-tested-only items are noted explicitly.

### Portable vs. Part-Specific Techniques

- **Portable to any Cortex-M / bare-metal GCC target:**
  - Single-partition LTO (`-flto-partition=one`) + `-fipa-pta` + `-fno-tree-tail-merge` + split hot/cold compiler flags.
  - Link-time assembly passes with independent equivalence verification (`asm_memzero`, `asm_outline`).
  - All C++ source rules `R1..R10` (member ordering for Thumb-2 immediate offsets, single-load/store `memcpy` LE codecs, single-implementer devirtualization, `K2_BSS_*` zero-init elision, packed tables, bytecode/data tables, `K2_P` string packing + tail merge, ABI/code-shape patterns, surgical third-party slimming).
  - Zero-malloc 3-tier static memory architecture (`scratch` arena, linker `OVERLAY`, placement-new `StackArena`) and static + runtime stack verification.
  - Cooperative time-paced idle hook inside blocking peripheral waits.
- **AT32F403A-specific:**
  - 256 KB zero-wait flash window (`0x08000000..0x08040000`) where code past the boundary costs **3.1x** and table reads **1.3x**, requiring curated two-pass placement (`tools/zw_place.py`) and selftest address-side parity checks (`R7`).
  - Two-tier NVIC preemption layout (`PRIGROUP=0`, tier 0 vs. USB tier 4) and RAM-resident flash programming (`.ramfunc` with PRIMASK set).
  - Bootloader section invariants (`.isr_vector` `0x08003800`, metadata slots, app slot `0x08003800..0x080CB000`).

---

## 2. Compiler, Linker & Hot/Cold Build Partitioning (`Makefile`, `link.ld`)

### Working Flags (Measured)

| Flags | Makefile Variable | Measured Effect | Commit | Notes |
|---|---|---|---|---|
| `-Os -ffunction-sections -fdata-sections -Wl,--gc-sections` | `CFLAGS`, `LDFLAGS` | Baseline | — | Required prerequisite for section GC and placement |
| `-Wl,--sort-section=alignment` | `LDFLAGS` | Reduces alignment padding: **-508 B**, `.bss` **-256 B** | `dda1b967` | — |
| `-flto` / `-flto=auto -Os` | `LTO` | Global cross-TU shrinking | — | `NOLTO_OBJS` keeps `K2_NET` objects non-LTO because the linker `OVERLAY` selects their `.bss` by object filename |
| `-fmerge-all-constants` | `CFLAGS`, `LDFLAGS` | **-800 B** | — | Safe only when nothing compares the addresses of two distinct `const` tables |
| `-flto-partition=one` | `LDFLAGS` | **-3,180 B** | `980ef3d3` | Single-threaded link; lets IPA see the whole program |
| `-fno-schedule-insns2`, `-fno-partial-inlining` | `SIZE_FLAGS` | **-1,432 B**, **-804 B** | `980ef3d3` | Suppresses instruction scheduling and split-function bloat under `-Os` |
| `-fipa-pta` | `SIZE_FLAGS` | **-656 B** | `d3f7fdf1` | Points-to analysis over the single LTO partition |
| `-fno-tree-tail-merge` | `SIZE_FLAGS` | **-1,368 B**, `.bss -44 B` | `321f7356` | Stack unchanged. GCC's tree tail-merging creates extra shared-tail trampolines and register spills on Thumb-2 |
| `-flifetime-dse=1` | `CFLAGS` **and** `LDFLAGS` | Enables **-936 B** | `aa98d6ec` | **Correctness flag, not a size flag.** Keeps `memset` inside `StackArena::push` alive before placement-new (see `R4`) |
| `-Oz -fno-reorder-blocks -fno-caller-saves -fno-if-conversion -fno-tree-dominator-opts -fno-tree-loop-im -fno-move-loop-invariants -fno-optimize-sibling-calls -fno-inline-functions -foptimize-strlen` | `COLD_SIZE_FLAGS` | `-fno-*`: **-6,708 B** (`aa804b54`); `-Oz`: **-124 B** text / **-14.8 KB** hot block (`dda1b967`); `-foptimize-strlen`: **-124 B** (`dda19c4a`) | `aa804b54`, `dda1b967`, `dda19c4a` | Applied to every C++ file NOT in `tools/speed_files.txt` and not a speed object |
| `--param=sra-max-scalarization-size-Osize=64 --param=uninlined-function-insns=0` | `COLD_SIZE_FLAGS` | **-1,080 B**, then **-352 B** with the second at 0 | `9fc430fd`, `e0c9728a` | — |
| Same cold flags on `littlefs` and `qrcodegen` | `LFS_OBJS`, `QR_OBJS` | **-224 B** | `0df31970` | TinyUSB left at default flags |
| `--param=large-stack-frame=256 --param=large-stack-frame-growth=100` | `STACK_PARAMS` | +780 B flash, **-500 B worst stack** | — | Deliberate flash-for-stack trade at LTO link |
| `-Wframe-larger-than=1024 -Wstack-usage=1024` | `LDFLAGS` | Hard frame cap (`FRAME_MAX = 1024`) | — | Frames only exist after LTO, so the diagnostic names the merged function |
| `-fno-math-errno` + `-Wl,--wrap=sqrtf` | `CFLAGS`, `LDFLAGS` | Single `vsqrt.f32` instruction | `fe01c3e8` | Prevents `libm` wrapper from pulling in `_malloc_r` |
| `-Wl,--wrap=__aeabi_ldivmod,--wrap=__aeabi_uldivmod` | `LDFLAGS` | **~-968 B** libgcc | `fe01c3e8` | Paired with `include/k2/core/math_opt.hpp` and linker map gate |
| `src/core/tiny_libc.cpp` | — | Smaller cold string ops | `fe01c3e8` | `memcpy`, `memmove`, `memset` stay newlib's optimized routines |

### Split Hot/Cold Compilation Tiers

Never optimize an entire MCU binary with one `-O` flag:

1. **`HOT_MATH_O3_OBJS` (`-O3`):** `adc_calc.o`, `power_calc.o`, `fastcharge_classify.o` (+748 B total, measurable DSP/math loop gain).
2. **`HOT_MATH_O2_OBJS` (`-O2`):** `battery.o`, `dpsniff.o` (note: `-O3` on `dpsniff.o` bloated flash by **+9 KB** (speed not measured)).
3. **`tools/speed_files.txt` (`-Os`):** Hot-path files stay at `-Os`. Add any new latency-critical file here; prune cold ones (e.g., dropping `sweep.cpp` saved `-48 B` in `2e16404d`).
4. **Cold objects (`COLD_SIZE_FLAGS`):** Everything else compiles with `-Oz` + the aggressive `-fno-*` density set.

#### GCC 14 Pitfall: Per-Function `[[gnu::optimize("Oz")]]` (`K2_SIZE`)

In `fa3ba46a`, marking individual cold functions inside `-Os` speed files with `optimize("Oz")` revealed a subtle GCC 14 behavior: **GCC refuses to inline `-Os` callees into an `-Oz` caller**. Marking all 135 cold functions inside speed files *grew* the image by **+604 B**. Only marking the 7 functions that shrank net of outlined callees saved **-228 B**. Always measure per-function `optimize(...)` attributes individually.

### Linker Map Invariants (Hard Gate)

`tools/gate.py` step 4 (`FORBIDDEN_MAP`) fails the build if any of the following symbols appear in the link map:
- `malloc`, `operator new`, `__cxa_*` (zero heap, zero RTTI/exceptions/guard overhead).
- `__aeabi_ldivmod`, `__aeabi_uldivmod` (64-bit libgcc division).

### Rejected Compiler Flags (Do Not Retry Without a New Reason)

The flags below come from several sweeps on different base images: some on the whole image (`EXTRA_CFLAGS` and `EXTRA_LDFLAGS`, `BUILD_DIR=build-probe`), some on the cold objects only (Makefile comment at `COLD_SIZE_FLAGS`, which also lists the last sweep of 35 cold flags, best -104 B). The size-50k sweep took a flag only above **-150 B**. A new flag needs a green full `make gate` (stack, hot block, selftest variant):

| Flag | Measured Delta | Reason Rejected |
|---|---|---|
| `-fno-expensive-optimizations` | **+8,884 B** | Major regression |
| `-fno-thread-jumps` | **+7,168 B** | Major regression |
| `-fno-store-merging` | **+6,596 B** | Major regression |
| Section anchors (`-fsection-anchors`) | **+5,600 B** | Measured only; cause not looked into |
| `-fno-cse-follow-jumps` | **+4,468 B** | Major regression |
| `-fno-ipa-ra` | **+3,872 B** | Loses register-save elision across calls |
| `-fno-ipa-cp` | **+3,000 B** | Loses constant propagation wins |
| `-fno-ivopts` | **+2,900 B** | Loses induction-variable optimization |
| `-fno-tree-switch-conversion` | **+2,848 B** | Replaces compact lookup tables with branches |
| `-fno-tree-forwprop` | **+2,780 B** | Major regression |
| `-fconserve-stack` | **+2,200 B** (-220 B stack) | Poor trade vs. manual `noinline` / `const&` |
| `-fno-jump-tables` | **+2,100 B** | Major regression |
| `-fno-rerun-cse-after-loop` | **+2,100 B** | Major regression |
| `-fno-tree-loop-optimize` | **+1,816 B** | Major regression |
| `-fira-region=all` | **+1,480 B** | Regression |
| `-fno-tree-sink` | **+1,420 B** | Regression |
| `-fno-ira-hoist-pressure` | **+1,328 B** | Regression |
| `-fno-inline-functions-called-once` | **+1,300 B** (-340 B stack) | Reserve ONLY if stack budget gets critical |
| `-fno-tree-ter` | **+1,100 B** | Regression |
| `-fno-code-hoisting` | **+1,032 B** | Regression |
| `-fno-tree-ch` | **+996 B** | Regression |
| `-fira-algorithm=priority` | **+892 B** | Regression |
| `-fno-ipa-sra` | **+680 B** | Regression |
| `-fno-split-wide-types` | **+624 B** | Regression |
| `-fno-tree-coalesce-vars` | **+400 B** | Regression |
| `-fno-inline-small-functions` | **+392 B** | Regression |
| `-flive-range-shrinkage` | **+368 B** | Regression |
| `--param=case-values-threshold=3` | **+212 B** | Regression |
| `--param=early-inlining-insns=4` | **+8 B** | No gain |
| `-fno-split-paths`, `-fno-hoist-adjacent-loads`, `-fno-ipa-bit-cp`, `-fno-shrink-wrap`, `-fno-align-functions`, `-fdevirtualize-at-ltrans`, `-fno-tree-loop-distribute-patterns`, `-fira-region=one` (-56 B), `-fira-loop-pressure` (-108 B) | Within ±170 B | Below 150 B bar / noise |
| `-fno-tree-ccp`, `-fno-tree-pta`, `-fno-ipa-pure-const`, `-fno-tree-vrp`, `-fno-gcse`, `-fno-tree-pre`, `-fno-ssa-phiopt`, `-fno-peephole2`, `-fno-tree-dse`, `-fno-crossjumping` | Larger or <100 B | Below bar |
| `-fno-tree-sra` | Flash overflow | Explodes struct copies |
| Global inline limits (`max-inline-insns-single/auto`, `inline-unit-growth`, `-finline-limit`) | Regressed | Worse than targeted `noinline` |

`-Oz` on the cold functions of the speed files was tried function by function: see the pitfall above.

---

## 3. Custom Link-Time Assembly Passes (`tools/ltoas/as`, `tools/link_as.py`)

GCC LTO invokes `tools/ltoas/as` on the final link-time `.s` assembly stream. `tools/link_as.py` intercepts that stream and runs two deterministic, verified passes before invoking the real GNU assembler.

### Pass 1: `tools/asm_memzero.py` (`319f9396`, `87205162`)

- **Problem:** 567 of 843 `memset` calls are struct clears (`movs r1, #0 ... bl memset`), paying 2 B per site for `movs r1, #0`.
- **Transform:** Rewrites matching pairs into `bl k2_memzero`, a 6 B helper pinned in `.text.k2_memzero` inside the hot block (`movs r1, #0; b.w memset`).
- **Safety rules:** Joins only when nothing between reads/writes `r1` and no referenced code label lies between (GCC's tail merging jumps into three such sites; they are skipped). Fails the link if 0 matches occur (catches toolchain drift).
- **Measured:** **-1,152 B** (`796,004 -> 794,852 B`), hot block **-48 B**.
- **Deadline exemption (`87205162`):** Skips `P` (deadline) functions in `tools/zw_hot.txt` and their lambdas (30 sites, 561 -> 531 joined, **+56 B** flash) because the added taken `b.w` hurt cycle counts inside PD codec functions (`decode_pdo`, `decode_rdo`, `parse_vdm`).

### Pass 2: Cold-Code Machine Outliner `tools/asm_outline.py` (`57a4f013`, `be5e88fe`)

GCC has no Thumb-2 machine outliner (unlike LLVM's `-moutline`). `asm_outline.py` implements one deterministically over the cold assembly text:

- **Three extracted shapes (all straight-line code -> `k2_outlined_<hash>`):**
  1. `sequence` -> `bl piece` (piece ends in `bx lr`).
  2. `sequence, bl f` -> `bl piece` (piece ends in `b.w f`, or `bx rN` for `blx rN`; `f` returns straight to caller).
  3. `sequence, return` -> `b.w piece` (piece ends in the return or tail call).
- **Soundness invariants:**
  - `LR` is saved on every path reaching the site and dead afterwards. No piece names `LR`.
  - `SP` is read-only inside pieces (callers' frames are unchanged because `bl`/`b` push nothing), except the terminal `pop` of a return piece.
  - Condition flags are preserved across `bl`, `b`, and `bx`. `IT` blocks move whole or not at all.
  - Zero PC-relative instructions (no local labels, literal loads, `adr`, or branch tables).
  - Never spans a referenced label.
- **Exclusions (`Rules.reason`):** `tools/zw_hot.txt` + lambdas, ISR and fault closures, RAM and hot-block code, functions containing inline asm, boot code, timed drivers/PD code (`TIMED`), and every function measured by selftest (`tools/outline_keep.txt`; `gate.py` flags missing names).
- **Guards & bisect:** Fails link if fewer than `MIN_SITES = 2500` sites match. `make docker-build K2_OUTLINE=0` disables the pass cleanly for bisecting.
- **Measured:** **-7,696 B** (`803,164 -> 795,468 B`, 4,644 sites -> 806 pieces of 7,500 B). Build overhead: ~9 s (134 s -> 143 s full build). Verified on hardware (`be5e88fe`: 15/15 charger-test runs identical).
- **Independent equivalence proof (`tools/outline_check.py`):** Shares **zero code** with `asm_outline.py`. Runs on every link (~7 s), disassembles the linked ELF, inlines every `k2_outlined_*` piece back into all 3,861 functions, compares against the compiler's original assembly, and fails the build on any mismatch.
- **Debugging a fault inside `k2_outlined_<hash>`:** A piece has no source line. If it ends in `bx lr`, decode the saved `LR` to find the exact call site. If it ends in a jump or return, it may have been entered by `b.w` and `LR` says nothing about the site; search `arm-none-eabi-objdump -d` for `k2_outlined_<hash>` to list the few candidate sites.
- **Intentionally un-taken headroom:** `sp`-modifying epilogues (~400 B) and literal loads in pieces (~100 B) are deliberately left out because allowing them would weaken what `outline_check.py` can prove.

---

## 4. Mechanical C++ Source-Level Rules (`R1..R10`)

These rules are written to be auditable both by humans and by automated tools (such as `tools/decision_audit.py`).

### R1 — Member Ordering by Access Width & Heat
- **Why (Thumb-2 ISA):** 16-bit load/store encodings reach offsets `< 32` (byte), `< 64` (halfword), and `< 128` (word). Up to `4095` takes a 32-bit instruction; past `4095` forces an extra `add`.
- **Transform:** Order members `bool`/`uint8_t` first, then `uint16_t`, then `uint32_t`/pointers, then arrays and large sub-objects last. Within each width group, put the most used fields first, by the number of accesses in the linked image. Reorder constructor initializer lists to satisfy `-Wreorder`.
- **Measured:** `UiContext` + sessions **-3,072 B** (`fcd4ed2a`); `Runner` **-2,500 B** (`3eed2785`); `k2::Ui` **-1,380 B** (`bf139f0c`); pages & USB state **-760 B** (`315a5f57`); CT & cards pages **-632 B** (`c506d544`); `Sink`/`Interrogate`/`Analyzer`/`fusb302` **-568 B** (`5c2af0b2`); `Card` & `Input` **-328 B** (`6efb1541`); `Store`/`Replay`/grids **-248 B** (`8103ba23`). A second pass by access count over structs already ordered by width: **-5,124 B** in six commits (`321875ee`, `6c872c18`, `8d21f4c5`, `81edf645`, `81c08f7b`, `2db366a0`).
- **Traps:** Never reorder format-locked structs (wire replies, saved records, overlay mirrors). `LcdSnapshot` must match `flash::Stats` field order because `K2_COPY_RUN` checks only byte length, not field order. Keep `Ui::pages_` last (destructor order and arena `static_assert`s).
- **Verify:** `sizeof` / `offsetof` `static_assert`s unchanged; module host tests.

### R2 — Single Unaligned Load/Store for Little-Endian Wire Fields
- **Transform:** Replace byte-shift assembly (`b[0] | b[1] << 8`, `p[0] = v; p[1] = v >> 8`) with `k2::le::get16/get32/put16/put32` (`include/k2/chargertest/le_bytes.hpp`), which wraps a 2- or 4-byte `__builtin_memcpy` (single unaligned `ldr`/`str` on Cortex-M4). Use C++23 `if consteval` to retain byte shifts for `constexpr` callers.
- **Measured:** `put16`/`put32` across 14 files **-760 B** (`ae2076ea`); `get16`/`get32` (26 helpers) **-472 B** (`7b95b73b`); charger-test codecs **-400 B** (`f1d70f3b`); stream **-188 B** (`ebddd649`); diag **-88 B** (`a95919a2`).
- **Traps:** Little-endian only (`static_assert`ed). Leave big-endian fields as shifts and compile-time-only helpers (e.g., `usb_webusb.hpp` `detail::put16`) in byte form.

### R3 — Devirtualize Single-Implementer Interfaces (`EnvT` Pattern)
- **Transform:** If an abstract interface has exactly one implementer outside `tests/`:
  - *Template/alias style:* On `__arm__`, macros `K2_<X>_ENV_VIRTUAL`, `_PURE`, `_OVERRIDE` expand to empty and `using EnvT = <Impl>;`; engine holds `EnvT&`. Host builds retain `virtual ... = 0` for test fakes (pattern in `include/k2/pdspec/engine.hpp`).
  - *Forward-declaration style:* `#ifdef __arm__` plain declarations implemented as forwards in the single `.cpp` (`ringlog::Io`, `fs::BlockDevice`, `dbg::Probe`, `ufcs::HsPins`).
- **Measured:** `pdspec` **-1,640 B** (`12279b15`); `fc` **-988 B** and main-loop stack `7,464 -> 6,516 B` (`fc81ba44`); `charger_test` **-644 B**, `.bss -8 B` (`0f2227ad`); `twin` **-280 B** (`999d6b01`); `ProbeEnv` + reorder **-912 B** (`94edd436`); `Probe`/`HsPins`/`BlockDevice`/`Io` (with `9f3f8f57`) **-1,700 B** (`858f719c`).
- **Traps:**
  - **Base-calls-override bug:** No default method in the base interface may call another method the implementer overrides. Without `virtual`, ARM executes the base method while host tests pass!
  - Update `tools/stack_depth.py` `INTERFACES` (now empty: direct edges appear in GCC's call graph) and **update mangled names in `tools/zw_hot.txt`** — `fc81ba44` silently dropped `ufcs_send`/`ufcs_recv` out of the hot block when signatures changed.

### R4 — Zero-Init Elision (`K2_BSS_INIT`, `K2_BSS_ZERO`, `K2_BSS_OBJ`)
Defined in `include/k2/core/bss_zero.hpp`. On host they are `= v`, `= {}`, and `Type name`. **On ARM, `K2_BSS_INIT(v)` and `K2_BSS_ZERO` expand to nothing, and `K2_BSS_OBJ(Type, name)` is `union { Type name; }` so no constructor runs.**
- **Valid storage ONLY:** (a) `.bss` objects constructed once at boot after reset clears `.bss`, or (b) UI pages constructed inside `StackArena::push`, which `memset`s the slot. Bias small enums/IDs by `+1` so `0` means "none" (`requested_rotation_`, `conn_lock_`).
- **Measured:** `Ui`/sessions/`Runner` **-268 B**, `_sub_I_65535_0.0` `1,908 -> 1,652 B` (`9f646e6c`); page slots zeroed **-936 B** (`aa98d6ec`); 20 pages **-420 B** (`f0dfca1e`); `Store` & `ListView` **-136 B**, `_sub_I_65535_0.0` `1,636 -> 1,500 B` (`f2e7f77b`).
- **Large structs outside zeroed storage** (built again at run time, or on the stack): `zero_all(this);` first in the constructor body, then the non-zero members: **-816 B** (`8a0a24ea`, `f0ee334e`), checked by `CLEARED(T)` in `tests/test_bss_obj_zero.cpp`.
- **One non-zero default puts the whole `constinit` object in `.data`**, with its full image in flash: 1,568 B (`fff025f8`), 804 B (`59c81173`).
- **Critical traps (real bugs caught):**
  1. **Silent non-zero defaults:** `result_family_` (`-1`) shipped as `0` on ARM (`9f646e6c`, fixed `4afba5aa`) while all host tests passed. Write non-zero defaults as plain `= v`. Watch enums whose default enumerator is non-zero (`FooterTone::Info == 1`).
  2. **`-flifetime-dse=1` coupling:** Without `-flifetime-dse=1` in **both** `CFLAGS` and `LDFLAGS`, GCC deletes `StackArena::push`'s `memset` as a dead store before construction, leaving the previous page's garbage bytes in ARM memory while host tests stay green. Guarded by `tests/test_bss_zero.py`.
  3. **No `#ifdef __arm__` control-flow elision:** `9f646e6c` skipped pushing `Home` inside `Ui::Ui()` on ARM only; `init()` called `current()` on an empty arena and crashed 90 ms after reset before USB initialized, with every host test and old gate green (fixed `bf2e7175`). Both targets must execute the same control flow.
  4. **`K2_BSS_OBJ` requirements:** Must be trivially destructible, non-virtual, and construct to all-zero bytes. **Never apply to** `StrBuf<N>`, `ActionCell`, `ProgressBar`, `ResultGrid`, `BarModel`, `WindowBar`, `ufcs::Tuner`, or `charger_journal::Journal`. The union deletes the owner's implicit default constructor on ARM; add `#ifdef __arm__ Owner() {} #endif` (e.g., `list_view.hpp`).
- **Verify:** Add `ZERO(Type);` to `tests/test_bss_obj_zero.cpp`, grep non-zero `K2_BSS_INIT`, run `make boot-emu` (executes the linked ARM ELF in a CPU emulator), and check `nm -S` for `_sub_I_65535_0.0`.

### R5 — Packed `constexpr` Table Rows & Bitfields
- **Transform:** Order fields by size, pack small values into whole-byte bitfields, provide a `consteval` constructor that preserves semantic argument order and range-checks values, and `static_assert(sizeof(Row) == N)` under `__arm__`. Take a smaller, slower table when the loop is no longer hot (e.g., a 16-entry nibble CRC-32 table with two lookups per byte instead of 256 entries).
- **Measured:** `CheckDef` (8 B) & `CapsWord` (12 B) **-384 B** (`6f3206c1`); 3 B icon rows **-284 B** (`005e17f4`); nibble CRC-32 **-940 B** flash / **-960 B** hot block (`7515bf57`).
- **Trap:** Undersized bitfields truncate silently — `weight : 3` turned `10 -> 2` and `20 -> 4` until fixed in `668e702a` (`weight : 5`, caught by `test_pd_spec.py`).

### R6 — Data-Driven Tables & Micro-Bytecode
- **Transform:** Collapse repetitive `switch`/`if` chains into `constexpr` tables + one loop:
  - Flat protocol replies: `kPack<K2_F(T, member, wire)...>` with `Writer::fields` / `pack_out` (`src/core/remote_proto.cpp`).
  - Validators: `{min, max, flags}` rows (`validate_ops`).
  - Structured text builders: micro-bytecode interpreted by `emit_prog` (`src/pd/diag.cpp`, `src/pd/diag_screen.cpp`).
  - Self-counted enum name runs: `Run::make` prepends the count byte and lookup takes `(index, run)` so `index` stays in `r0`, removing 2–6 B of setup at 119 call sites (**-336 B**, `6947771d`).
- **Measured:** `diag` title/note programs + `draw_opp_slot` **-556 B** (`a43c0637`); `pdspec` caps rules **-532 B** (`6e754024`), chip tables **-476 B** (`4662c8d9`), aim/band/check **-304 B** (`66a0f706`); `kPack` + out-of-line `Writer` **-328 B** (`6a39badf`), flat replies **-200 B** (`9e77f70c`); CT reasons **-216 B** (`027a1538`); legacy plan levels **-144 B** (`0235f060`); `diag_screen::note()` **-112 B** (`406d6cf4`); sub-op validators **-72 B** (`7709f03d`).
- **Traps:** In bytecode with `OP_END == 0`, no operand may be `0` (`OP_IF_SKIP` uses conditions `1..9`; a `0` truncated strings early). Update tests that scrape old `switch` blocks from source so they don't silently pass checking zero cases (`998b7317`).

### R7 — Variant Codegen Parity (`[[gnu::noipa]]`)
- **Problem:** The `K2_SELFTEST=1` step (full `make gate` only) requires every function out of line in both `build/` and `build-selftest/` to lie on the same side of `0x08040000`, and every function a check calls directly to have the shipping size.
- **Transform:** Apply `[[gnu::noipa]]` to the single diverging function (`k2::i2c::read`: 96 B vs. 92 B, `c0e73e6f`). When a caller changes size because shipping keeps a value in a register across a call, annotate the **callee** (`TxOkGate::hold`, not `Sink::tick`). Diagnose by diffing `objdump --disassemble=<name>` of both ELFs.

### R8 — Packed Strings (`K2_P` / `k2_strpack`) & `K2LOG`
- **Pick the form that also saves the code around the text:** several pieces are one `StrBuf::fmt<"...">` call (**-1,968 B** `435d6991`, **-848 B** `ca0db8ba`); enum to text is `strpack::names<>` / `texts<>`, no switch and no pointer array (**-2,404 B** `b8ea2add`); a literal argument is `K2_R("...")`, a 16-bit reference (**-1,296 B** `0f54fce1`, **-448 B** `9dc81024`).
- **Logging:** `K2LOG` emits `msg#<id> args` — format strings **never enter flash** (`include/k2/core/log.hpp`).
- **UI/Text strings:** `K2_P("...")` / `K2_PSV` encoded by `tools/strpack.py` into a 155-rule 1-byte BPE table + 510-entry phrase dictionary (full: two escape bytes x 255 slots). On ARM, `.k2_strpack` is `SHF_MERGE|SHF_STRINGS` (align 1), giving free suffix tail-merging.
- **Measured:** Phrase dictionary **-2,504 B** (`2fe3c6c6`); tail merge **-1,176 B** (`707b20a5`). At `b6b3abfd`: 2,196 strings (`32,488 B` plain) -> `15,276 B` merged + `2,350 B` tables (**45.7% saved**).
- **Traps:** Host builds leave the section unmerged so `check_whole` catches pointers into the middle of packed strings. `strpack::Reader` is `static_assert`ed to 16 B on ARM (stack discipline). `tools/check_strings.py` fails unwrapped literals unless marked `// k2-plain: <reason>`.

### R9 — Code Shape, ABI & Micro-Patterns
- **Multi-caller `[[gnu::noinline]]`:** Extract one copy of a **cold** body inlined into two or more callers (29 bodies **-712 B** `3bced5f4`, `eafee7c7` **-480 B**), never of one that hot code calls (`c0d9bbff` saved 264 B and cost 6 % of two hot paths, see section 6). Never mark single-caller helpers `noinline` (39 of them cost **1,304 B**, `8fe52a02`).
- **`[[gnu::noinline]]` on constructor *declarations*:** Put the attribute in the header and `T::T() = default;` in one `.cpp`. On the definition alone, GCC ignores it for constructors (**-1,360 B** `120584b9`, **-364 B** `f28fd6ae`, **-232 B** `01842806`).
- **Pass structs `> 16 B` (4 AAPCS registers) by `const&`:** Even to private helpers (`79cc4913` **-528 B**, `ac5931a5` **-488 B**).
- **`alignas(4)` on small all-byte structs copied/returned by value:** With 1-byte alignment, GCC reconstructs them byte-by-byte. Label `Strip` **-456 B** (`676feb1a`), `Event`/`Target`/`Ledger` **-344 B** (`7a917244`). Verify `sizeof` doesn't grow arrays/records.
- **Avoid heavy `std::` / `initializer_list` patterns:**
  - Plain insertion sort instead of `std::sort` for small lists (**-400 B**, `c74e1663`: `std::sort` pulled 466 B of clones for one call).
  - `math::min3(a, b, c)` instead of `std::min({a, b, c})` (**-80 B**, `124d11e1`: initializer lists spill args onto the stack).
- **Fold common paths & plumbing:** Shared `dec_digits`/`hex4` (**-176 B**, `9ea8d31e`); handlers returning `int32_t` into one `finish_reply` + in-place requests (**-936 B**, `cb06a038`); `K2_COPY_RUN` for matching adjacent spans (**-156 B**, `7d2b3f39`); `constexpr bool kForm = false` on ARM + `[[no_unique_address]]` for host-only fields (**-320 B**, `943840e5`).
- **Single `constinit` state struct per module:** One base register, fewer literal-pool words (`fusb302` **-1,628 B**, `518dbea8`).
- **Fixed-address gaps:** constant tables fill the gaps of the boot layout in `link.ld`: **-3,992 B** (`4d75fa8d`), 1,280 B went back in `415120e9`; both gaps are full.
- **Font compression:** RLE nibble tokens (`18,188 -> 12,459 B`, `41d932d9`) + one 32-bit word per glyph with direct ASCII indexing and shared glyph bytes (**-1,000 B** `aad22652`, **-640 B** `ca84b7b4`).
- **Trap:** Renaming/changing signatures breaks mangled entries in `tools/zw_hot.txt` (`P` fails gate; `H` drops silently!). Also check `make stack-report` when adding `noinline` (`shell_hw::poll` had to become `noinline` at `+72 B` in `0a7900da` to keep its frame out of every page paint).

### R10 — Surgical Third-Party Slimming & Feature Gating
- Compile out unused library code behind one define, documented in `K2_PATCHES.md`, and run host tests **with** the slim define enabled:
  - `LFS_K2_SLIM`: **-484 B** (`340d81aa`) — drops user attrs, `O_EXCL`, `SEEK_CUR/END`, mid-file overwrite, mixed r/w handles.
  - `-DK2_QR_SLIM`: **-712 B** flash, **-270 B** hot pins (`26da21db`) — `Ecc_LOW`, versions 1..25, byte/alphanumeric, one segment.
- Feature-gate lab/diag code off in shipping builds (`K2_LAB=0` saves **~24 KB**, `58ee3f5b`; `K2_PDSTRESS`, `K2_NET`, `K2_LOOPPROBE`, `K2_OPPO_PROBE`, `K2_HOST_REPORT`, `K2_SELFTEST`).

---

## 5. RAM & Stack Optimization (Zero-Malloc Architecture)

### Memory Map (`link.ld`, 96 KB SRAM)

Low -> high: `.data` (+ `.ramfunc`) -> USB-mode `OVERLAY` (`.mode_net`/`.mode_sniff`/`.mode_trans`) -> `.bss` -> `.noinit` (the bootloader zeroes RAM below `0x20000660`) -> 128 B `.stack_guard` (MPU no-access) -> **PSP stack** (thread mode: **everything `.bss` leaves**) -> **MSP stack** (`_msp_size`: 2-tier nested ISRs + fault handler).

Every byte cut from `.bss` adds directly to PSP stack headroom.

### Three-Tier Static Lifetime Model

1. **Per-call transient buffers -> `k2::scratch` (`3,432 B`, 8-aligned, `include/k2/core/scratch.hpp`):**
   - RAII `scratch::Lease("tag")`, `scratch::as<T>()` / `make<T>()`, main loop only, single holder at a time, traps with `[SCRATCH]` on re-entry.
   - Saved `ripple` 1,024 B (`237ea98e`), host report 536 B (`9493722d`), `fctrig` reply capture 585 B.
   - **Rule:** Never hold a lease across an LCD/SysTick idle hook that could lease again.
2. **Exclusive USB-mode buffers -> linker `OVERLAY` (`mode_ram::claim(Tenant)`):**
   - No initializer; construct after claiming; an idle owner gives the region up (`set_yield`), a live one refuses. Note: `arm-none-eabi-size` counts the overlay once per tenant.
3. **Active UI page + menu chain -> `StackArena` (`include/k2/ui/page_arena.hpp`):**
   - Sized to `kLargestBase + kLongestMenuChain` with worst-chain `static_assert`s. `memset`s slot on push (requires `-flifetime-dse=1`).
- **Filesystem/journal sizing:** `LFS_NO_MALLOC`, `LFS_NAME_MAX 40` (stack `lfs_info` is 41 B instead of 256 B), 256 B caches, 16 B lookahead.

### Highest-ROI Stack Remedies (Measured)

| Remedy | Measured Effect | Commit |
|---|---|---|
| Pass 156 B `Input` by `const&` | `poll_impl` 632->576, `runner_tick` 496->336, `finish` 352->32, `next` 208->48 B | `6081fe71` |
| Move big local (`~520 B` step list) into `[[gnu::noinline]]` helper that returns before deep call | Removed from `exchange_once` frame | `64732a8c` |
| `[[gnu::noinline]]` on LTO-inlined callee | `runner_tick` 1,048->456 B | `97413650` |
| `noinline` rare Twin learners/reload | `Ui::tick` 1,040->808 B | `d8c57c45` |
| Stream text in 80 px windows (never full-width row buffer) | `gfx_text` 1,204->884 B, `HomePage::update` 2,732->2,476 B | `e5fbd5bd` |
| Defer TinyUSB MSC `READ10` to top of main loop (no render inside callback) | Worst depth 5,192->4,796 B | `7146453b` |
| Keep FS writes out of LCD/SysTick idle hooks (`transcap::sample()` only; flush in `poll()`) | Removes `Store::save` 440 B + ~2 KB littlefs commit path from deepest chains | `5ccf92a2`, `c42d4cc2` |
| `noinline` builder + single `Card` on save path | `save_card` depth 3,276->2,908 B | `1826a54a` |

### Stack Verification Tools

- **Static:** `tools/stack_depth.py` parses GCC `-fcallgraph-info=su,da` output plus `RESOLVE` rules for indirect calls (page virtuals, callbacks, hooks) and exact `NVIC_SetPriority` tier lines. Fails if any indirect call on the worst path is unresolved or a priority write is unmapped.
- **Runtime:** Both stacks are painted `0xA5A5A5A5` at reset; `[SYS] Heartbeat` reports `stack_free=` / `msp_free=` every 2 s (`< 1,024 B` warns `[STACK] low`).
- **Peak localization:** `K2_STACKPROBE=1` (+128 B text, +16 B `.bss`) samples PSP/PC/LR in SysTick at 1 kHz; resolve with `addr2line`.

---

## 6. CPU, Zero-Wait Flash Placement & Real-Time Performance

### Zero-Wait Flash Window (AT32F403A)

Code/rodata below `0x08040000` executes at 0 wait states; past `0x08040000` runs **3.1x slower for code** (`ws_fast` 42,173 vs. `ws_slow` 128,936 cycles) and **1.3x slower for table reads** (`rd_fast` 42,252 vs. `rd_slow` 53,718 cycles). Code from SRAM is **2.7x slower** than the window (`ws_ram` 114,864). Moving one kernel accidentally across `0x08040000` jumped `check_fpu_sqrt` from `5,474` to `13,308` cycles.

- **Two-pass placement (`tools/zw_place.py`, `tools/zw_hot.txt`):**
  1. `P` pins (FUSB302 I/O & IRQ, PD codec/timers, fast-charge edges, UFCS keep-alive, littlefs read, QR encoder) + tier-0 interrupt closure + lambdas.
  2. Hot read-only tables (fonts, icons, `K2_HOT_DATA`, ISR-read rodata).
  3. `H` entries sorted by **profile samples per byte**, filling up to `0x08040000`; the coldest would spill past the window, and an H entry that does fails the gate (cut the list; it stands at 165.5 KB of H lines).
  4. `.cold_probe` canary verified past `0x08040000`.
- **Keep the profile fresh:** On `0137d312`, an old profile left 9.5% of live samples unplaced. Refreshing via `K2_PCPROF=2` + `tools/zw_workload.py` + `tools/zw_plan.py list --keep-pins`, merged with the old list (a new profile alone was taken back twice), cut main-loop busy time by **4.4–5.4 percentage points** and `pd_codec` by **13.3%** (`32,117 -> 27,856` cycles) for **+28 B** flash.
- **Deliberately cold:** `systick::delay_us/delay_ms` (nop loops tuned at wait-state speed), boot/init, error/recovery (`K2_COLD`), and whole large fonts.

### FPU & Fast-vs-Shared Integer Math

- `fpv4-sp-d16` single-precision only; **zero `double`** in `src/` or `include/k2/`.
- No 64-bit division (`math_opt.hpp` uses hardware 32-bit div when possible, `noinline` `__builtin_clzll` shift-subtract otherwise).
- **Speed/size split lesson (`8fa17561`):** Sharing a single out-of-line 64/16 divide (`c0d9bbff`) regressed `power_calc` **+6.1%** (`29,019 -> 30,779` cycles) and `pd_sink` **+6.6%** (`48,382 -> 51,558` cycles) on hardware. Restoring inline `math::div_u64_u16_fast` for `power_calc` and letting the compiler place `send_epr_enter` recovered **29,019** and **48,566** cycles for **+148 B**.

### LCD DMA, Cooperative Service & Paint Economy

- SPI3 at 30 MHz (`APB1 / 4`; 60 MHz on the Ripple page only), DMA2 ch2 fed from a queue (`wire_queue.hpp`, 32 runs, `da604f1d`; 704 px since `5da5bbbe`): stream calls copy and return, so the CPU composes while the wire runs. The build with the queue read 23 to 47 % less page time on every page but one. Black over known black never reaches the wire (`black_map.hpp`).
- **`ServicePacer` idle hook:** Stream calls and queue waits check elapsed time (`1 ms`) instead of pixel counts and invoke `usb::service()` + `mainloop::idle_hook()` (non-nesting). Cut PD service gaps during screen paints from **46–48 ms -> ~1.2 ms** (`0ffa8c7d`). Everything called from the hook must be fast, lease-free, non-painting, and non-flash-writing.
- Time-sliced paints (`kPassUs = 8,000 us`), `<= 1.02x` overdraw, opaque pages skip full-screen clear (-57,600 px), partial dirty repaints (e.g., arrow dim/lit repaints 45 px instead of full slot, `d0499d46`).

### Protocol & State-Machine Wall-Time Optimization

On `be5e88fe` (48 V K2, Baseus 140W, 15/15 identical verdicts), charger tests dropped by **50–61%** without altering verdicts by applying real-time engineering rather than micro-tweaks:
- Overlap timers with existing waits (e.g., HVDCP timer during attach settle; enter UFCS in first wait; pump START journal between UI ticks).
- Close rows early on conclusive flat/no-response evidence instead of burning full worst-case timeouts.
- Skip redundant asks when the current contract/identity already proves the answer (e.g., 3 A cable read `a776b2f7`; keep answered EPR list across re-entry `235e0769`).
- Poll `Runner` between the 20 ms UI ticks while active (`dc08f852`); such a poll may end a wait, never judge a fault.
- Give every early ask a net: refused, silent or reset, it leaves nothing on the row and is asked again after the old wait.
- The savings hang on what a charger answers: the Anker A120M gained 26 / 23 / 8 % (Light / Medium / Deep, logs of 2026-12-30 and 31) where the Baseus gained 53 to 61 %.
- Guard every delay/retry change against the conflict table in [CHARGER_QUIRKS.md](../features/CHARGER_QUIRKS.md) (every row names guard tests, enforced by `tools/check_quirk_guards.py`; 23 rows on 2026-12-31).

---

## 7. Verification & Telemetry Safety Net

Aggressive embedded optimization is only safe because every failure mode has an automated check:

- **`tools/gate.py`** (`make gate-quick` = 13 steps, `make gate` = 16, `make hard-gate` adds perf + variants + static analyzers): builds with `-Werror`, checks bootloader layout, stack budget, forbidden map symbols, hot block, emulator boot, command IDs, plain strings, doc links, quirk guards, host tests, ASan/UBSan, image size deltas, `K2_SELFTEST=1` parity, and `K2_WEBUSB=0`.
- **`tools/boot_emu.py`** (`make boot-emu`): executes the **actual linked ARM image** in a CPU emulator with blank flash, garbage SRAM, and a random key walk. The only automated test that catches ARM-only `K2_BSS_*` and `#ifdef __arm__` crashes.
- **`tools/outline_check.py`:** Independent equivalence proof for every outlined binary on every link.
- **`make perf-check` (`K2_SELFTEST=1`):** DWT `CYCCNT` timing with IRQs masked on hardware against `tools/perf_baseline.json` (deadline checks fail past 1 % or 25 cycles and when a named function leaves the window, hot checks past 2 % or 50 cycles). Note: flash layout shifts alone can swing cold-callee checks by ~3–4% (`pd_codec`: 8,386 vs. 8,404 instructions, +4.1% cycles in `be5e88fe`).
- **`tools/size_report.py` & `tools/size_track.py diff`:** Per-module size leaders, LTO-inlined callee attribution, and snapshot-to-snapshot symbol diffs.
- **`tools/decision_audit.py`:** Combines ELF telemetry with `gemini-decision-2` rubrics; also runs offline (`--dry-run --perf-log FILE --perf-base OLD_DIR [--perf-cur NEW_DIR]`) to classify perf regressions deterministically as `code`, `placement`, or `both` across two ELFs.

---

## 8. Remaining Known Headroom (Backlog)

1. **`k2_strpack` codec upgrade (~2.5–5.6 KB):** Measured 2026-12-22 at `b6b3abfd` (measure again: on 2026-12-31 the corpus is 2,869 strings, `39,353 B` plain -> `21,219 B` with tables): on the 2,147-string tail-merged corpus (`32,030 B` plain -> `17,612–17,626 B` with BPE-155 + dict), plain order-0 Huffman is worse (`20,021 B`), but **order-1 entropy = `15,125 B` (-2,487 B)**, **`zlib -9` = `12,665 B` (-4,947 B)**, **`lzma -9` = `12,000 B` (-5,612 B)**. There are also **12 unused byte slots** (`! $ * @ J \ ^ \` { | } \t`). Raising `MAX_DICT_LEN` only saved 3 B.
2. **Move four more diagnostic commands behind the existing `K2_DIAG_CMDS` switch (default 0, -2,372 B so far, `518c2989`), ~-6.4 KB:** `lab` commands (-2,712 B), UFCS tuner + 5 V probe (-1,568 B), SuperVOOC no-load trigger (-1,176 B), QR test command (-920 B). Requires a user decision.
3. **Micro-levers:** `std::clamp` by value (-376 B); audit the globals still built by `_sub_I_65535_0.0` (1,500 B on 2026-12-22; look again) (respect non-zero defaults); finish mechanical `R1..R9` sweep on largest modules (`charger_test`, `fusb302`, `pdspec`, `report_card`, `twin`, `StrBuf`); wrap remaining `k2-plain` UI strings.

---

## 9. General advice for small embedded targets

1. **Measure all four axes together.** Flash, `.bss`, PSP/MSP stack, and hot-path cycles pull against each other (`noinline` shrinks flash and can either shrink or blow up stack; sharing a helper shrinks flash and can regress hot cycles by 6%; compiler flags swing stack by hundreds of bytes). Record all four on every optimization commit.
2. **One lever per commit, exact before/after numbers.** Never bundle unrelated flag sweeps, refactors, and behavioral edits. Write `image A -> B B (-N)` in the commit body and keep a clear baseline. When a commit regresses speed or stack, you need to revert one surgical knob, not untangle five.
3. **Never trust x86 host tests alone for embedded tricks.** Host tests cannot see `#ifdef __arm__` divergences, elided non-zero constructors (`K2_BSS_INIT`), the `memset` GCC deletes when `-flifetime-dse=1` is missing, LTO frame sizes, or zero-wait-state placement. Pair every low-level trick with `static_assert`, an emulator boot test, or an independent verifier.
4. **Know the target ISA and ABI before writing abstractions.**
   - Thumb-2 short-offset windows (`32`/`64`/`128` B) make struct member order one of the single highest-leverage ROM wins.
   - AAPCS passes structs `> 16 B` awkwardly across frames — use `const&`.
   - `alignas(4)` eliminates byte-by-byte rebuilds on small value-returned structs.
   - `std::initializer_list` (`std::min({...})`), `std::sort`, and `double` silently pull stack spills and lib clones.
   - GCC ignores `[[gnu::noinline]]` on constructor *definitions* (put it on declarations) and blocks `-Os` callees from inlining into `optimize("Oz")` callers.
5. **Partition hot from cold everywhere.** Use separate compiler flags (`-O3`/`-O2`/`-Os`/`COLD_SIZE_FLAGS`), separate flash regions (zero-wait window vs. slow flash), separate outliner/memzero eligibility lists, and separate inline vs. shared math helpers. One global flag always leaves either flash or real-time deadlines on the table.
6. **Custom post-compiler/linker passes need two non-negotiables:** an **independent verifier** sharing zero code with the transform (`outline_check.py`), and a **one-variable bisect switch** (`K2_OUTLINE=0`). Always keep fault-decoding docs updated when symbols are synthetic.
7. **Respect hardware quirks and real-world protocol timing.** Never "clean up" retries, delays, or state order without reading the quirk conflict table and keeping its guard tests green. A 20 ms fix for one charger regularly breaks another.
8. **Record negative results.** Keep rejected compiler flags, dead-end refactors, and failed trials with their exact byte/cycle numbers so future agents don't burn builds re-discovering them.
9. **Measure what the goal is about.** Seconds when the goal is time: a change that lowered the instruction count of the browser tests took the web step from about 78 to 300 s, because it runs them one after another (`dcc54b05`). Find what bounds the result (wire, CPU, a wait) before cutting; a saving is often swallowed by the next wait (`34c7d05a`).
10. **Turn proven wins into rules and gates** (`R1..R10`): a rule can be checked by a tool or a reviewer, a memory of one session cannot.
