# Open-K2 firmware architecture

Updated 2026-12-13: prose pass.

Bare-metal C++23 for the WITRN K2 (Artery AT32F403A, Cortex-M4F, no OS, no heap). Everything under
`src/` is C++; only TinyUSB, lwIP and littlefs (under `third_party/`) are C. Rules are in
[CODING_STANDARDS.md](../dev/CODING_STANDARDS.md), feature status in [ROADMAP.md](../ROADMAP.md), the document index in
[README.md](../README.md). This file says how the code is organised and where things go.

Contents: 1 At a glance, 2 Boot, linker script and memory, 3 Layers, 4 Data flows, 5 Common helpers,
6 Rules of the road, 7 How to add a page / protocol / remote command / module, then the detailed
reference sections (module map, PD driver model, Black Box, UI model, charger-test runner). Storage (flash map,
littlefs, rings, report cards): [STORAGE.md](STORAGE.md). USB, the remote protocol, DFU and screenshots:
[REMOTE.md](REMOTE.md).

Paths are relative to the repo root. Sources live in `src/<group>/x.cpp` with the header at
`include/k2/<group>/x.hpp`; the groups are `drivers`, `pd`, `fastcharge`, `chargertest`, `ui` (fonts in
`src/ui/fonts`), `core` and `net` (K2_NET=1 only). Only `at32f403a_407.h`, `lwipopts.h`, `tusb_config.h` and
`arch/cc.h` stay at the `include/` root, where the vendor map, lwIP and TinyUSB find them. Items marked *(unverified)* are not
checked against the code or hardware.

## 1. At a glance

```
  tools/ (host: Python, JS)        k2_remote.py  k2_flasher.py  pd_trace.py  hw_smoke.py  web/k2.html
        |  HID reports (EP1), WebUSB, CDC shell, NCM + HTTP (:80)
  ------+---------------------------------------------------------------------------------------
  usb.cpp / usb_descriptors.cpp / net.cpp / shell_hw.cpp / http_server.cpp   (transport)
        |
  remote.cpp + remote_proto.hpp (dispatcher)   capture.cpp (screenshot)   http_api.hpp   shell.hpp
        |
  ui.cpp + ui_*.cpp  (Ui, pages, menus)  <--  charger_test (runner) / report_card / charger_journal
        |
  PD engine: pd, pd_engine, pd_vdm, pd_ext, pd_sink, pd_identify, pd_probe, pd_source, pdtrace
  Fast charge: dpdm, qc, afc, accp, vooc, ufcs, vivo, uart2, fc_engine, fc_scan, fctrig, fastcharge
        |
  Drivers: fusb302, power_monitor (INA226/228/237), adc, lcd, i2c, accelerometer, load, flash, crm
        |
  Storage: fs (littlefs) over flash; emlib, report_card_store, transcap_store, usbcfg, uiprefs
        |
  Hardware: AT32F403A, FUSB302 (CC/PD), INA226 (VBUS/IBUS), ST7789V, 4 buttons, D+/D- switch network
```

* One image for every USB link mode; the mode is a stored setting applied at boot (`k2/drivers/usbcfg.hpp`).
* One cooperative main loop (`src/core/main.cpp`), a 1 kHz SysTick, a few small ISRs. No RTOS, no threads.
* Pure logic (codecs, state machines, layout, formatters) sits in headers or hardware-free `.cpp` files and
  is compiled into host tests; drivers are thin and are verified on the device.
* The device has no debugger (SWJ pins are buttons and LCD lines): diagnosis runs on `K2LOG` lines, the
  Black Box and screenshots.

## 2. Boot, linker script and memory

### 2.1 Boot sequence

1. The bootloader (0x08000000..0x08003800) checks the layout (`K200` at 0x08004010, commit word
   at 0x08004400) and jumps through the vector table at 0x08003800.
2. `Reset_Handler` (`src/drivers/startup.cpp`), in this order: VTOR = 0x08003800, CPACR (CP10/CP11, FPU on),
   clear NVIC ICER/ICPR, copy `.data` from flash, zero `.bss` (this includes the `.mode_*` overlay
   region; `.noinit` sits above `_ebss` and is deliberately NOT zeroed), paint both stacks with 0xA5A5A5A5 (the watermark behind `stack_free` / `msp_free`), switch
   thread mode to the PSP (CONTROL.SPSEL, top `_psp_top`; the naked trampoline then calls `k2_reset_main`),
   run `.preinit_array` / `.init_array`, call `main`. `main` enables the MPU stack guard in `fault::init()`.
3. `main` (`src/core/main.cpp`) runs these steps in order:
   - `sysreset::capture_flags` (reset cause), VTOR again, `sample_boot_mode` (buttons: PLUS / OK held at reset select the
     self-powered boot modes);
   - `usb::hold_detached` (SE0 on the HID port until `usb::init`). The port's D+ reads high from power-up, so an undriven
     bus looks attached and the host's descriptor reads fail with -71 through the whole boot;
   - `crm::init`, `systick::init`, `i2c::init`, optional `fusb302::self_power_early`, `boottrace::init`, `lcd::init`,
     buttons, `dpdm::init`, `load::init`, `fault::init`, `board::init`;
   - `fs::init` (mount or format the littlefs volume; a 145-block volume moves into the ring layout here, once),
     `usbcfg::init`;
   - `usb::init` only when a link mode is enabled. USB is off by default. `usb::init` runs last, just before the loop.
     With the link off, `usb::park` resets and gates the core the bootloader left, powers its PHY down and keeps
     PA11/PA12 driven low, so the host sees an empty port;
   - `shell_hw::init`, `http_server::init` (Net, K2_NET=1 builds), a 50 ms delay, the `[BOOT]` / `[RST]` lines,
     `fusb302::init`, `boottrace::report_previous`, `session::init`, `uiprefs::stored`, `bbstore::purge_captures`,
     `adc::log_raw`, `fastcharge::init`, `Ui::init`, accelerometer init, then the LCD idle hook and the loop.

   The PD half of this (the Rd decision of a reset, the self-powered comeback, the bring-up loop) is
   `bootpd::early(keys, warm)` right after `i2c::init` and `bootpd::late(early)` where `fusb302::init` runs
   (`src/core/boot_pd.cpp`). The host world replay therefore boots through the same calls as the firmware.

   The LCD idle hook: `lcd.cpp` calls `usb::service()` and the hook once 1 ms (`lcd::kServiceUs`) has passed since the
   last round ended. It measures elapsed time (`lcd::ServicePacer` over the cycle counter) and checks after every stream
   call's pixels, every 256 px of a polled fill and inside every DMA wait. The cadence runs on across stream windows (a
   new window does not reset it), so a redraw leaves the bus unserved for at most about 1 ms plus one round. A round is
   never nested. The hook runs at most once per ms: `fusb302::service()` (drains PD frames), `fctrig::service_ufcs()`
   (the UFCS message exchange), `fctrig::service_hs()` (the QC2 / QC3 / QC3+ handshake steps, `fc::Engine::hs_step`; the
   engine's `busy_` flag keeps it from re-entering `poll()`, and it never logs or aborts) and `transcap::poll()`. Engine
   phases the hook does not serve stay in `Engine::paint_critical()`, and the charger-test page paints nothing while one
   is open.

### 2.2 Main loop

`main` loops forever and ends each pass with `wfi`; SysTick wakes it every millisecond. The pass body and the
LCD idle hook live in `src/core/main_loop.cpp` (`k2::mainloop::Context`, `install_hooks()`, `begin()`, `pass()`):
`main.cpp` only builds the context in `boot()` and calls `pass()` + `wfi` forever. The host world replay
(`tests/test_world_replay.cpp`, see "World replay" below) calls the same `pass()`, so it cannot drift from the firmware.

| Period | Work |
| :--- | :--- |
| every pass | `usb::poll()` (TinyUSB task, `net::poll`, log flush), `shell_hw::poll`, `http_server::service` (Net, K2_NET=1 builds), `Remote::poll()` (runs queued requests; returns Reboot / Screenshot / Dfu / Fault for `main` to carry out), `fctrig::poll` |
| 1 ms | `fusb302::service`, sample the four buttons through two `ButtonDetector` sets: the physical pins -> `Ui::on_button` (rotation mapping, +/- chord), and the remote-injected `VirtualButton` levels -> `Ui::on_remote_button` (logical keys: never remapped by the rotation or Rotate buttons, no chord) |
| 20 ms (`kLoopMs`) | `fusb302::poll`, `power::poll`, `dpsniff::poll`, `pdtrace::vbus_sample`, `adc::poll`, `loopguard::poll` (the HID-cable loop 5 V lock, one call, before `Ui::tick`), accelerometer (bounded; `kPollMs` 100, retry 1 s), `fastcharge::poll`, `boottrace::flush_log`, `session::poll`, `Ui::tick` |
| 2000 ms (`kHeartbeatMs`) | `[SYS] Heartbeat` (with `stack_free`, `msp_free`), `[USB]`, `[NET]` / `[HTTP]` (Net), `[PWR]`, `[ADC]`, `[FC]`; `[FC] idle` repeats every 5th heartbeat |

Long blocking work (LCD streaming, `systick::delay_ms`, the e-marker scan, screenshot transfers) calls
`usb::service()` / `usb::poll()` so enumeration and log delivery keep running. `[USB] gap=` reports the
longest time between two `usb::poll()` calls; about 3 ms is the healthy baseline. Keep the loop unblocked: add a
state machine with a `poll()` instead of a long wait.

The loop keeps stall counters (`include/k2/core/loop_stats.hpp`): the gap between passes, the gap between 1 ms PD
services (the 1 ms block and the LCD idle hook), and the longest pass per page with the pixels it sent. Read them with
`k2_remote.py debug loop [--page N] [--reset]` or `tools/loop_survey.py`. What paints cost the loop today and the
rework plan are in `docs/research/ARCH_REWORK.md`.

ISRs (vector table in `src/drivers/startup.cpp`): SysTick (`systick::tick` and hooks), USB LP and HP
(only feed TinyUSB's event queue), EXTI12 (FUSB302 INT_N), EXTI2 / EXTI9_5 (D- PB2 / D+ PA7 edges for
`dpsniff`). Every other handler is a weak default.

### 2.3 Flash map

The 1 MB layout (bootloader, app, littlefs volume, debug and stage rings, kept page), the flash guard and the files on
the volume: [STORAGE.md](STORAGE.md). The physical flash (banks, zero-wait window, timings): [hardware/K2.md](../hardware/K2.md).

### 2.4 RAM map

RAM is 96 KB at 0x20000000 (`link.ld`); never touch SRAM above it. Layout, low to high:

| Region | Content |
| :--- | :--- |
| `.data` | initialised data and `.ramfunc` (flash programming runs from RAM); 728 B at 8090d079 |
| `OVERLAY` `.mode_net` / `.mode_sniff` / `.mode_trans` | one shared region at the same address, sized to the largest tenant. Default build (`K2_NET=0`): 16 KB, the D+/D- edge buffer (`.mode_sniff`) is the largest, the transition recorder is 15.9 KB. `K2_NET=1` build: about 24 KB, lwIP + NCM + DHCP + HTTP (`.mode_net`) is the largest, which is the ~8 KB the default build gets back |
| `.bss` | everything else: 71 496 B in the shipping build (`K2_WEBUSB=1 K2_PDSPEC=1`) at 8090d079. It holds the scratch arena (`k2::scratch`, 3432 B, owned by core) and the `Ui` object (21 952 B, which carries the page arena and `share_rec_`) |
| `.noinit` | above `.bss` (NOLOAD, **not zeroed at reset**: the zero loop stops at `_ebss`): the SRAM retention probe (`src/core/rd_comeback.cpp`, `bootinfo` `sr=`, 32 words), the battery recorder's checkpoint (`src/battery/battery_hw.cpp`) and the Black Box `pdtrace::Retained` (10.4 KB). Never place it right after `.data`: the bootloader runs on every reset and zeroes its own RAM below 0x20000660, so anything there reads 0 after any reset (link.ld ASSERT and the gate's layout step; found 2026-12-12, when `.noinit` at 0x200003C8 lost the Black Box seal and the probe on a plain software reset). A power cut of 0.5 s loses SRAM (2026-12-12, sr=0 of 32 with .noinit above the bootloader's zeroed range). The 2026-11-11 figure came from a probe inside that range. The Rd marker's stale-record voucher is therefore the backup-register session record (`session::backup_alive`), not SRAM |
| `.stack_guard` | 128 B no-access MPU region (`_sguard`..`_eguard`, 128-aligned) right above `.noinit` (`end`/`_end` symbols for newlib's `_sbrk`) |
| PSP stack | `_eguard`..`_psp_top`, the remainder above `.bss` (7744 B on the shipping build at 8090d079: every `.bss` byte comes out of it; `make gate` prints the current figure): thread mode (main loop, UI, drivers), grows down from `_psp_top` |
| `.msp_stack` | `_psp_top`..`_estack` = 0x20018000, 1664 B: exceptions (nested ISRs) and the `[FAULT]` handler on top of them; MSP starts at `_estack` |

The numbers come from `arm-none-eabi-objdump -h build/open_k2.elf` on one build and drift with every
commit. Read them from your own build.

**Mode overlay and lease API** (`include/k2/drivers/mode_ram.hpp`, `src/drivers/mode_ram.cpp`). Tenants that never hold the
region at the same time share RAM; Net claims it at boot for the session. The linker
(`OVERLAY` in `link.ld`) places:

| Section | Tenant | What lives there |
| :--- | :--- | :--- |
| `.mode_net` | `Tenant::Net` | lwIP pools, NCM endpoint buffer, DHCP server, HTTP server (selected by object file name under any build directory in `link.ld`, no attribute needed). Empty in the default `K2_NET=0` build, which has none of those objects |
| `.mode_sniff` | `Tenant::Sniff` | objects marked `K2_MODE_RAM_SNIFF` (`dpsniff` edge buffer, `src/fastcharge/dpsniff.cpp`) |
| `.mode_trans` | `Tenant::Trans` | the transition-capture recorder (`k2::transcap`, 15.9 KB), claimed only while a capture is armed, recording or being written out |

Rules: every tenant calls `mode_ram::claim(Tenant)` before touching its buffer. Net keeps the region for the session. Sniff and
Trans register a yield (`mode_ram::set_yield`, one slot, the owner's) and give it to the other when it asks: an idle sniffer (its
last recording then reads "released"), a finished capture nobody waits to write. A live owner keeps it and the second tenant is
refused, with no memory corruption (Sniff is refused while Net owns the region); a refused PD Spec capture logs the holder.
The region lies inside the range `Reset_Handler` zeroes, so the owner starts from zeros. Overlay objects carry no
initialiser, and the owner constructs them after `claim()`. Only buffers that nothing touches outside their own mode
belong here (TinyUSB's `ncm_interface` is reset by `tud_init()` in every mode and stays in `.bss`). Host tests:
`tests/test_mode_ram.cpp`, `tests/test_dpsniff.cpp`.

`size` double counts the overlay (three sections at one address), so its `bss` figure exceeds the real RAM use. At
8090d079 it reports 114264 B = `.bss` 71496 + `.noinit` 456 + the four overlay sections summed 40840 (the region itself
is 16384) + the 128 B guard + the 1344 B MSP stack. The overlay alone is counted about 24 KB too high.

**Stack layout.** Memory above `.bss` is, from low to high: the MPU guard (`_sguard`..`_eguard`, 128 B), the PSP
stack (`_eguard`..`_psp_top`, the application) and the MSP stack (`.msp_stack`, `_psp_top`..`_estack`,
1664 B). `Reset_Handler` (a naked trampoline in `src/drivers/startup.cpp`) sets PSP = `_psp_top`, switches thread mode to it
and calls `k2_reset_main`; ISRs and the `[FAULT]` handler therefore run on the MSP, a stack the overflow cannot have
damaged. An exception taken from thread mode stacks its 104-byte frame (FP included) on the PSP.

**Stack budget and the stack gate.** An overflow runs down through the guard, which the MPU turns into a fault, not
into silent `.bss` corruption. Four layers:

* Trap: `fault::init()` (`mpu::guard`, `src/drivers/mpu.cpp`, pure region maths in `k2/drivers/mpu_calc.hpp`) makes the guard a
  no-access region (MPU CTRL ENABLE | PRIVDEFENA; HFNMIENA stays clear, so HardFault and NMI run unprotected). A
  push into it raises MemManage, and `fault::classify` reports it as `[FAULT] SO PC= LR= ...` (DACCVIOL with MMFAR in the
  guard, or MSTKERR: the exception frame itself did not fit). The handler switches the MPU off first, logs on the
  MSP and resets. A single frame bigger than the guard (128 B) can jump over it. The frame limit
  (`-Wframe-larger-than=1024` in the Makefile, `-Werror` under the gate) makes that unlikely but possible, so the gate
  also checks depth. `k2_remote.py fault --confirm stack` (`DEBUG_FAULT` kind 2) recurses until the guard trips: expect
  `[MPU] stack guard ... on` at boot and `[FAULT] SO` on the trigger.
* Runtime: both stacks are painted with 0xA5A5A5A5; `k2_stack_free_bytes()` / `k2_msp_free_bytes()`
  (`src/drivers/startup.cpp`) count the untouched words from the guard / the MSP bottom, printed as `stack_free=` and
  `msp_free=` in every `[SYS] Heartbeat` (`stack_free` counts the PSP stack only; it no longer includes the old
  1 KB gap). When `stack_free` falls below 1024 B a new low-water mark logs `[STACK] low: free=<n> page=<index>`
  once per new minimum, so a deep page path is named before it overflows.
* Build gate: `tools/gate.py` step "stack budget" reads the layout symbols (`nm`) and the worst call depth from the
  `.ci` call graphs of the last build (`tools/stack_depth.py`: the main loop root `k2_reset_main` with the deepest page
  path, the ISRs, `k2_fault_main`). It fails when any of these holds:
  - the PSP stack is smaller than depth + 104 B exception frame + 1024 B;
  - the MSP stack is smaller than max(deepest ISR, `[FAULT]` handler) + 64 B;
  - the guard is not a valid MPU region;
  - fewer than `MIN_STACK_BYTES` = 8192 B lie between `.bss` and the RAM top;
  - the worst path holds an indirect call the analysis cannot resolve (the depth would be a lower bound);
  - a source sets an interrupt priority (the analysis assumes no nesting).

  Fix a failure by shrinking frames on the printed path or `.bss` (`nm --size-sort build/open_k2.elf`), and leave the
  number as it is.
* Analysis: `make stack-report` (or `python3 tools/stack_depth.py` after a build) prints the worst path.
  - The Makefile compiles with `-fcallgraph-info=su,da`, `-Wframe-larger-than=1024 -Wstack-usage=1024` (ratchet to 512 is
    a TODO), and `--param=large-stack-frame=256 --param=large-stack-frame-growth=100` so the optimiser keeps big frames
    apart.
  - The analyzer follows page virtuals, `ListView` row callbacks, the remote `handle_request` dispatch, and littlefs /
    TinyUSB / lwIP callbacks through `RESOLVE` rules, with a per-class nesting limit (`LIMITS`). It follows abstract
    interfaces through `INTERFACES` (the implementer's methods with the interface's virtual names, read from the header:
    `charger_test::Env` -> `ChargerTestSession`).
  - It follows the LCD stream's idle hook (`run_round` -> `mainloop::idle_hook`) and the systick wait hook too. Every long
    paint carries the PD service, the fast-charge service and the transition capture's sampling on top (the capture's
    write runs from the main loop only, `transcap::sample()` in the hooks).
  - A rule whose caller matches but whose callee pattern finds nothing (a renamed seam) counts as unresolved. Add a rule
    when a new callback table appears.
  - `make stack-report STACK_ARGS="--scenario charger-test"` models a charger-test run (that page only, no key
    presses). `--via REGEX` names the deepest chain through a function.

  Rule: keep big arrays off the stack; transient buffers use the main-loop scratch arena
  (`include/k2/core/scratch.hpp`, one owner tag at a time). Three habits keep the deep paths shallow (worst main-loop
  depth 5192 B at b1f99de7, 4524 B after the trim):
  - A TinyUSB callback never renders. The LCD waits and `systick::delay_ms` run `usb::service()` nested under a paint, so
    a callback only queues work for the main loop.
  - A row of pixels is rendered and streamed in 80 px windows (`render_row_span`, `gfx_text`, `home::paint`), never through
    a full-width buffer.
  - A function that holds a big local is `noinline` when its callee chain is deep (`report_card::build_into`,
    `Store::read_entry`), so the local's slot is not kept in the outer frame while the callees run.

### 2.5 Invariants checked after every build

| Item | Address |
| :--- | :--- |
| `.isr_vector` (`g_pfnVectors`, 0x130 bytes) | 0x08003800 |
| `.meta_version` | 0x08004000 |
| `.meta_model` (`k2_model_signature` = "K200") | 0x08004010 |
| `.meta_commit` (0xFFFFFFFF) | 0x08004400 |
| `.text` | 0x08004404 |

`Reset_Handler`, `USB_LP_CAN1_RX0_IRQHandler`, `g_pfnVectors` and `k2_model_signature` stay unmangled
(`extern "C"`) with their `section`/`used` attributes. `make gate` checks all of this and that the map has
no `malloc`, `operator new` or `__cxa_*`. A wrong layout leaves the K2 in DFU.

### 2.6 The firmware version string

The version is ONE string, `<major>.<minor>.<patch>-<iteration>-<hash>`, for example `1.0.0-435-26b245ac`, with
`-dirty` appended on a dirty tree. `tools/fw_version.py` derives it from `git describe --tags --long --always
--dirty --match 'v[0-9]*'`: the newest `v*` tag (lightweight or annotated) normalised to three numbers (`v1.0` gives `1.0.0`, `v1.1` gives
`1.1.0`, `v1.2.3` stays), the commit count since the tag, and the short hash without git's `g`. With no usable tag it
reads `0.0.0-0-<hash>`, and with no git at all `0.0.0-0-unknown`.

The Makefile calls the tool once (`K2_FW_VERSION`; an environment or command-line value wins; `make docker-build` forwards it because the container has no git view). `src/core/version.cpp` bakes it into the image (`kFwVersion`, at most 29 characters, `static_assert`ed: that is what fits PING's 58-byte payload after proto, uptime and git). The raw `git describe --always --dirty` stays as `kGitHash` for traceability.

Where it shows: PING (`version` is the full string, `git` the raw describe in 24 bytes, so the raw form is cut at 1000
commits since the tag); the boot-screen line `fw <version> p<proto>` and the `K2B1 fw=<version> g=<git> p=<proto>`
text (`bootinfo::Snapshot::fw` holds 31 characters); the web dashboard; the Python and WebHID flashers (installed
version, "Device upgraded from vX to vY", backup names, `pack --version`). The version string is absent from the
report card's firmware token (a fixed 4-byte commit-hash token, `fw_hash(kGitHash)`), the QR log record and the
stream hello (both carry the raw git).

The bootloader reads only the one-byte `.meta_version` (major and minor nibbles, `0x10` for 1.0), which stays as it
was. The full string also sits in a 48-byte record, `"K2FW"` + 44 NUL padded text bytes (`.fwid`,
`src/core/version.cpp`), placed by `link.ld` first in `.text` at 0x08004404 (app offset 3076). It lies in code space,
so the bootloader never looks at it; the flashers read it from a package and from the device (`FWID_OFFSET` in
`tools/k2_flasher.py` and `webhid-flasher/k2boot.js`). Firmware from before the record has no `K2FW` there and is
shown as `major.minor`.

## 3. Layers

| Layer | Files (`include/k2/<group>/*.hpp` + `src/<group>/*.cpp` unless noted) | Notes |
| :--- | :--- | :--- |
| Startup, clocks, time | `startup.cpp`, `crm`, `systick`, `sysreset`, `dfu`, `fault`, `board`, `bootmode`, `boottrace`, `boottrace_store` | `regs.hpp` is the typed register map, `pins.hpp` the one pin map |
| Bus and chip drivers | `i2c` (two bit-banged buses), `fusb302` (CC / PD PHY), `power_monitor` + `power_calc` (INA226 / 228 / 237), `adc` + `adc_calc` (DMA scan: D+, D-, CC1, CC2, aux, NTC, VREFINT), `lcd` (ST7789V on SPI3), `accelerometer`, `load` (PA8 test-load PWM), `dpdm` (D+/D- switch network; its passive idle `kIdle` releases both lines, never the HVDCP entry level or a QC2 code), `uart2` (UFCS / VIVO), `dpsniff` (edge capture) | Each owns its pins, clocks, DMA, IRQ; other code uses only the API |
| USB | `usb` + `usb_descriptors.cpp` + `usb_pma` + `usbcfg` (HID log / remote), `usb_webusb` (WebUSB), `net` + `http_server` (CDC-NCM, lwIP, port 80; compiled only with `K2_NET=1`), `shell_hw` + `shell` (CDC-ACM debug shell) | TinyUSB and lwIP under `third_party/`; modes and packet-memory budget below |
| PD engine | `pd` (pure decode), `pd_phy`, `pd_passive`, `pd_link`, `link`, `link_guard`, `pd_engine` (read-only decoder), `pd_vdm`, `pd_ext`, `pd_sink` (trigger: Request, PPS/AVS), `pd_identify`, `pd_probe` (quick source probe for report cards), `pd_source`, `pd_rescan`, `pd_ccscan`, `pd_emarker_plan`, `pdtrace` (+ `_link`, `_view`) | "PD driver model" below |
| Fast-charge protocols | pure frames and step lists: `qc`, `afc`, `accp` (FCP / SCP), `vooc`, `ufcs`, `vivo`, `wire` (ACCP/AFC single-wire PHY), `fc_seq` (timed D+/D- step lists played by `dpdm::play`); engine: `fc_engine` (state machine over an `Env`), `fc_safety`, `fc_scan` (one-click detect), `fctrig` (binds the engine to hardware), `fastcharge` + `fastcharge_classify` (passive classifier); `lab` (protocol lab grammar) | Active triggers refused inline by `link_guard` |
| Charger test | `charger_test` (pure `Runner`: algorithms, steps, verdicts), `charger_journal` (+ `_hw`, reboot-resume), `report_card` (+ `_store`, `_hw`, `_delta`, `_json`, `_remote`), `ai_recog`, `result_layout`, `src/ui/ui_charger_test.cpp` (the page that owns the runner) | Reference: "Charging procedure runner", "Charger report cards" |
| Storage | `flash` (guarded controller), `fs` + `fs_flash` (littlefs wrapper bound to the real flash), `flash_map`, `store` + `storage` (native e-marker pages), `emlib` + `emrec` + `emname` + `emjson`, `usbcfg`, `uiprefs`, `bbstore` (debug-ring kind, shared CRC, boot purge of old Black Box captures), `session` + `session_store` (backup registers) | All persistent app data is files on the littlefs volume |
| Remote control | `include/k2/core/remote_proto.hpp` + `src/core/remote_proto.cpp` (frame codec and the dispatcher template), `include/k2/core/remote.hpp` + `src/core/remote.cpp` (firmware backend), `include/k2/ui/capture.hpp` + `src/ui/capture.cpp` (screenshot), `k2/net/http_api.hpp` (routes + JSON), `k2/core/shell.hpp`, `k2/core/lab.hpp` | Host side: `tools/k2_remote.py`, `tools/web/k2proto.js` |
| UI | `include/k2/ui/ui.hpp` + `src/ui/ui.cpp` (`Ui`: page stack, tick, capture), `ui_pages.hpp` + `src/ui/ui_pages.cpp` (Home, Detail, Lines, Tools, Settings, Diag, Trigger, PdTrigger, Autorotate, UsbLink pages), `ui_charger_test.cpp`, `ui_cards`, `ui_emarker`, `ui_spoof`, `ui_connection(_page)` (Connection page + pure row model), `ui_match`, `ui_lines`, `ui_tools`, `ui_detail`, `ui_orientation`, `ui_pdstress_page`; renderer: `gfx`, `text`, `blend`, `font_aa.hpp` + `src/ui/fonts/` (Atkinson Hyperlegible Mono 12 / 16 / 24 px and 48 px digits, 16 coverage levels stored run-length coded in 8-row groups, token format in `font_aa.hpp`; generated by `tools/gen_font.py` from `third_party/fonts/atkinson-hyperlegible-mono`, or from the level cache `tools/font_levels.txt` when freetype is absent), `ui_icons` (`tools/gen_icons.py`), `ui_widgets`, `list_view`, `ui_viewport`, `ui_style`, `ui_labels`, `ui_layout`, `ui_events`, `buttons`, `virtual_button` | "Tools hub", "Input, pages and ListView" |
| Host tools (`tools/`) | `k2_remote.py` (remote client), `k2_flasher.py` (DFU flasher, `--auto-dfu`, `monitor`), `pd_trace.py` (Black Box), `hw_smoke.py` (`make smoke`), `gate.py` (`make gate`), `check_cmd_ids.py`, `logdb.py`, `stack_depth.py`, `static_check.sh`, `embed_web.py`, `gen_font.py`, `gen_icons.py`, `report_card.py`, `charger_summary.py`, `ct_start.py`, `ui_walk.py`, `proto_lab.py`, `sniff_stream.py`, `vooc_edges.py`, `panel2png.py`, `home_sheet.py`, `k2_lock.py`, `web/` (dashboard) | One owner of the device: `k2_lock.py` flock |

**Page indices.** `include/k2/ui/ui_types.hpp`: `Page` = Home 0, Detail 1, ChargerTest 2, Lines 3, Tools 4,
Settings 5, Graphs 6 (`Count` = 7). `Menu` (modal submenus, never in the rotation) = Trigger, Emarker (the cable
e-marker/saved-cables list, opened from Connection), PdTrigger, CableR (retired in 1.4: the slot stays and never opens),
BlackBox (page removed 2026-12-12: the id refuses, tool slot 7 retired), Spoof, UsbLink, Autorotate, Cards, Share,
Connection, Diag, QrTest, Twin, LoopProbe, PdStress, Diagnosis, Battery, Memory (`Count` = 19). `GET_STATE.page` reports
`kMenuPageBase` (= `Page::Count` = 7) + `Menu` while a submenu is open, so Connection is 17, Diag 18 and PdStress 22
(remote page name `pdstress`).

- The Connection page appears in Tools as three single tools, Charger ID / Cable read / Device ID.
  `ConnectionPage::lock(tab)` via `Ui::open_connection` passes the tab to `build_menu` through `conn_lock_`, so the page is
  locked before its first paint. With `K2_WHOS_ATTACHED=1` it is the tabbed page titled "Who's attached" again. The
  identifiers `Menu::Connection`, `ConnectionPage`, the remote id `tools/connection` and the page name `connection` keep
  the old name.
- The Connection tabs have remote-only aliases `kConnTabAlias` (= `kMenuPageBase` 7 + `Menu::Count` 19) + 0 Source, 1 Cable,
  2 Sink, today 26 / 27 / 28. SET_PAGE opens Connection on that tab, and `k2_remote.py` maps pd/source, emarker/cable,
  identify/sink to them.
- The offers-versus-request comparison lives in `ui_connection_page.cpp`. The pure row model (tabs, actions, default tab,
  port-aware empty states, protocol names) is `include/k2/ui/ui_connection.hpp`.
- Identify is an action of the Sink tab (`Ui::identify`) and the e-marker read an action of the Cable tab; neither has a
  Tools row any more. Spoof opens Connection on its Cable tab.
- Page names live in four places that `tests/test_page_names.py` keeps equal: `ui_types.hpp`, `tools/k2_remote.py`
  (`PAGES`), `tools/web/k2proto.js` and the copy in `tools/web/k2.html` (`make web-sync`).

**Charger-test setup / wizard pages.** `ChargerTestPage` (`src/ui/ui_charger_test.cpp`) has a three-step setup body
(Tests, Cable, Review; Custom and Group are sub-lists of Tests) and a results view; `include/k2/ui/ui_setup_page.hpp` is
the shared look and button meaning of those pages (header "n/3  Title", footer hint, side-panel labels, list scroll
arithmetic, Next / START always row 0) and `include/k2/chargertest/result_layout.hpp` is the pure Results layout. The cable
identity list is one object, `CableIdentityList` (`include/k2/ui/ui_cable_list.hpp`, `UiContext::cables`): rows (Off,
built-in chips, saved clones), cached names, the selection, the armed marker and the one arm path. The wizard's Cable
step and Tools -> Spoof (`include/k2/ui/ui_spoof.hpp`) are two views of it. The PD trigger wizard model is
`include/k2/ui/ui_wizard.hpp` (OFFER, VOLTAGE, CURRENT, CONFIRM, LIVE).

**Page arena.** `Ui` does not hold its pages as members. The base (rotation) page and up to three open menus are built in
one `StackArena` (`include/k2/ui/page_arena.hpp`, `Ui::pages_`) when entered and destroyed when left. Arena index 0 is the
base page, and `stack_[i]` lives at index i + 1. The arena size is a constexpr maximum over the page types
(`kPageArenaBytes` in `ui.hpp`: the largest base plus the largest menu, or the deepest menu chain, whichever is bigger,
`static_assert`ed), so adding a page type grows it only if that page is the largest.

Every visit builds a page fresh. No cached paint survives a visit, a full `invalidate()` repaints the page, and `enter()`
sets its defaults (Connection starts on its default tab each time). A page switch keeps the old order: `leave()`, an
erase pass over the outgoing paint while the page still exists, destroy, build, `enter()`, paint.

State that must outlive a page lives elsewhere:

- the remembered cursors, the trend window and the FC trigger draft: `UiContext::keep` (`Remembered`);
- the QR share record: `ShareRecord` (`Ui::share_rec_`);
- the charger test's runner, results and cursor: `ChargerTestSession` (`Ui::charger_test_`; the page is only its view and
  binds itself with `bind_view`);
- the armed spoof cable: `ctx_.cables` and the `emk_spoof` driver;
- the black box: the `pdtrace` globals.

Code that reaches a page from outside (`share()`, `connection_page()`, the trigger poll) finds it on the stack and must
tolerate its absence. Remote commands use the resident owners.

**Fonts.** All text is anti-aliased monospace (Atkinson Hyperlegible Mono, SIL OFL 1.1; the four arrows come
from JetBrains Mono), drawn row by row through one 240-pixel line buffer (`gfx.hpp`); `text.hpp` does UTF-8
and layout, `blend.hpp` the 4-bit alpha blend. There is no framebuffer. The glyph pixels are 4-bit
coverage levels, run-length coded as nibbles in 8-row groups (token format in `font_aa.hpp`): the level is the
blend LUT index, so the edge pixels blend against the bg of the cell the text is drawn on (`render_row` fills
`lut[0]` over the whole width). A glyph table entry is 6 B; the leading 0x20.. block of each font is found by
index (`Font::dense`), only the rest carries a sorted code point table. Cell sizes and line boxes are the layout
contract: advance 6/8/12/24 px, line box 12/16/24/30 rows. Do not edit `include/k2/ui/font_aa.hpp` or `src/ui/fonts/*`
by hand: change `tools/gen_font.py` and regenerate (needs `freetype-py` and `fonttools` in a venv;
`--check` without them only compares the input stamp). `--source spleen` regenerates the old 1 bpp
Spleen tables (`tools/font_overrides.py` holds its hand-drawn fill-ins).

## 4. Data flows

### 4.1 A charger-test run

```
 user: Charger test page, setup -> START (2x OK above 5 V)        ct_start.py / remote presses
   |
   v
 ChargerTestPage (src/ui/ui_charger_test.cpp)  --Options, Input-->  charger_test::Runner::start(caps, ...)
   |   Env callbacks (page implements charger_test::Env)             builds the step list from the
   |                                                                  source caps + selected algorithms
   | Ui::tick -> Runner::poll(Input{vbus, ibus, link}, caps)   (every 20 ms, even off-page)
   |        |
   |        +-- PD step  -> pd_sink (fusb302 Request, PPS/AVS)   -- hold 1 s in band --> release to 5 V
   |        +-- legacy   -> fctrig / fc_engine -> dpdm (D+/D-)   -- QC, AFC, FCP, SCP, VOOC, UFCS, VIVO
   |        +-- guards   -> link_guard (inline load), fc_safety, power_monitor ceiling, vSafe5V release
   |
   +-- before an above-5 V request / handover: charger_journal::hw::phase()  (littlefs /jr, resume after reboot)
   +-- per step: charger_journal::hw::step()
   +-- pd_probe at the start: Discover Identity etc. on SOP in the 5 V contract (evidence for the card)
   v
 Done / Stopped / Unsafe
   |-- report_card::build(steps, evidence, ...) -> report_card::hw::put()  ->  card ring record
   |-- report_card::delta(previous card, new card)  -> "what changed" lines on the Results view
   '-- remote: CHARGER_TEST 0x0B (RAM view; START / CANCEL)  ->  k2_remote.py charger-test status|results|view|start|cancel
```

The runner is pure (no hardware globals, no heap) and is driven only by `poll()`; rendering never advances it.
Safety gates are in the runner and the engines, not only in the UI.

### 4.2 A remote command over HID

```
 host: k2_remote.py  (Link, one request in flight, exclusive flock)
   |  64-byte request  A5 4B cmd seq len payload      EP1 OUT / SET_REPORT
   v
 usb ISR -> TinyUSB event queue                       (ISR only feeds the queue)
   v  usb::poll() in the main loop
 tud_hid_set_report_cb (src/drivers/usb.cpp) -> usb::on_remote_report()      queues the frame (queue depth kQueueDepth)
   v  Remote::poll() in the main loop (src/core/remote.cpp)
 remote::handle_request<Remote>(raw, backend, out)    include/k2/core/remote_proto.hpp: validates magic / length,
   |                                                  switch on Cmd, calls the Backend (Remote or a test fake)
   |  Backend -> Ui (button, page, state), fusb302, fctrig, pdtrace, emlib, report_card, ...
   v
 usb::send_report(out)   -> TX queue (tx_queue.hpp) -> EP1 IN    A6 4B cmd seq status len payload
   v
 host decodes; non-zero status -> "[RMT] cmd= seq= status=" log line
```

Side effects that must happen in the main loop but not inside the dispatcher come back as a
`RemoteEvent` (`Reboot`, `Screenshot`, `Dfu`, `Fault`) that `main.cpp` carries out. The same dispatcher serves
the HTTP bridge (`/api/frame?hex=`, `src/net/http_server.cpp`) and the CDC shell reuses `Remote::fc_cmd`.
Active commands (Fc, PdRequest, PdReset, IdentifyDevice, ...) are refused inline and above 5 V need the
confirm flag (`Status::NeedConfirm`).

### 4.3 A screenshot

```
 host: k2_remote.py screenshot out.png          (or HTTP GET /api/screenshot.bmp)
   v  Cmd::Screenshot -> Remote::poll sets shot_pending_ -> returns RemoteEvent::Screenshot
 main.cpp: capture_screen(ui, seq, now)                       src/ui/capture.cpp, one owner (g_busy) for HID and HTTP
   |  for strip in 0..14:                                      16-row strips, 7680-byte g_strip buffer
   |     PixelSink.attach(g_strip, ...)  +  lcd::set_sink(&kSink)
   |     Ui::render_for_capture(now)     -- re-renders the WHOLE screen through gfx -> lcd::stream_* -> PixelSink,
   |                                        keeping only this strip's rows (the panel is write-only, no readback)
   |     lcd::set_sink(nullptr)
   |     Rle565Encoder -> chunks of kShotChunk -> remote::build_stream_frame (cmd 0x8A) -> usb::send_report
   |        (waits for usb::tx_free(), servicing usb::poll())
   '-- capture_end: Ui::resync() repaints the real panel
 host: decodes RLE565 strips (flags bit0 = last chunk of strip, bit7 = abort) -> PNG
```

A capture leaves the panel content as it is and keeps only the USB IN queue busy for a few hundred ms. The HTTP
path pulls one strip at a time (`capture_begin` / `capture_strip` / `capture_end`).

## 5. Common helpers

Reuse these before writing a new one. Headers under `include/k2/<group>/` unless a path is given.

| Helper | What it is, when to use it | Path |
| :--- | :--- | :--- |
| `Critical` | RAII PRIMASK save / `cpsid i` / restore; nests; no-op on host. Wrap a read-modify-write of a register an ISR also writes (GPIO CRL/CRH shared with the SysTick load guard) | `include/k2/core/critical.hpp` |
| `power::abs_sat`, `magnitude`, `apply_deadband`, `flow_of` | Saturating absolute value (INT32_MIN safe), unsigned magnitude, 10 mA idle deadband, flow direction. Use `abs_sat` instead of `std::abs` / `-x` on a signed mA or mV value | `include/k2/drivers/power_calc.hpp` |
| `round::mw_to_w`, `mv_ma_to_w`, `mv_ma_to_mw`, `div_u32`, `div_u64_to_u32`, `div_i32`, `snap_u32` | Unified integer-only half-away-from-zero rounding (zero float, no 64-bit libgcc divmod via `math_opt.hpp`). Use for all W/V/A/mW display and step snapping | `include/k2/core/round.hpp`, `include/k2/core/math_opt.hpp` |
| `power::max_vbus_mv`, `pd::request_cap_mv` | The monitor's VBUS ceiling (INA226 36 V, INA228/237 48 V) and the request cap derived from it; every trigger path must clamp to it | `include/k2/drivers/power_calc.hpp`, `include/k2/drivers/power_monitor.hpp`, `include/k2/pd/pd_sink.hpp` |
| `K2LOG("[TAG] fmt\n", args...)` | Compact log line: the format stays out of flash, the device sends `msg#<id> args`; IDs come from the append-only `tools/logdb.json`. Use for every fixed-format log line | `include/k2/core/log.hpp`, `include/k2/core/logfmt.hpp`, `tools/logdb.py` |
| `usb::log`, `usb::log_fmt` | Runtime-text log line (max 63 bytes, 16-slot queue); for computed strings only | `include/k2/drivers/usb.hpp` |
| `LogRing` | Fixed byte ring of recent log text feeding `log` and `store save-log`; fed before the on-device log gate | `include/k2/core/logring.hpp` |
| `fmt::format`, `fmt::vformat` | printf-style formatter (%d %u %x %X %s %c, width, 0 flag); no heap, no float, no stdio | `include/k2/core/fmt.hpp` |
| `TextBuf` | Append-only builder over a caller buffer on top of `fmt`; `truncated()` tells; for card text | `include/k2/core/textbuf.hpp` |
| `StrBuf<N>`, `fmt_abs_fixed`, `Throttle`, `EnergyMeter`, `WattHistory` | UI number formatting (fixed-point, hms, age, never a '-'), redraw throttle, energy integration | `include/k2/ui/ui_calc.hpp` |
| `systick::millis / micros / ticks / delay_ms / delay_us`, `set_tick_hook`, `set_delay_hook` | 1 ms time base and DWT-cycle timing; `delay_ms` services USB. Wrap-safe: subtract readings | `include/k2/drivers/systick.hpp` |
| `lcd::Sink` + `PixelSink` | Divert every LCD write into a RAM strip; used by screenshots and host UI tests | `include/k2/drivers/lcd.hpp`, `include/k2/ui/pixel_sink.hpp` |
| `Rle565Encoder`, `rle565_decode` | RLE of RGB565 pixel streams for the screenshot transfer | `include/k2/ui/rle565.hpp`, `src/ui/rle565.cpp` |
| `TxQueue` | Ring of 64-byte IN reports shared by stream frames and log lines; a log line never evicts a frame | `include/k2/core/tx_queue.hpp` |
| `VirtualButton` | Remote-injected button level with a release gap, time in / level out | `include/k2/drivers/virtual_button.hpp` |
| `ButtonDetector` | Debounce plus Short / Long / Hold detection; pure | `include/k2/drivers/buttons.hpp`, `include/k2/ui/ui_events.hpp` |
| `mode_ram::claim`, `K2_MODE_RAM_DRIVE`, `K2_MODE_RAM_SNIFF` | Lease on the overlaid mode RAM; see 2.4 | `include/k2/drivers/mode_ram.hpp` |
| `flashmap::kRegions` | Every flash region above the app with compile-time overlap checks; add a new region here | `include/k2/drivers/flash_map.hpp` |
| `flash::store_allowed`, `region_end` | The guarded erase/program policy; the only way flash is written | `include/k2/drivers/flash.hpp` |
| `fs::Fs` (`read_file`, `write_file` = tmp + rename, `append_file`, `remove`, `rename`, `mkdir`, `list`), `fs_flash` | littlefs wrapper over a `BlockDevice` (real flash or RAM disk); use for all persistent app data | `include/k2/core/fs.hpp`, `include/k2/drivers/fs_flash.hpp` |
| `Store<Hw>` / `storage` | Read-only access to the native e-marker pages over a `view()` seam | `include/k2/pd/store.hpp`, `include/k2/core/storage.hpp` |
| `usbcfg`, `uiprefs`, `cablepref` | Stored settings files `/usb.cfg`, `/prefs.cfg`, `/cable.cfg` (magic + value + checksum, defaults when damaged); model for a new setting | `include/k2/drivers/usbcfg.hpp`, `include/k2/ui/uiprefs.hpp`, `include/k2/chargertest/cablepref.hpp` |
| `session` + `session_store` | 16-halfword record with CRC-16 in backup registers DR22..DR37, survives resets | `include/k2/chargertest/session.hpp` |
| `lz::compress / decompress` | LZ4 block codec for small buffers, bounds-checked, 512 B hash table on the stack | `include/k2/core/lz.hpp` |
| `link_guard::inline_reason` | Is a live sink or an inline load behind the K2? Every active operation asks first | `include/k2/pd/link_guard.hpp` |
| `load_guard` | Pure safety rules of the PA8 test-load pulse (duty <= 95 %, <= 200 ms, VBUS window, MCU <= 70 C) | `include/k2/drivers/load_guard.hpp` |
| `fc_safety` | Voltage band and abort guard shared by every fast-charge trigger; `clamp_to_ceiling` | `include/k2/fastcharge/fc_safety.hpp` |
| `fc_seq` step lists | Timed D+/D- steps built by `qc/afc/accp` and played by `dpdm::play`; tests replay them on a fake clock | `include/k2/fastcharge/fc_seq.hpp` |
| `edges` | D+/D- edge packing, fixed buffer, capture end rule, conversion to Black Box records | `include/k2/fastcharge/edges.hpp` |
| `pdtrace` records | Black Box binary records (PD message, event, VBUS sample) and capture slots | `include/k2/pd/pdtrace.hpp` |
| `dbg::Mux`, `runev::Queue`, `BinLog` | The multiplexed live debug stream (frames, priorities, loss accounting), the charger-test run event ring and the binary K2LOG ring; host reader `tools/k2_stream.py` | `include/k2/core/dbg_stream.hpp`, `include/k2/chargertest/run_events.hpp`, `include/k2/core/binlog.hpp`, `docs/architecture/DEBUG_STREAMING.md` |
| `remote::build_stream_frame`, `Backend` concept, `kCmdIds` | Frame builders and the duck-typed backend seam of the dispatcher; the command id table | `include/k2/core/remote_proto.hpp` |
| `http_api` | Pure routes and JSON for the HTTP link | `include/k2/net/http_api.hpp` |
| `shell`, `lab` | Pure parser of the CDC shell and the data-driven protocol-lab grammar | `include/k2/core/shell.hpp`, `include/k2/core/lab.hpp` |
| `ListState` / `ListView` | Scrolling list: fixed row height, clamped offset, scrollbar only on overflow, redraws changed rows | `include/k2/ui/list_view.hpp` |
| Setup page helpers | Shared header / footer / side labels / scroll arithmetic of the charger-test wizard pages | `include/k2/ui/ui_setup_page.hpp` |
| `CableIdentityList` | The one cable-identity list (Off, built-in chips, saved clones): cached names, selection, armed marker, arm / disarm; shown by the wizard Cable step and Tools -> Spoof | `include/k2/ui/ui_cable_list.hpp`, `src/ui/ui_cable_list.cpp` |
| Widgets | Rounded fills, pills, gauges, chevrons, icons, sparklines (row-streamed) | `include/k2/ui/ui_widgets.hpp`, `include/k2/ui/ui_icons.hpp` |
| `ui_style`, `ui_labels`, `ui_layout`, `ui_viewport` | Palette and fonts, button-panel labels, content / panel geometry for the four rotations, coordinate mapping | `include/k2/ui/ui_style.hpp`, `include/k2/ui/ui_labels.hpp`, `include/k2/ui/ui_layout.hpp`, `include/k2/ui/ui_viewport.hpp` |
| `gfx`, `text`, `blend` | Row-streamed text and fields, UTF-8 + layout, 4-bit alpha blend | `include/k2/ui/gfx.hpp`, `include/k2/ui/text.hpp`, `include/k2/ui/blend.hpp` |
| `result_layout` | Pure Results-screen layout of a charger-test run | `include/k2/chargertest/result_layout.hpp` |
| `emrec`, `emname`, `emjson`, `emlib` | E-marker record codec, auto names, JSON, saved-cable library | `include/k2/pd/emrec.hpp` and siblings |
| `report_card*` | Card record, fingerprint, store, delta, JSON | `include/k2/chargertest/report_card*.hpp` |
| `charger_test::Runner`, `Env` | The pure test runner and the hardware seam its page implements | `include/k2/chargertest/charger_test.hpp` |
| `web_asset` / `tools/embed_web.py` | Gzip the dashboard into flash at build time (K2_NET=1 builds only) | `include/k2/net/web_asset.hpp`, `tools/embed_web.py` |
| Host test kit | `CHECK_EQ`, `CHECK_STR` (`test_util.h`); `FakeLcd`; `ramdisk.hpp` (NOR-semantics RAM block device with power-cut injection: use for any littlefs-backed logic); `fake_remote_backend.hpp`; `fc_fake.hpp` (fake QC charger and clock); `ui_stubs.*` | `tests/` |

## 6. Rules of the road

**Language and memory**

* All new code is C++23 (`-fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`). No `new` /
  `delete`, no heap, no `<vector>`, `<string>`, `<iostream>`, `<format>`, `std::function`. Use `<array>`,
  `<span>`, `<string_view>`, `<optional>`, `<expected>`, `<bit>`, `<algorithm>`. The gate fails on `malloc`,
  `operator new` or `__cxa_` in the map.
* ISRs, the vector table and meta objects keep `extern "C"` and their `section`/`used` attributes. Include
  `k2/` headers before, never inside, an `extern "C"` block.
* Big transient buffers lease the scratch arena (`k2::scratch`, `include/k2/core/scratch.hpp`, owned by core: main loop
  only, one holder at a time), not `.bss` and not the stack (stack gate, 2.4). Buffers that belong to one USB mode go in
  the mode overlay; what must live across loop iterations is a small static in `.bss`. The page arena (`Ui::pages_`)
  and the share record (`Ui::share_rec_`) belong to `Ui`.
* Drivers are self-contained: one header, one `.cpp`, own namespace, own pins/registers/clocks/DMA/IRQ,
  small init/poll/read API. Reaching into another driver's registers or globals is a bug. Protocol logic is
  pure and host-tested.
* Never block the main loop; long operations are state machines with a `poll()`. Anything that waits
  calls `usb::service()`.
* Shared files (`src/ui/ui_pages.cpp`, the remote dispatcher, `k2_remote.py`, `k2proto.js`, `Makefile`): add
  entries, do not reorder or reformat existing ones, so parallel branches merge.

**Logging**

* Fixed-format lines use `K2LOG("[TAG] ...\n", ...)`; commit the regenerated `tools/logdb.json` with the source
  (IDs are append-only and never reused). Runtime strings use `usb::log`. Tag temporary debug lines
  (`[DEBUG-xxxx]`) and remove them before the commit.

**Hardware safety** (details: docs/dev/HW_TEST_PROCEDURES.md, docs/dev/PROTOCOL_LAB.md)

* **VBUS ceiling:** the INA226 on this unit is rated 36 V. Requests are capped by `pd::request_cap_mv` /
  `power::max_vbus_mv` (36 V INA226, 48 V INA228/237); the overvoltage abort (runner per-sample check and
  `Sink::on_vbus`) sits at `pd::overcap_abort_mv` (INA226: ceiling + 5 % = 37.8 V; INA228/237: 55 V); never feed a charger above 36 V into this K2. The
  36 V / 48 V EPR steps are not testable here. QC2 / QC3 / QC3+ are 12 V at most, so a QC 20 V failure is
  expected, not a finding.
* **Phone attached:** never drive D+, D-, CC or PA8 with a phone (a live sink) attached. Every active
  operation goes through `link_guard::inline_reason`; do not add a bypass.
* **No load:** the PA8 test load is not a general tool. It is pulsed only through `k2::load` under
  `load_guard` (bounded duty, time, VBUS window, temperature); what sits behind PA8 is unverified.
* Active triggers above 5 V need a confirm (two OK presses on the device, `--confirm` / `confirm=1` remotely).
* Unattended runs send no trigger, Identify, DFU-failure path or fault test and do nothing that changes
  VBUS. Hardware validation only through `make smoke`. One owner of the K2: tools take the flock in
  `tools/k2_lock.py`. Flash only committed builds (a `-dirty` image fails `tools/hw_smoke.py`).
* The bootloader region (below 0x08003800), the info page and the kept top page 0x080FF800 are never written.
  SRAM above the mapped 96 KB is never touched.

**Build, test, gate**

| Command | What it does |
| :--- | :--- |
| `make docker-build` | Firmware in the `open-k2-builder` image (the host has no ARM toolchain); output `build/open_k2.elf` / `.k2` |
| `make test` | Host unit tests: C++ (`tests/test_*.cpp`, native g++, run in parallel), Python (`tests/test_*.py`) and node (`tests/test_k2proto.mjs`) |
| `make gate` | `tools/gate.py`: build with -Werror, bootloader invariants, stack budget, map check, command-id uniqueness, 64-bit guard, all tests, **sanitizers**, size report. The size report shows image free (WARNING under 4096 B, failure under 512 B), deltas against the branch's last passing gate (`runs/size-track/last-gate-<branch>.txt`; text growth over 1024 B is a warning: explain it in the commit body) and HEAD~1's size_track snapshot, with `tools/size_baseline.txt` as the release reference. A passing gate rewrites the last-gate file and snapshots its build. The sanitizer step (`tools/static_check.sh sanitize`) builds and runs every host test in the `open-k2-builder` image under ASan + UBSan, once with g++ (plus float-divide-by-zero, float-cast-overflow) and once with clang (the same plus local-bounds and implicit-integer-sign-change). The unsigned-integer-overflow and truncation checks stay off because the firmware wraps counters on purpose. All checks are fatal: a report from our code or a failed test fails the gate. Builds are incremental in `build/san-gcc` and `build/san-clang`, with logs in `build/static/sanitize-{gcc,clang}.log`; a changed flag set or image starts clean. The web page tests (node and the Python checks of tools/web and the WebHID flasher, the JS id table) always run, as do the net host tests. `make K2_NET=1 gate` / `make K2_SPECROWS=1 gate` add that variant's firmware build (in `build-net/` / `build-specrows/`) |
| `python3 tools/gate.py --static` | The gate plus `tools/static_check.sh all`: clang-tidy, ARM g++ `-fanalyzer` and cppcheck, counts printed (report only, never a failure) |
| `make perf-check` / `make perf-baseline` | `tools/gate.py --perf-only` / `--perf-baseline`: the gate's `perf` step alone (device `selftest` x3 against `tools/perf_baseline.json`; it never flashes and is SKIPPED, loudly, with no device, an unseeded baseline or another build on the K2), and the baseline refresh (5 runs, minimum). Details in [MATH_SELFTEST.md](../dev/MATH_SELFTEST.md). `K2_HOT_BLOCK=0` builds the no-placement comparison image (gate skips its `hot` and `perf` steps) |
| `python3 tools/gate.py --update-baseline` | Rewrite `tools/size_baseline.txt` from the current build (do it deliberately, in its own commit) |
| `make stack-report` | Worst-case stack depth per entry point (2.4) |
| `make smoke` | Gate, then `--auto-dfu` flash and a read-only exercise of the device; results in `build/smoke/<hash>/` |

Write the host test first for pure logic (`tests/test_<name>.cpp`; add the source to `TEST_CXX_LIB` in the
`Makefile` if it is not header-only). Hardware-facing code is verified on the device. Commit format:
[CODING_STANDARDS.md](../dev/CODING_STANDARDS.md) rule 6b.

## 7. How to add things

**A new page or submenu** (`src/ui/ui_pages.cpp` and `include/k2/ui/ui_pages.hpp` are shared: add, do not reorder)

1. Pure model first (selection, layout, text) in a header, with `tests/test_<name>.cpp`.
2. Page class: `class XPage final : public PageBase` (`draw_static`, `update`, `on_event`, `labels`,
   `list_state`, `leave`) in `include/k2/ui/ui_pages.hpp` or its own `include/k2/ui/ui_x.hpp` + `src/ui/ui_x.cpp`; add
   the `.cpp` to `TEST_CXX_LIB` if host UI tests link it.
3. Register: a member in `Ui` (`include/k2/ui/ui.hpp`), the `current()` / `menu_page()` / `list_state` switches in
   `src/ui/ui.cpp`.
4. Rotation page: add to `enum class Page` (before `Count`) in `include/k2/ui/ui_types.hpp`; submenu: add to
   `enum class Menu` and open it with `Ui::push_menu` (Tools entries: `tool_menu()` in `src/ui/ui_pages.cpp`; Settings: the
   `push_menu` call in `SettingsPage`).
5. Names: `PAGES` in `tools/k2_remote.py`, `PAGES` / `MENUS` in `tools/web/k2proto.js`, the copy in
   `tools/web/k2.html` (`make web-sync`); `tests/test_page_names.py` fails when they differ. Update the
   page counts in this file and `ROTATION_PAGES` in `k2_remote.py` if the rotation grows.
6. Use `ListView`, `ui_labels` and `ui_style` rather than new geometry; check the screen with
   `k2_remote.py screenshot` and the host panel dumps (`K2_DUMP`).

**A new fast-charge protocol**

1. Pure frames / step lists in `include/k2/fastcharge/<proto>.hpp` (timing from docs/protocols/FASTCHARGE_PROTOCOLS.md);
   tests replaying the steps on a fake clock (`tests/fc_fake.hpp`).
2. Add the enum value to `fc::Proto` (`include/k2/fastcharge/fc_engine.hpp`) and the engine state in `src/fastcharge/fc_engine.cpp`;
   voltage rules in `fc_safety`; the scan order in `fc_scan`.
3. Hardware binding in `fctrig` / `dpdm` (D+/D- levels) or `uart2` (UFCS / VIVO); keep the `link_guard` check.
4. Charger test: add `Algorithm` / `Group` values in `include/k2/chargertest/charger_test.hpp` and the step builder in
   `src/chargertest/charger_test.cpp`; extend `report_card` if the card records it (format version bumps with the magic).
5. Surfaces: trigger page (`ui_trigger.hpp`), remote `FC` payload (`remote_proto.hpp`), lab grammar (`lab.hpp`),
   docs/dev/PROTOCOL_LAB.md.

**A new remote command**

1. Take the next free id in the subsystem range declared in `include/k2/core/remote_proto.hpp` (core 0x01-0x1F, debug
   0x20, system 0x30, pd 0x40, tools 0x50, storage 0x60, blackbox 0x70); add it to `enum class Cmd` and `kCmdIds`.
2. Encode / decode in `remote_proto.hpp` (pure, little endian, 64-byte frame: at most 59 request and 58 response
   payload bytes) and the `case` in `handle_request`; extend the `Backend` concept if it needs the device.
3. Implement the backend in `src/core/remote.cpp` (`Remote`), and in `tests/fake_remote_backend.hpp` so the dispatcher
   and HTTP tests compile; add `tests/test_remote_proto.cpp` cases.
4. Mirror the id and name in `tools/k2_remote.py` and `tools/web/k2proto.js` (`tools/web/sync_proto.py` helps);
   `tools/check_cmd_ids.py` (part of `make gate`) fails on a collision or an id outside every range.
5. Anything that drives VBUS, D+/D- is refused inline and above 5 V needs the confirm flag; anything that
   transmits on CC (PD messages, SOP' cable reads) is refused inline outright, and a confirm cannot override
   that: an inline K2 has no PD role of its own. Add the CLI subcommand with `--confirm`. Document it in the
   "Protocol" section below.

**A new driver or module**

1. Pure logic first: header or hardware-free `.cpp`, `tests/test_<name>.cpp` (`tests/test_util.h`), fail before it exists.
2. Hardware: `include/k2/<group>/<name>.hpp` (namespace `k2::<name>`, a header comment saying what and why) +
   `src/<group>/<name>.cpp`; registers through `k2::reg`, pins through `k2::pins` (new pins go into `pins.hpp` with their
   physical function). Call its `init()` from `main` in the right place and its `poll()` from the 20 ms block.
3. A new persistent file: pick a path on the littlefs volume, use `fs::Fs` with a magic + version + checksum, treat a
   missing or damaged file as defaults, document it in the file table below. A new raw flash region is almost
   never right; if it is, add it to `flash_map.hpp`.
4. A new log line: `K2LOG` with a `[TAG]`. A new RAM buffer over a few hundred bytes: check `make stack-report`
   and the size / stack gates.
5. `make gate-quick`; record the `size` delta in the commit body.

---

# Reference

The sections below are the detailed reference for individual subsystems.

## Module map

One namespace per subsystem, headers in `include/k2/<group>/`, sources in `src/<group>/`.

| Namespace / file | Role | Depends on |
| :--- | :--- | :--- |
| `k2::reg` (`regs.hpp`) | Typed register blocks at fixed addresses (`Crm`, `Acc`, `Scb`, `Nvic`, `Spi`, GPIO `Pin`) | - |
| `k2::pins` (`pins.hpp`) | The one pin map, each pin commented with its physical function | `regs` |
| `startup.cpp` | Vector table, meta sections, `Reset_Handler` | `regs` |
| `k2::crm` | 240 MHz PLL; `set_hclk_div` runs the core at 240, 120, 60 or 30 MHz with the peripheral clocks kept where they can be (hardware/K2.md section 2); `full_clock()` raises it before a cycle-timed edge | `regs` |
| `k2::systick` | 1 kHz tick, `millis`/`micros`, busy-wait delays | `usb` (service hook) |
| `k2::i2c` | Two bit-banged buses: FUSB302 (PB10/PB11), power monitor (PB8/PB9) | `pins`, `systick` |
| `k2::lcd` | ST7789V 240x240 on SPI3, streaming pixel writes | `pins`, `usb` (service hook) |
| `k2::accelerometer`, `k2::orientation` | Gravity sensor (LIS2DH12 / SC7A20), bounded I2C polling, pure debounced screen orientation | `i2c`; pure orientation has no hardware access |
| `k2::power` (`power_calc`, `power_monitor`) | INA228/226/237 detection and readout, unit conversion; display smoothing (`smoothing.hpp`, pure One Euro filter) | `i2c` |
| `k2::pd` (`pd.hpp`) | Pure PD decoding: PDOs, e-marker VDOs, message names | - |
| `k2::fusb302` | PD PHY driver: CC detection, Source_Capabilities, e-marker scan | `i2c`, `pd`, `usb` |
| `k2::fmt` (`fmt.hpp`) | printf-style formatter with width and zero pad, no libc stdio | - |
| `k2::usb` + `usb_descriptors.cpp` | TinyUSB glue, HID log channel, descriptors | `fmt`, `systick` |
| `k2::flash` (`flash.hpp`, `flash.cpp`) | Flash controller restricted to an allow-list of the DFU marker word; programming runs from RAM (`.ramfunc`) | `regs`-free (raw volatile) |
| `k2::dfu` (`dfu.hpp`, `dfu.cpp`) | `enter()`: log, flush, clear marker, verify readback, system reset | `flash`, `usb`, `systick` |
| `k2::fault` (`fault.hpp`, `fault.cpp`) | Fault handlers: `[FAULT]` log lines (stack overflow = `SO`), then detach + reset; `DEBUG_FAULT` trigger | `usb`, `crm`, `systick`, `mpu` |
| `k2::mpu` (`mpu.hpp`, `mpu.cpp`, pure maths in `mpu_calc.hpp`) | The MPU no-access stack guard region (`guard`, `disable`) | none |
| `k2::emrec` (`emrec.hpp`) | Pure: 66-byte e-marker record, library table codec, text decode | - |
| `k2::store`, `k2::storage` | Guarded flash store over `flash` (header-only `Store<Hw>`; `storage.cpp` is the real-flash wrapper) | `flash`, `emrec`, `fusb302`, `usb` |
| `k2::emk_spoof` | E-marker emulation: pure `respond()` (quirk rows in order, first match wins, then the implicit Discover Identity answer, then the unmatched policy), plus arm/disarm over `fusb302::set_sop_prime_hook()` / `send_sop_prime_frame()`; unmatched SOP'/SOP'' requests are logged as `[EMK] unmatched ...` and the last 4 are kept (`emk_quirk::SeenLog`, remote EmLib op 7) | `emrec`, `emk_quirk`, `fusb302`, `usb` |
| `k2::emk_quirk` | Pure per-cable quirk table (Linux-kernel style): a `Row` is sop + request match (header value/mask, up to 2 data-word value/mask) + reply (Ack / Nak / Busy / Raw words); `Quirks` = flags (`kQSopPP`, `kQMsgIdEcho`), unmatched policy (Ignore / Nak / NotSupported), up to 8 rows; block codec (3-byte head + 52-byte rows, 419 B max); built-in rows for the two OnePlus cables | none |
| `k2::emk_learn`, `emk_learn_hw` | Learn: pure plan (Discover Identity, Discover SVIDs, Discover Modes per SVID, seeded vendor commands, optional header sweep) that records every reply as a quirk row; `emk_learn_hw` runs it over `fusb302::cable_session()` / `cable_exchange()` (32 ms reply timeout, blocks the main loop for the run) and keeps one transcript for `emarker learn` / `learned` / `save` (EmLib op 6). RAM: the learned record and quirk table live in the armed spoof's own buffers (`emk_spoof::scratch_record()` / `scratch_quirks()`; learn is refused while a spoof is armed, and arming afterwards invalidates `last()`, so save a clone before arming), and the transcript is a packed 320-byte buffer (`Result::entry(i)` decodes; a seed with 6 VDOs and a 7-object answer is 63 bytes), so the tool costs about 350 bytes of static RAM. A seed is structured (SVID + command, up to 6 VDOs) or raw (the exact VDM header word, up to 6 VDOs; the request payload limit of one frame, 57 option bytes, holds one full raw seed plus a smaller one), and an entry bigger than a 58-byte response is fetched in word chunks (`[6, 2, i, first]`); the stack budget gate has little slack | `emk_quirk`, `fusb302`, `storage` |
| `k2::pd::oppo::Probe` (`oppo_probe.hpp`), `pd::Sink::request_dr_swap` / `oppo_start`, `fusb302::oppo_start/stop/result` | **Built only with `K2_OPPO_PROBE=1`** (`include/k2/core/build_config.h`, default 0; `make docker-build K2_OPPO_PROBE=1`; about +4.5 KB text, +232 B .bss). Without it the sequencer, `oppo_probe.cpp`, the sink's DR_Swap and role plumbing (the role bit in `take_tx`, the SWITCHES1 sync), the `[OPPO]` logs and the remote handlers are not compiled, `Cmd::OppoProbe` 0x4D stays reserved (the id table) and answers UnknownCmd, and the image matches the one without this feature. `k2_remote pd oppo-probe` / `oppo-power` then say "not in this build". The host tests build it only with the flag too: `make test K2_OPPO_PROBE=1` (its own `host-build-oppo/`; `make gate K2_OPPO_PROBE=1` builds the firmware and runs the same). This is the lab OPPO / OnePlus probe (SVID 0x22D9). The sink can start a DR_Swap itself (`request_dr_swap`: one AMS, answer window `kDrSwapMs` = 200 ms, Accept flips `dfp()`; Reject / Wait / Not_Supported / timeout / no GoodCRC keep the role; any hard reset, Soft_Reset or detach restores UFP; every SOP header the sink sends carries the role bit, and the driver mirrors `dfp()` into SWITCHES1 right after the frame that moved it so the chip's GoodCRCs match). The pure `Probe` sequencer (owned by the sink, cold) asks for one message at a time - DR_Swap to DFP (`--skip-swap` skips both swaps), AUTH `0x22D9A11F` + 4 host-drawn words, POWER `0x22D90001` + 0, EXAPDO `0x22D90002` + 0, DR_Swap back, Get_Source_Cap - only when the line has no open AMS (ours or the source's), nothing of the sink's is queued, and it has been quiet for `kGapMs` = 60 ms. While it waits for an answer the sink starts nothing of its own (`ams_open()` gates its Get_Source_Cap, PPS status, EPR info, the Xiaomi opener, Discover SVIDs and the Apple tick; `trigger()` is Busy). Each step records ack / nak / busy / reply / not_supported / timeout / tx_fail with the raw words (`[OPPO] step=...` lines); the result holds the caps before and after and their per-slot diff. The probe counts as a CRC demand while it runs. Remote: `Cmd::OppoProbe` 0x4D (`[0, part]` status in six parts, `[1, flags, steps, 4 x u32]` start, `[2]` stop, `[3, flags, mv, ma]` `oppo-power` through `pick_power` + the UI trigger, lease above 5 V); refusals carry `pd::oppo::Refusal` (busy, inline, not partner, no contract, not at 5 V, running). `Remote::ports_busy()` is true while it runs. `k2_remote.py pd oppo-probe` attaches at 5 V first when there is no contract (`--no-attach` refuses instead) | `pd_sink`, `fusb302`, `remote` |
| `k2::eeprom` (`eeprom.hpp`, pure rules in `eeprom_calc.hpp`), `i2c::probe` / `i2c::read_word` | Lab dump of the external 24Cxx EEPROM (8-bit address 0xA0 = 7-bit 0x50..0x57), **`K2_EEPROM_READ`** (Makefile default 1, about +620 B; 0 = ops 0/1 answer UnknownCmd, `eeprom.cpp` is not built unless the next flag is 1). The read path is an address-only probe [S dev+W P] and a random-address read [S dev+W word... Sr dev+R n P]. At boot `check_calibration()` performs one fixed 12-byte read at 0x04 on the INA bus and classifies the three settings EEPROM calibration trims for the detected power-monitor chip. Gain trims must be within 10% of their chip's full-scale count and the current-zero trim within 1%; a missing EEPROM or unknown chip is "absent", not a warning. The trims never alter Open-K2's readings. Corruption logs once (`[CAL] stored trims corrupt ...`) and arms one calm caution footer the first time a page with a footer is opened: `Trim issue. Readouts OK`. `GET_STATE` part 4 and `k2_remote.py info --json` expose `cal.status` (`absent|ok|corrupt`) and all three signed values. The one write is op 2 `cal-clear`, **`K2_EEPROM_CAL_CLEAR`** (Makefile default 0: the shipping image has no EEPROM write; 1 = lab build): a compare-and-swap on the 12 calibration trim bytes 0x04..0x0F of the 24C16 on the INA bus (0x50, one-byte word address), the page-aligned range ending at the 16-byte page boundary (`static_assert`). The payload is only the 12 expected old bytes; the firmware reads the area, refuses (`Mismatch`, nothing written, replies what it read) unless it equals them, then writes 12 zero bytes in one page write (address, range and value are `constexpr` in `eeprom_calc.hpp`, no host-supplied address, length or data), polls ACK for the write cycle (at most 10 ms, calling `fusb302::service()`), reads back and replies `[err, flags, before[12], after[12]]` (err 0 ok, 1 mismatch, 2 read failed, 3 write NACK, 4 write-cycle timeout, 5 readback not zero; flags bit0/bit1 = before/after valid). Busy while a charger test runs, BadLength for any other payload size. The op reuses the existing register-write routine `i2c::write(bus, dev, word, data)` (word address, then the data bytes); only `eeprom.cpp`'s `CalChip` calls it with the EEPROM address, and only when `K2_EEPROM_CAL_CLEAR=1`. Remote `DebugEeprom` 0x2B: `[0, bus]` probe (bus 0 = FUSB302 bus PB10/PB11, 1 = power-monitor bus PB8/PB9) answers `[bus, ack_mask, dev7, 4 x 4 sample bytes]` (the four samples are 1-byte-address reads at word address 0 from the lowest answering device); `[1, bus, abytes, sel, off u16, len <= 32]` read answers `[err, off u16, n, data]` (`locate()` refuses before the bus: abytes 1 = 24C01..24C16 with address bits 8..10 in the device address and no read across a 256-byte block, 2 = 24C32 and larger). Busy while a charger test runs. The addressing guess is the host's (`tools/eeprom_dump.py`: a one-byte chip repeats its window, a two-byte chip's advances; a blank chip needs `--addr-bytes`), so it costs no flash. `k2_remote debug eeprom probe [--bus fusb|ina]`, `debug eeprom dump --out FILE [--size N] [--addr-bytes 1|2] [--sel 0-7]`, `debug eeprom cal-clear --expect HEX24 --yes` (the host first reads 0x00..0x0F and refuses unless 0x04..0x0F match, then sends op 2, then reads 0x00..0x0F again and checks that 0x00..0x03 are unchanged and 0x04..0x0F are zero) | `remote`, `i2c` |
| `k2::pd::Listen` (`pd_listen.hpp`), `fusb302::listen_start/stop/status` | Lab listen attach: first a forced detach (Rd off, both CC lines open, held until VBUS < vSafe0V = 0.8 V from `sink_vbus()` or 1.5 s, the wait a `dropping` phase advanced from `poll()`; the scan and the idle wake stand still meanwhile; `no_detach` skips it), then Rd on (legacy attach), Auto-CRC off, CONTROL1 passive profile (receive SOP, SOP', SOP''), for 1..30 s (default 10), and nothing is ever transmitted: `g_tx_allowed` is forced false, `service()` counts each frame (`pdtrace::rx` already logged it, so the Black Box and `k2_stream timeline` show it) and skips `handle_frame` and `active_tick`. Purpose: a brick queries its genuine cable with SOP' Discover Identity and a vendor challenge that a normal sink never hears answered. VBUS is logged at Rd off, at Rd on (with which condition ended the wait) and at the end. The pure `Listen` class holds the phases (`state()`: 0 idle, 1 listening, 2 dropping; `settle()` ends the detach wait, the window counts from Rd on), the refusals (`ListenRefusal`: bad arg, busy, inline, Rd pinned at boot, spoof or Ra armed, already running) and the end reason (`ListenEnd`: done, stopped, lost the port); another owner calling `unit_detach/attach/hold` or `rd_for_run*` ends the window as Lost, and the spoof hook, Ra or an inline link appearing mid-window does the same. At the end Rd goes off and the K2 is in passive idle; the normal passive scan re-attaches. Remote: `Cmd::Lab` op 2 (`[2, 1, secs, port]` start, a fifth flags byte with bit 0 = no detach, `[2, 0]` stop, `[2, 2]` status, reply state 2 while Rd is dropped; `Remote::ports_busy()` is true while a window runs); `k2_remote.py lab listen-attach [--secs N] [--port top\|bottom] [--no-detach]` (the port is only a label: the top plug and bottom receptacle share the CC nets). Cold code | `fusb302`, `pdtrace`, `remote` |
| `k2::net` (HID+Net mode, `K2_NET=1` only) | lwIP netif over CDC-NCM, DHCP server, `[NET]` counters | `usb` |
| `k2::http_server` (HID+Net mode, `K2_NET=1` only) | lwIP raw-TCP HTTP on port 80 over the `k2/net/http_api.hpp` routes, gzip dashboard from flash (`tools/embed_web.py`), `[HTTP]` counters | `net`, `remote`, `capture` |
| `k2::pd_phy`, `pd_passive`, `pd_link`, `link`, `link_guard` | PD PHY register profiles, the passive-mode policy, attach/detach and inline-load detection (see "PD driver model") | `fusb302`, `pd`, `power` |
| `k2::pd_sink`, `pd_identify`, `pd_engine`, `pd_ext`, `pd_vdm`, `pd_source` | Trigger engine (Request, PPS/AVS, voltage-cap safety), Identify sequencer, read-only decoder, extended messages, VDMs and SVID table, source-cap storage | `fusb302`, `pd` |
| `k2::pd_rescan`, `pd_ccscan`, `pd_emarker_plan` | Rescan policy, CC pin choice, e-marker mode (Vconn or Sniff) | `pd`, `fusb302` |
| `k2::pdtrace`, `pdtrace_link` | Black Box: RAM ring of binary records, trigger-frozen captures, remote 0x70, link summary text | `fusb302`, `power` |
| `k2::bbstore` | the debug ring's kind, the shared CRC, the recorder's idle gate, the boot purge of the flash captures older firmware wrote | `ringlog`, `flash` |
| `k2::emlib`, `emrec`, `emname`, `emjson` | E-marker library (files in /emk), 66-byte record codec, auto names, JSON export. Files are K2E1 (98 bytes: the 66-byte record) or K2E2 (the same 98-byte head with magic K2E2 followed by the quirk block of `emk_quirk`); old K2E1 files still load with no rows, firmware older than K2E2 skips K2E2 files. Native pages are only read (they lie inside the volume) | `store`, `flash` |
| `k2::usbcfg`, `usb_pma` | Stored USB link setting (/usb.cfg on the littlefs volume) and the packet-memory budget per mode | `flash`, `usb` |
| `k2::session`, `session_store` | PD session record kept in backup registers across resets (see "Session record") | `pd_identify` |
| `k2::bootmode` | Self-powered boot modes (PLUS / OK held at reset): Rd on CC2 / CC1 | `fusb302`, `buttons` |
| `k2::idle`, `idle_cfg`, `idle_hw` | Idle power. `idle` is the pure Active / Dim / Off machine (no VBUS: Off after the timeout; VBUS present stops at Dim; VBUS change and any press count as activity), `idle_cfg` the stored record (flash saved 2 s after a change, never while busy), `idle_hw` the glue: backlight PWM (`lcd::set_brightness`, PB7 TMR4_CH2), `lcd::panel_sleep`, painting stopped, `crm::set_hclk_div` (`idle::clock_div`: 120 MHz by default and at the least, Dim and Off included; 240 MHz for 2 s from VBUS coming up, from a key press to the end of a page switch, and while a tool, a fast-charge run or a cycle-timed driver runs plus 2 s; no slower clock inside a PD exchange). Remote 0x37 reaches every lever; saved levels are 10..100, a remote 0 % lasts until reboot. Settings > Display edits the persisted part | `lcd`, `crm`, `ui`, `flash`, `dpsniff` |
| `k2::bootinfo`, `bootinfo_hw`, `bootscreen`, `bootscreen_hw`, `qr`, `qrshare`, `qrshare_records`, `qrview` | What this boot decided, as data: the K2B1 text (firmware identity first, then the key mask, pin levels, the one Rd move, SWITCHES0 readbacks at ~50 ms / ~600 ms / ~3 s, the first FUSB302 writes), the remote command 0x35 and the LCD screen (QR code + three lines). `qr` is a thin face on the vendored Nayuki generator (`third_party/qrcodegen`), `qrshare` the generic share frame (record types, CRC32, base45, multipart parts, and the host-side parser/assembler; `docs/features/QR_SHARE.md`), `qrview` the QR layout and drawing on the panel. See "Boot info" | `fusb302`, `boottrace`, `adc`, `power`, `lcd`, `scratch` |
| `k2::twin` (`twin`, `predict`, `library`, `learn`, `usbdata`, `present`, `live`, `wire`), `twin_hw` | Device twin, see `docs/features/DEVICE_TWIN.md`. Pure: the profile and `predict()` (the contract a stored device would get from a source list, and what limits it), the 40..129-byte "K2T" record (v1 and v2, CRC16) and learning/merge rules, the USB-data decoders, the one-line texts, the live-proof `Runner` over an `Env` seam, and the remote wire codec (`Cmd::Twin` 0x63). `twin_hw` is the glue: the flash library (`/twin/NN.twn`, 12 twins, via `k2::storage`), learning from `fusb302::identify_status()`, a sniffed Request or an inline interrogation (`fusb302::interrogate_*` over the pure `pd::Interrogate` sequencer, `pd_interrogate`, the one confirmed inline TX exception; the automatic hand-back's single Hard Reset is the other, `k2/core/handback.hpp`), and the live proof over `fusb302` (the Get_Sink_Cap override seam, `sink_request`, `sink_release`). The page is `TwinPage` (`ui_twin`: a list and a per-twin detail with Prove / Re-learn / Delete, spec in `docs/ui/UI_SYSTEM.md` section 9), the shell commands live in `shell.cpp` / `shell_hw.cpp`. A live run is a test for the stop report (`BusyWhy::TwinRun`) | `pd`, `pd_sink`, `pd_identify`, `usb_link`, `fusb302`, `storage`, `power` |
| `k2::dpdm`, `qc`, `afc`, `accp`, `vooc`, `uart2`, `fc_engine`, `fc_scan`, `fc_safety`, `fctrig`, `fastcharge_classify` | Fast-charge: D+/D- matrix, QC/AFC/FCP/SCP/VOOC, one-click scan, trigger safety rules, passive classifier | `i2c`, `power` |
| `gfx`, `text`, `blend`, `ui*`, `buttons` | Renderer, fonts, UI pages, button state machine | `lcd`, drivers |
| `k2::pdstress` (`plan`, `engine`, `score`, `dist`, `result`, `journal`, `digest`, `store`) + `PdStressSession` + `PdStressPage` | **Built only with `K2_PDSTRESS=1`** (off by default since 2026-11-12, `include/k2/core/build_config.h`: the Tools list ends at Loop probe, remote 0x55 answers UnknownCmd, the `pdstress` shell commands answer "not built in", the /ps stores leave the default volume budget; the host tests always build it). PD Stress: renegotiation stress of the attached charger, scored (0 = ideal). Pure plan / engine / score / histograms / result blob / reboot journal over an `Env` seam; the session binds it to `fusb302::sink_request`, the power monitor and the file system, lends the charger test's record buffer and puts one footer line on the page that is up. `digest` reduces a result blob to per-sequence verdicts, `store` keeps the newest 8 results the user saved (`/ps/xxxx.psr`). The page (Tools > PD Stress, `Menu::PdStress`, `src/ui/ui_pdstress_page.cpp`) is a two-step wizard (Sequences, Review), then Running, Results (Save result / Discard) and a per-sequence Detail; the run stays in the session, so it goes on with the page closed. Shell first: remote command 0x55, CDC `pdstress`, host `tools/pd_stress.py` (run, rescore, report). See `docs/features/PD_SPEC_CHECK.md` and `docs/ui/UI_DESIGN.md` 4.5 | `pd`, `fusb302`, `power`, `bbstore`, `ChargerTestSession` (record buffer) |
| `k2::pdspec` (`plan`, `analyze`, `engine`, `result`) + `PdSpecSession` + `specsec` (the charger test's spec section) | **`K2_PDSPEC=1`, the default** (`include/k2/core/build_config.h`; the host tests always build it). PD Spec Check: a no-load pass of spec checks over the attached charger (fixed-level pairs up and down, PPS 20 mV steps, PPS and EPR keep-alive timeouts, Hard Reset and detach recovery), each measurement judged against a named spec limit, pass / fail / skip per check and a penalty score (0 = ideal). Pure plan / capture analysis / engine / result blob over an `Env` seam; the session (`src/ui/ui_pdspec.cpp`) binds it to `fusb302::sink_request` and the sink's keep-alive silence, the power monitor and the transition capture (`transcap`, analysed in place), and keeps the result in RAM, and the card store keeps a Done run. Its page is **Tools > PD Spec** (`PdSpecPage`, `include/k2/ui/ui_pdspec_page.hpp`; the run is `PdSpecSession::start_waiting()`; the charger test's Deep level no longer has a spec stage since 2026-11-28): 41 checks in six groups (`specsec::kToolOrder`, `include/k2/chargertest/spec_tool.hpp`), a Done run saved as the PD SPEC section of the charger's card (`report_card::hw::put_spec`). Also started by remote command 0x5A, host `tools/pd_spec.py` and `k2_remote pd-spec` (`PdSpecSession::start()`). **The per-transition list is a second switch, `K2_SPECROWS=1`** (needs `K2_PDSPEC=1`; off by default since 2026-11-17, the shipping `K2_WEBUSB=1 K2_PDSPEC=1 K2_PDSTRESS=1` image has no flash for it): the engine's row projection and fixed-level marking, the row texts (`spec_rows.hpp`, `spec_text.hpp` `rowtext`) and the remote `0x0B [8, off16]` form exist only with it; since 2026-11-28 nothing on the device lists or stores the rows (the Deep stage and its detail list are gone) and the form answers total 0. Without it `0x0B [8]` answers BadLength (the older-firmware answer, which `k2_remote` reads as no rows); the journal format byte stays 5 either way, and a leftover `spt.rec` is ignored. The flag changes struct layouts (`TransRec`, `Engine`, the journal), so it is whole-tree: the host tests run both ways (`make test` with it off, `make test-specrows` with it on in `host-build-rows/`) and `make K2_SPECROWS=1 gate` builds the firmware with it in `build-specrows/`. See `docs/features/PD_SPEC_CHECK.md` | `pd`, `fusb302`, `power`, `transcap`, `ChargerTestSession` |
| `k2::loopprobe` (`loop_probe`, `loop_cc`) + `loopprobe::hw` + `LoopProbePage` | **Built only with `K2_LOOPPROBE=1`** (off by default since 2026-11-16: -9 KB; the remote command 0x57 answers UnknownCmd without it). HID-cable loop probe, a 5 V research lab (`docs/features/LOOP_PROBE.md`). Pure: the 399-byte record and its layout, the flash file (`LPR`, CRC-16), the boot check that closes a run a reboot cut in the CC step, and the step `Runner` over an `Env` seam. `loopprobe::hw` binds it to the power monitor, ADC, USB line state, backlight, `dpdm`, the FUSB302 sniff and `fusb302::loop_cc_hold`, and keeps `/lp/last.rec`. The page (Tools > Loop probe) owns the runner, `Ui::tick` polls it, `BusyWhy::LoopProbe` keeps other tools out; the result goes out as the LOOP share type and through remote 0x57 (read only) | `power`, `adc`, `usb`, `lcd`, `dpdm`, `fusb302`, `fs` |
| `main.cpp` | Bring-up order and the service loop | everything |

Pure logic (`pd`, `fmt`, `power_calc`, `net_frame`, `ui_calc`, `ui_layout`, `text`, `blend`,
`buttons`) has no hardware access and is covered by host tests.

## PD driver model

The FUSB302 is passive by default: on the meter screen the chip only listens, with Auto-CRC off and SOP, SOP' and SOP'' receive enabled, so a charger-to-device conversation is decoded without the K2 answering and without disturbing it. The register profiles live in `pd_phy`; `pd_passive` holds the policy for that mode and `pd_link` the attach, detach and inline detection (a device load inline with a source) that decides what the K2 may do. `link` / `link_guard` refuse any active operation while a live sink or an inline load makes it unsafe.

**Passive mode means no CC transmit at all.** While passive, the driver never puts a frame on CC. It sends no GoodCRC auto-reply (Auto-CRC stays off), no Reject/Accept/Soft_Reset answer and not even a Hard Reset. This holds in the window before the inline/topology decision and at every CC re-selection, where a link between two other devices is live. The only sends come from an active user feature (trigger, charger test, spoof, Read cable, Identify, probe, re-read, Get_Source_Cap, VCONN swap, self-powered sink mode). The choke point is the driver's `transmit()` / `send_sop_prime_frame()`. They refuse and log (`[FUSB302] TX refused (passive)`) whenever no active feature demands the wire. The flag is the same `pd::crc_demand` that drives Auto-CRC, recomputed in `active_tick()` (default false, cleared on detach/init).

**Who may keep Rd (CC pull-down) presented.** Rd is demand-driven (`pd::rd_demand`, `pd::rd_lines`); Auto-CRC is a wider demand (`pd::crc_demand` = Rd demand plus the armed e-marker spoof, which needs the GoodCRC but must never present Rd). Each owner has a lifetime and none may outlive it:

| Owner | Lifetime |
|---|---|
| Boot-mode pin (PLUS / OK held at boot) | the session; `cc_detach` refuses it. Written by `self_power_early` right after `i2c::init` (SWITCHES0 = the pin's Rd bits, both CC switches closed, PC13 low) |
| Inherited pin (plain boot after a warm reset, `sysreset::warm`, AND the pin mark says the previous boot held a pin) | the pin mark (backup register DR21, `k2/drivers/pin_mark.hpp`, encoding in `bootmode::pin_mark`) is written with `g_boot_pin_rd` by `set_boot_pin` and cleared by `self_power_release()` and the factory wipe. A charger-powered K2 that resets keeps its Rd; a HID-powered one (no pin, so no mark) boots passive after a cold start, a flash, `reboot` or a watchdog. The FUSB302's own SWITCHES0 is never read for this decision (after a flash it holds the power-on 0x03 or a reread's Rd). `self_power_release()` ends the pin when no run resumes on it (no journal, BACK held at boot, a resume abandoned). `self_power_early` writes SWITCHES0 before it closes the CC switches, so the chip's power-on Rd never reaches the connector |
| Run Rd (`rd_for_run`, unit attach, the re-read's own attach) | until `rd_for_run(false)` / unit detach / the re-read release (30 s after a finished run, at once on abort or failure). The re-read release only ends an attach nobody took over: `reread_take_over()` (called by `sink_request` on every accepted Request, a PD Stress run start and a twin live start; `rd_for_run`, `unit_*` and `cc_detach` clear the flags too) hands the attach to the new owner, and the timer never fires on it. It never fires while a run owns the line (`g_run_owner`) either; its linger starts over when the run ends (hardware 2026-11-11: it cut a PD Stress run at a Soft_Reset step) |
| Sink operation in flight (Request, transition, abort, EPR, Identify, probe, re-read, prepare, Get_Source_Cap, VCONN swap) | while active plus the 300 ms Auto-CRC linger |
| Held trigger contract | until `pd release` / detach; never times out. A user trigger on a contract a re-read made takes the re-read's attach over (`reread_take_over`), so the re-read's 30 s release is cancelled for good: after the `pd release` the 5 V contract and the Rd stay up until `pd-reread --abort` (see the paragraph below the table) or a detach |
| Ready, unheld contract | `kSinkIdleLingerMs` (30 s) after the last engaged pass, then `contract_expired`: release to 5 V if the contract is not 5 V SPR, else detach the sink (Rd off) |
| Armed e-marker spoof | Auto-CRC only, never Rd |
| Forced line, Ra mode, passive scan | scan restrictions, never an Rd owner outside their run; cleared by `reread_abort` / `cc_detach` |

`fusb302::reread_abort()` (`pd-reread --abort`, PdReread 0x47 op 2) is the one lab release: it stops a re-read and ends the attach whoever made it. The re-read's own attach goes on the housekeeping release path at once; an attach a lab command took over (`pd attach` / `pd request`, a finished re-read's Rd, also after `pd release`) has no owner flag left, so the abort adopts it (`[REREAD] abort: lab-held attach adopted`: the run-start Rd and the Ready contract are marked the re-read's and released the same way, back to 5 V first when the contract sits at another voltage). Refused with `false` (the remote answers Busy, nothing changed) while a run owns the line (`g_run_owner`, or `Ui::ports_busy()`: charger test, PD Stress, twin run) and inline (a real sink's Rd must not be touched). The boot-mode pin and a running Identify / probe are their own owners and stay. It was extended rather than adding `stop --detach`: STOP (0x4B) is the host's dead-man 5 V release and must not take Rd away from a link a tool is using, while "end the lab attach" is exactly what `--abort` already promised (host tests `test_abort_*` in `tests/test_fusb302_scan.cpp`).

`fusb302::cc_detach()` (`debug detach`) is the real CC-level detach: every owner above is dropped, the sink forgotten, and Rd stays off for `kRdHoldMs` (1.5 s, longer than the source's detach debounce) before the idle Rd returns.

**When the unattached CC scan runs** (`detect_cc_orientation`, paced by `pd::ScanPace` in `k2/pd/pd_scanpace.hpp`, host test `tests/test_scan_pace.cpp`):

- The scan runs every `kScanPeriodMs` (500 ms) while no line is attached.
- A kick brings the scan to the next poll, at least `kScanKickMinMs` (60 ms) after the last scan. The kicks are a no-Rp detach (`DetachReason::Cc`), VBUS rising through 3.5 V (`sink_vbus`), and the ADC Rd window naming a new line (`sink_cc`). Only edges seen while unattached count.
- Every detach first restarts the period (no scan runs while attached). A VBUS-low or dark detach, whose Rp is still there, therefore waits a steady 500 ms before the same line is latched again (the old 25-poll tick gave 0..500 ms by chance).
- A kick only moves the scan earlier. The Rd hold and the idle wake's reading window still gate it, and the scan's pick stays the same.

Reason: a source sends its offers within a few hundred ms of seeing a sink's Rd. At the old fixed 2 Hz the K2 routed its receiver after Source_Caps / Request / Accept had passed, decoded PS_RDY first, had no caps and fell back to "USB DATA" (NOVOO -> K2 -> Legion side port, 2026-11-11).

The Rd-window re-check of an attached line (`cc_window_recheck`, `pd::rd_window_override`) also moves a line that itself reads low (no Rp) to the other net when that net sits in the window, confirmed by the comparator. The scan's own first choice (`pd::rd_window_line`) still treats a low other net as ambiguous. Inline, the sink's second Rd grounds the unused net through the K2, so "one net in the window, the other at 0 mV" is the normal look of a latch on the wrong line.

Active operations exist for three things only:

1. **Trigger** (`pd_sink`): Request for a PDO or a PPS/AVS voltage, GoodCRC and PS_RDY handling, release to 5 V, hard reset. The voltage cap is checked in the engine, not only in the UI. When the source advertises SVID 0x2717 (Xiaomi), `pd_sink` also handles the Xiaomi Mi Turbo Charge authentication handshake (unstructured VDM sequence 0x27170201..0x2717020A) and sends the correct responses, after which the charger unlocks extended PPS ranges (20 V 6 A / 120 W on CUKTECH 10, 20 V 10.5 A / 210 W on larger units).
2. **Identify** (`pd_identify`): a sequencer that asks the partner for Discover Identity, SVIDs, modes and Get_Sink_Cap and records which steps answered.

Everything else (`pd_engine`, `pd_ext`, `pd_vdm`) decodes what is seen. Message preambles matter: SOP (the partner) is used for the trigger and Identify, SOP' (the cable plug) for the e-marker. `pd_emarker_plan` picks the e-marker mode: Vconn (nothing attached or VBUS under 800 mV: the K2 powers the cable and sends SOP' Discover Identity) or Sniff (a source is attached: the K2 only listens for the identity it requests). Rescan policy and CC pin choice are in `pd_rescan` and `pd_ccscan`.

## HID-cable loop guard (the 5 V lock)

The hazard: the K2 on a charger, and a cable from its PD-bus port back into its own left (HID) port. The HID port is USB 2.0 and 5 V only, and its VBUS then follows the PD bus, so any contract or trigger above 5 V puts 9-36 V into it. The guard (`include/k2/core/loop_guard.hpp`, pure `Detector` and `Enforcer`, host test `tests/test_loop_guard.cpp`; the hardware half `src/core/loop_guard.cpp`) sees the loop from three signals the K2 already has, and while it holds the lock nothing may raise VBUS above 5 V. Not verified on hardware yet (ROADMAP).

**Signals, sampled every 20 ms** (`loopguard::poll(now)`, one call in `slow_tasks` of `src/core/main_loop.cpp` right after `adc::poll`, before `Ui::tick`, so the tools see the lock in the same pass): the aux rail (`adc::Snapshot::aux_mv`, PA0 behind the 11:1 divider: the HID port's VBUS), the PD-bus VBUS (`power::vbus_fast_mv()`), and `usb::host_active()` = started AND configured AND not suspended. TinyUSB has no VBUS sensing here, so after a PC is unplugged the device stays "mounted" but suspended; a stale "configured" must neither block the suspicion nor clear a lock. A negative reading (no snapshot, no monitor) counts as absent, never as a loop.

**Rules (`Detector`):**

| Rule | Condition | Effect |
|---|---|---|
| Certain | aux > `kCertainMv` 5.8 V (no USB 2.0 host gives that: 5.25 V max plus divider tolerance) | locks on the first sample |
| Suspected, "the rail follows VBUS" | aux crosses `kAuxPresentMv` 4 V up within `kRiseWindowMs` 100 ms of VBUS crossing `kVbusPresentMv` 4 V up (either order), no active host | locks at once (no waiting window) |
| Suspected at boot | the first sample with both readings known already shows both up, no active host (no order known) | locks at once (the safe side) |
| Clear: separate supply | aux >= 4 V while VBUS < `kVbusOffMv` 1 V for `kSeparateMs` 60 ms (VBUS cut, the rail stays: a loop cannot do that) | unlocks |
| Clear: rail gone | aux < `kAuxGoneMv` 3.5 V (`rdintent::kHostAuxMv`, the HID port is empty) for `kClearMs` 1 s | unlocks |
| Clear: host | an active host for 1 s with aux <= `kHostMaxMv` 5.5 V | unlocks; a host never clears a lock while aux is above what a host gives |

Why this rule: in a loop the HID rail is fed from VBUS, so the two rise and fall together. A passive K2 presents no Rd, so the charger switches VBUS on only when the loop cable brings the HID port's Rd. The K2 then boots with both rails up, which the boot rule takes.

Never suspected:

- a rail that was up before VBUS appeared (a PC plugged in first, a K2 running from a PC and then a charger attached, a charger that cuts VBUS while the rail stays, such as a USB-A port that switches off every ~6.5 s with no load);
- VBUS up long before the rail (a charger first, then a PC or a 5 V brick on HID).

That holds with the K2's USB link off (`usbcfg`, the default), where a PC never becomes an active host, so an HID-powered K2 runs charger tests unlocked. An earlier rule (both up with no host for 3 s) locked exactly that setup and was replaced (user decision 2026-11-11).

Both rails use hysteresis (up at 4 V, down below 3.5 V), so a sag into the band is no fall and its return is no rise. A reading that is unknown (negative) is skipped: it neither moves the order nor proves a clear. The certain rule's 5.8 V sits above the host clear band's 5.5 V. `events()` counts the lock events (None -> locked) since boot; `rise_gap_ms()` is the time between the two rises at the last both-up edge (-1 = no order known); `last_clear()` names what ended the last lock.

Gaps, by design: a loop cable plugged into HID while the K2 already sinks VBUS (Rd presented by a trigger, a run or a boot-pinned key) rises long after VBUS, exactly as a PC does, and is not suspected; the certain rule takes the first raise above 5.8 V, so up to one source transition (<= ~0.6 s) of the raised level reaches the HID port before the 5 V order. A K2 that boots with both rails up from a PC plus a charger with a sink on its output locks until the PC enumerates (link on) or VBUS is cut; with the link off it stays locked until then (the safe side).

**Choke points.** Every raise goes through one of these, and each refuses under the lock:

| Path | Where | Under the lock |
|---|---|---|
| PD request builder (auto-sink, trigger, re-announce, EPR entry) | `pd::Sink::set_hv_lock` / `plan_for`, `src/pd/pd_sink.cpp` | any plan above 5 V is `Err::OverCap`; no EPR entry; a held re-announce falls back to PDO 1. The lock edge releases a contract or a Request in flight above 5 V to PDO 1 and drops an EPR entry |
| PD driver request entry (lab `pd request`, Ui trigger) | `fusb302::request_inner`, `src/drivers/fusb302.cpp` | position > 1 refused with OverCap and a `[LOOP]` line; `sink_set_hv_lock` forwards the lock edges to the sink and aborts a prepare |
| PD trigger page | `Ui::trigger`, `src/ui/ui.cpp` | above 5 V refused before the confirm prompt (OverCap) |
| Legacy triggers and the legacy scanner | `fc::Env::hv_locked` (`fctrig.cpp` HwEnv), `fc_engine.cpp` validate / poll step, `fc_scan.cpp` start / poll | a target above `fc::kLockMv` 5 V is `Fail::OverLimit`; a running session with a target above 5 V or VBUS above 5.5 V aborts (0 V on D+/D-, which every legacy protocol answers with 5 V) |
| Charger test | `ct::Input::loop_lock`, `src/chargertest/charger_test.cpp` | START (and resume) refused with `Reason::Loop`; a run in flight fails with `Reason::Loop` at the next fault check |
| PD Stress | `Ui::tick` / `foreign_busy`, `src/ui/ui.cpp` | start refused (Busy, the lock text), a run cancelled (released to 5 V) |
| Twin proof | `make_input`, `src/twin/twin_hw.cpp` | busy while locked: no start, a run cancelled |
| Lab shell (D+/D- drive, raw levels) | `lab_guard`, `drive`, `src/core/shell_hw.cpp` | refused with the lock text; raw levels forced back to Hi-Z |
| Remote | everything above | the remote reaches the K2 only through a USB host, which clears or prevents a lock; the gates above cover the 1 s clear window |

Left alone, with the reason: the UFCS probe (5 V only by design), handback (automatic on the inline latch or the lab arm; one Hard Reset, the K2 raises nothing; the far side of a loop is the HID port's Rd, which never negotiates), `request_epr_info` (information only), the restart-abort and release paths (PDO 1 only), `pd-reread` (a 5 V contract), `lab_load` (current, not voltage), Data_Reset and the VCONN ops (no voltage), and the rd_comeback boot (below).

**Enforcement (`Enforcer`).** On the lock edge: the 5 V order. Most of it is the lock itself (the sink's edge release, the legacy engine's abort, the charger test's Reason::Loop, PD Stress and twin cancelled); `act()` adds `fusb302::sink_release()` when VBUS is above `kSafeMv` 5.5 V. VBUS still above `kStuckMv` 6 V `kOrderMs` 600 ms later (the SPR source transition is 550 ms at most): `fusb302::sink_hard_reset`. Still above 6 V `kResetMs` 1 s after that (tSafe0V is 650 ms): `fusb302::cc_detach()` (refused with a boot-pinned Rd or inline; the refusal is logged and nothing more is tried). A VBUS that came back to 5.5 V or less and rises above 6 V again re-arms the sequence.

**Visibility** (no new page or component): a Caution footer `HID-cable loop: 5V lock` on whatever page is up (not on the trigger menu, which owns its footer); the same text is PD Stress's busy reason, the shell's lab refusal and the charger test's `Reason::Loop` name (#47, the card's 6-bit reason field now holds 48 values). `GET_STATE` part 2 (diag) grows to 29 bytes: `loop` (bits 0-1 reason none / certain / suspected, bit 2 reserved 0, bit 3 host active) and `loop_events` (u16); `k2_remote state --json` decodes it as `"loop": {"locked", "reason", "host", "events"}` and an older 26-byte reply has no key. `[LOOP]` log lines: `lock <reason> aux= vbus= host= gap= n=`, `clear <separate supply|rail gone|host> aux= vbus= host=`, every enforcer step, a refused detach, a refused request, a refused trigger.

World replay: `tests/test_world_replay.cpp` runs the real guard in the reboot world. The `hr-session` `*-hid-loop` variants assert `[LOOP] lock suspected` in both lives and a lab-style PDO 2 request in life 1 that is refused (`[LOOP] request pos 2 ... refused`) with no Request above PDO 1 reaching the charger; the variants without the loop assert that no lock appears.

**Boot and `rdintent::host_powered`.** `rdintent::host_powered(aux_mv)` reads "aux up early in boot" as a PC on the HID port, and a host-powered comeback stays passive (`rd_comeback` resumes no session). Through a loop the aux rail is the PD bus, so a comeback boot after a Hard Reset in a loop is judged host-powered and stays passive. That is the safe side, and the guard neither relies on it nor changes it: aux up at boot is no proof of a PC, which is why the guard's own clear needs an active (configured, awake) host, not just aux. A looped K2 that comes back passive boots with both rails up and is locked by the guard at its first main-loop sample (suspected, no order known).

## Boot info

A charger-powered K2 with no USB has no log, and the K2LOG lines of the first seconds are gone before a host attaches, so the self-powered boot decision (which key, which Rd, whether the single Rd moved, whether the Ra went on for a cable identity: `ra=<0|1>:<verdict>` from `bootra::last()` and `fusb302::ra_active()`, rules in `include/k2/pd/boot_ra.hpp`) is kept as data and shown two ways. The collector `bootinfo::collect` (`src/core/bootinfo_hw.cpp`) reads only the drivers' own records (`fusb302::boot_record` / `boot_note_at`, `boottrace::move_record` / `sample_count`, `sysreset`, `adc`, `power`); the pure formatter `bootinfo::format` (`src/core/bootinfo.cpp`) turns the `Snapshot` into one ASCII line, at most 240 characters, that starts with the firmware identity (`K2B1 fw=<version> g=<git describe, -dirty when dirty> p=<remote proto>`, the strings PING answers) and carries the fields documented in `include/k2/core/bootinfo.hpp`. The name K2B1 is also the Black Box file header's magic (`.bbe`); the two never meet (one is a text prefix, the other a file header).

- **Remote:** `BOOT_INFO` 0x35, `python3 tools/k2_remote.py bootinfo [--json]`. Request `part, off`; part 0 is the text in 48-byte chunks (the text is frozen at the first chunk so the chunks of one read agree), part 1 the first-seconds power samples (9 bytes each). The reply echoes part, off, total, count. The same ids are in `tools/web/k2proto.js`.
- **LCD:** in a key-mode boot (`bootmode::self_powered`, which a marker's comeback is not: it has no key) `main` starts a `bootscreen::Controller`. The screen appears only when the key that chose the mode stays down for `kShowAfterMs` (3 s) from the reset. A key released sooner (an ordinary PLUS or OK plug-in) ends the Controller silently, and the normal UI is on the panel from the start: no QR, no 30 s takeover. The key picks the mode at reset either way. Until the key is up, `main` swallows its own button events (Long, Hold = the reboot gesture) and the other keys work at once.
  - The main loop draws the first frame (never the boot path, so the SWITCHES0 write and the move rule keep their timing). Once shown, one frame is drawn every 500 ms while the key is held. After release the last frame stays 30 s, then `Ui::repaint` hands the panel back.
  - A frame is the K2B1 text wrapped as a `qrshare` BootInfo frame (`K2:BI1:<base45>`, see `docs/features/QR_SHARE.md`) and drawn by `qrview` as a QR code (alphanumeric mode, level L, automatic mask, version <= 10, at least 3 px per module, a 4-module quiet zone, black on white, centred) with three lines under it: `fw <version> p<proto>` (the version string carries the hash; the raw git is in the K2B1 text), `up <s> s  frame <n>`, `<mode>  Rd <from>><to> at <ms> ms` or `Rd <pin>, no move`. The K2B1 text, the frame text, the QR workspace and one pixel line (about 2.3 KB) come from the scratch arena for one draw.
  - While the screen is up, the UI neither ticks nor takes buttons, so nothing paints over the code. A short BACK press closes it early, and a remote screenshot request closes it first (a capture repaints the UI's fields over the code). The web dashboard's screenshot does not know about the screen and shows the UI underneath.
- **Rate-limited log:** the `[PD] Source_Capabilities` K2LOG block of a source that repeats its caps every few hundred ms is logged once per 10 s per attach session (and at once on a change), with a count of the repeats held back (`pd::CapsLogGate`, `include/k2/pd/caps_log_gate.hpp`). The Black Box records every message regardless.

Host tests: `tests/test_bootinfo.cpp` (format), `tests/test_bootscreen.cpp` (layout rule, timeline, lines, and the whole path text -> QR -> panel pixels -> an independent reader, `tests/qr_decode.hpp`, -> the same text), `tests/test_qr.cpp`, `tests/test_caps_log_gate.cpp`, `tests/test_remote_proto.cpp`. The screen as the host test renders it: `docs/img/ui/bootscreen.png`.

## QR share

One generic way to hand a record to a phone or a host tool (`docs/features/QR_SHARE.md` has the frame, the schemas and the measured capacity).

- **Pure code:** `k2/ui/qrshare.hpp` (frame, CRC-32, base45, `Assembler` that joins parts in any order), `k2/ui/qrshare_records.hpp` (builders: `emarker`, `pdcaps`, `card`, `identity`, `boot`, each over an existing serialiser). Host-tested by `tests/test_qrshare.cpp` and `tests/test_qrshare_records.cpp`; `tools/k2_qr.py` is an independent Python reader checked against the golden vectors in `tests/fixtures/qrshare.tsv`.
- **Drawing:** `k2/ui/qrview.hpp` lays a symbol out inside an `Area` (`plan_in`, `draw_code_in`, `draw_line_in`), so the boot screen (whole panel) and the share view (content area beside the key labels, any rotation) use one drawer.
- **UI:** `SharePage` (`src/ui/ui_share.cpp`, `Menu::Share`, remote page 18) holds a static 510 byte record, splits it into at most 4 parts and shows one at a time (title, QR, `part i/n`). A multi part record cycles every 1.5 s; long [+] / [-] page, OK holds, BACK returns. Each paint takes the scratch arena, encodes the part, draws it and gives the arena back (the page keeps no encoder workspace, so it costs 510 bytes of RAM); nothing repaints between part changes, a capture or a resync repaints and encodes again. `Ui::open_share(type, schema, title, len, now)` is the only entry: the page that wants to share fills `Ui::share_buffer()` with a builder and calls it (long OK on the saved cable detail, the PD Source tab, a report card, the charger test Results).
- **Stack:** an opener sits on the deepest main-loop path (remote command, then `run_action`, then the page), so it keeps no big locals: the saved cable's quirk table is a static (about 420 bytes) and its entry is the page's `cur_`; a local copy added 584 bytes to the main-loop depth and broke the stack budget.

## Black Box

A recorder for the PD link, read-only with respect to it. `pdtrace` writes fixed binary records (PD messages with direction and SOP type, FUSB302 events, VBUS/IBUS samples, CC state) into a RAM ring; `tools/pd_trace.py` reads it over remote command 0x70 (`live`, `dump`, `status`, `clear`, `freeze`, `resume`, `captures`, `capture N`, `decode`). Triggers (contract change, Reject/Wait, hard or soft reset, VBUS dip, detach) freeze a window of records into a capture slot.

**Live stream over the CDC shell** (`trace stream [all]` / `trace stop`, `python3 tools/pd_trace.py stream`). A charger-test run keeps the HID port busy for minutes and the 4 KB ring wraps in seconds on a chatty source, so the new records are also pushed down the debug shell port, which is free. `k2/core/trace_stream.hpp` is pure code over a `pdtrace::Ring` (host test `tests/test_trace_stream.cpp`); it owns only a read cursor and a few counters (about 20 B of .bss, no buffer): a frame is built on the caller's stack straight from the ring bytes and the ring is the queue, so a slow host costs the device nothing. `shell_hw.cpp::poll` calls `Streamer::service` once per main-loop pass with the free room of the CDC TX FIFO: it sends whole frames only while a worst-case frame (91 B) fits and at most 4 per pass, never blocks, and does no work in an ISR (the record encoding and `pdtrace::push` are untouched; the ring only gained two 4-byte counters, `records_pushed` / `records_dropped`, so a loss is counted exactly). Frame: `0xA6, kind, len, payload, crc16` (CRC-16/CCITT-FALSE over kind, len, payload; shell text never contains 0xA6, a reader resyncs on it and drops a bad CRC). Kinds: Start (flags, cursor, head, tail), Data (ring offset, then whole records exactly as the ring lays them out, so the host decodes them with the `dump` / `live` decoder and `--raw` files go to `decode`), Lost (records, bytes, restart flag: the ring overwrote records that were never sent, the next Data frame resumes at the oldest survivor). A hole is therefore always explicit: Lost frame (device side), offset gap (frames missing on the wire) or bad CRC. Since 2026-12-04 the host starts and stops it over HID (0x2C CDC_STREAM, `k2_stream.py` / `pd_trace.py`); the CDC port only carries it. The stream ends with `trace stop`, closing the port, unplug or suspend (`session_end`); `trace stop` prints `trace stats records=<n> lost=<n>`. The CDC data endpoint is a 16 B bulk pipe, so the sustained ceiling is about 16 KB/s (a busy PD link is a few KB/s); `sniff stream` and `trace stream` may run together but share that pipe.

**Live stream over HID** (remote command 0x73 `TRACE_HID`, `python3 tools/pd_trace.py hid-stream`; description in `docs/architecture/DEBUG_STREAMING.md`). The same Start / Data / Lost bodies (`Streamer::next_body`) go out as 64 B HID IN reports `0xA7, kind, seq, len, payload` (`k2/core/trace_hid.hpp`, pure, host test `tests/test_trace_hid.cpp`), plus an End kind when the keepalive deadline passes. `src/core/trace_hid_hw.cpp::service` runs once per main-loop pass, queues up to 8 reports while the IN queue has room and keeps three slots for command responses. While the mode is on the USB driver's HID quiet switch (`usb::set_hid_quiet`) stops `usb::log` from queueing text reports; responses still pass. The mode ends on `stop` or a missed keepalive (the host renews it about three times per timeout), also when the queue is full because the host stopped reading, so a dead reader never holds HID quiet. About 1 report per ms at best (up to 56 KB/s of ring bytes against the CDC pipe's 16 KB/s; an estimate, not measured).

**Multiplexed debug stream** (`stream on [log|trace|power[=Hz]|run|all] [old]` / `stream off`; `trace stream` is an alias of `stream on trace`; `python3 tools/k2_stream.py record`, full description and the inventory of every device-side source in `docs/architecture/DEBUG_STREAMING.md`). The same frame (`0xA6, kind, len, payload, crc16`) carries more kinds: Hello (firmware hash, start time), Boot (boot id and reset flags, so a recording shows where a reboot split it), boot Text, Log (binary K2LOG entries from `usb::log_bin_ring()`, decoded on the host with the `logdb.json` of the Hello's commit), Power (VBUS, IBUS, CC1, CC2, D+, D- at 1..100 Hz, folded into min/max windows when the FIFO is full), Run (charger-test events, `k2/chargertest/run_events.hpp`, emitted by `ui_charger_test.cpp` from the main loop into a 16-event ring), Gap (what a ring overwrote, per source), Beat (heartbeat plus the device's own counters). `k2/core/dbg_stream.hpp` is pure code over rings and a `Probe` seam (host test `tests/test_dbg_stream.cpp`): it owns cursors and counters only, builds a frame on the caller's stack and the ring is the queue, so a slow host costs nothing. `src/core/dbg_stream_hw.cpp` is the probe (power monitor, ADC, D+/D- levels, stack watermarks) and `shell_hw.cpp::poll` calls `service()` once per main-loop pass with the free room of the CDC FIFO: at most 2 frames per kind and 8 per pass, only while a worst-case frame fits, never blocking, nothing in an ISR. Priority: control, run, stale power, trace and log alternating, Beat, power; trace, log and run are never dropped without a Lost/Gap frame, power is decimated first. No compression (domain encoding, repeat collapsing and windowed power instead; LZ4 stays for batch records).

Captures are RAM only (since 1.4.3; until then `bbpersist` wrote them to the debug ring, see docs/research/blackbox-review.md). The ring and the three slots sit in `.noinit` as one `pdtrace::Retained` object (magic, CRC-32, ring, slots; 10.4 KB, not zeroed at reset; above `.bss`, out of the bootloader's RAM, see the RAM map). `pdtrace::seal()` writes the CRC and the magic just before a software reset (`system_reset()` in main.cpp: the remote REBOOT and the OK + Back chord; the fault handler, last); `retain_boot(warm)` runs first thing in `boot()`, before `fusb302::init()` starts the ring: a warm reset (`sysreset::warm()`) with a good seal keeps the slots whose records still walk whole as captures of the previous boot (`stored`, no age) and freezes the ring's newest 1.5 KB into a `Trigger::Reboot` (7) capture; a power-on reset, a reset nobody sealed (pin, watchdog), a wrong magic or CRC clears both. A dark loses SRAM (0 of 32 probe words after a 0.5 s power cut, 2026-12-12), and the DFU entry wipes it. Boot log `[BB] noinit: kept N captures, ring tail M B` or `[BB] noinit: cleared (por|unsealed|bad header|bad crc)`; the remote capture list (0x70 op 4) carries the same after its per-slot flags. There is no device viewer since 2026-12-12 (the page and `pdtrace_view` went, -8.7 KB): the web dashboard (Log > Black Box captures: Open, Download, Download live ring) and `k2_remote.py blackbox captures|save|decode` read the captures. Downloads and `blackbox save` write one `k2-blackbox` JSON file (version 1: kind capture or live, the meta, the raw records base64 in `records_b64`, decoded extras a reader may ignore); `pd_trace.py decode|diagnose` and `blackbox decode` read it and raw dumps alike.

### Diagnosis (why is PD failing)

`k2::pd::diag` (`include/k2/pd/diag.hpp`, pure, no heap, host tests `tests/test_pd_diag.cpp` over the captures in `tests/fixtures/bbdiag/`) reads the Black Box records, splits them into attach sessions (and at the inline latch's Link record, which ends the K2's own sink session and opens the device's) and ranks findings Fail / Warn / Info, each with its numbers and the time of the event, plus explicit healthy lines ("No resets", "VBUS in band"). It is passive: it reads records and power-monitor samples, it never transmits and never touches CC, VBUS or D+/D-. It claims only what the data proves: a draw cut with VBUS still up is the device letting go, VBUS lost is the source; an unplug (a CC detach within 1.5 s) is not a cut-out. The data lanes pass through the K2 and are not observed; the lanes line says what the two ends agreed over PD (alt mode entered), never a negotiated speed. Draw and VBUS quality come from power-monitor windows (mean, min, max), because the ring's VBUS samples are rate and deadband limited.

- **On the device**: `k2::pd::diag::live` (`diag_live.hpp`) drains the ring through its own cursor every main-loop pass, folds `power::read_raw()` into 100 ms windows and re-evaluates the report at most every 250 ms. State None / Open / Last. A device twin whose sink identity and PDO count match supplies the device's need.
- **Screen form**: `k2::pd::diag::screen` (`diag_screen.hpp`) cuts the report to the panel: a RowList label of at most 16 characters, a time tail of at most 6 (`7:01`, `1h05m`, `123h`), a note of at most 31 characters (font 12), a footer verdict of at most 27 (`Link OK, power short`), and the Home word of at most 16 (`Power short`). The budgets are static_asserted against the kit geometry and host-tested with worst-case numbers for every finding code.
- **Tools > PD diagnosis** (`ui_diagnosis`, Menu::Diagnosis): one kit RowList, the findings in rank order with a verdict cell (Fail red, Warn amber, Info none), the healthy lines with the pass cell, then the data-lane row with the USB icon and no verdict. The focused row opens its note; the footer is the verdict in the worst finding's tone (green only for a healthy link that had the power it needed). A finished session wears LAST; before any session one row waits for PD.
- **Home row 1** (`home::format_diag`): `Diag <word>` while a PD session is live or stale, red for a Fail, amber for a Warn, dim otherwise (never green), grey when stale; an event finding (`screen::is_event`) names the row for 10 s only (`home::DiagDwell`), a condition stays; a session without PD and the idle screen keep the measured lines (D+/D- live, CC1/CC2 at rest). The USB link speed left Home (its detection is parked).
- **Who's attached, Source tab**: the footer shows the verdict of an open session in its tone (after an action message and a running survey's progress "Reading charger n/m", before the "Not asked. Reset & re-read" hint).
- **Remote**: Cmd 0x72 DIAGNOSE (`k2/pd/diag_wire.hpp`): op 0 status (16 B), op 1 a text line in chunks, op 2 a finding with its evidence numbers and code name; `k2_remote.py diagnose [--json]`. CDC shell: `diag`. Offline: `pd_trace.py diagnose FILE [--twin JSON] [--power power.jsonl] [--json]` runs the same C++ as `host-build/bbdiag`.
- **RAM**: about 1.4 KB of .bss (the analyser, the cached report and the twin hint).

## Transition capture

A flight recorder for PD voltage transitions (`k2::transcap`, `include/k2/pd/transcap.hpp`; pure code in `transcap_calc.hpp` (ring, delta codec, thumbnail) and `transcap_store.hpp` (files), host tests `test_transcap*.cpp`). Motivation: a charger that cuts VBUS ~165 ms after it Accepts a PPS 3.3 V request is invisible to the 4.5 ms averaged power monitor and to the Black Box's slow VBUS samples.

* **Arm**: `transcap::arm()` claims the mode overlay (`Tenant::Trans`; refused when Net or Sniff own it), switches the power monitor to its fast mode (`power_monitor::fast_begin`: one conversion per value; INA226 CONFIG 0x0007, 140 µs, a value per about 280 µs; INA237 and INA228 ADC_CONFIG 0xB490, 150 µs, about 300 µs) and starts a ring of 1920 samples (VBUS mV from the monitor, CC1 and CC2 from the ADC DMA ring as raw12>>4). The main loop, the LCD idle hook and every `delay_ms` millisecond (`systick::set_wait_hook`; the FUSB302 CC scan blocks ~17 ms twice a second) call `transcap::poll()` (guarded against re-entry); `transcap_calc::Pacer` takes a sample when 800 µs have passed since the start of the previous read (about 1 kHz, real `systick::micros` timestamps) so the ring covers 1.92 s. `arm()` always re-enters the fast mode, also over a held, frozen capture. Normal measurements are untouched: the normal setup is restored on disarm (`power::poll`, which then holds reads off for one conversion period).
* **Markers**: `pdtrace` forwards its events through a function pointer; the recorder keeps 64 markers on the same timeline (Arm, TX Request, Accept, PS_RDY, Reject, Wait, soft and hard reset, attach, detach, Trigger).
* **Trigger and persist**: `trigger(reason)` freezes the ring after a 400 ms post window. `keep(run, step)` marks the capture for storage; the main loop writes it after 300 ms without PD traffic (or 2 s after the freeze) into the debug ring beside the Black Box (`k2/pd/transcap_store.hpp`: chunk records of the delta stream, zigzag-varint deltas and run-length for identical steps, then a meta record with the 212 B meta and its 96-column min/max VBUS thumbnail; a clear is a record too); the saved capture stays in the overlay, readable, until the next arm or another tenant's claim. The monitor leaves the fast mode at the freeze. A capture whose first chunk the ring has overwritten is gone; the newest 8 are indexed. Log: `[TCAP] saved seq=N run=N step=N N ms erases=N`. An arm nobody triggers lapses after 30 s.
* **Charger test**: `request_pd` arms before every step that is not the default 5 V fixed (`pos > 1 || mv > 5000`) and labels it (run id, step, PDO position, set mV). Every PD hold start triggers (`Env::hold_begin` / `prog_begin`, Reason::Voltage, tag bit hold), so the last frozen capture stays readable until the next arm; PPS/AVS walks overwrite it. A failed step (shut-off, no PS_RDY, hard reset, timeout, lost, voltage) keeps the capture only when its tag is that step's; a fail after the hold-start freeze sets tag bit early (the curve ends before the fail). A kept capture that is not yet saved is never overwritten (`transcap_calc::may_record_over`). PD Spec labels its fixed steps and walks the same way (owner PdSpec, step = TransRec index or 0x8000 | PassRec index) and no longer disarms a frozen capture. A held, unkept capture yields the overlay to any other tenant's `mode_ram::claim` (`mode_ram::set_yield`; `claimable` for the SVOOC ceiling check). The step detail screen draws the thumbnail (`ui_widgets::draw_range_trace`).
* **Remote**: command 0x71 (`TransCap`, ops status/arm/trigger/disarm/save/list/clear/live/stored); the status reply is 38 B (26 B before 1.4.0): the tag at 26: run_id u32, step u16 (0xFFFF none), seq u16 (counts arms), pos u8, mv u16, flags u8 (bits 0-1 owner 0 remote / 1 charger test / 2 PD Spec, bit 2 hold start, bit 3 early); a live read compares seq before and after (`k2_remote.py` raises, `transCapRead` returns `changed`); `tools/k2_remote.py transcap ...`; `tools/pd_trace.py transition ...` decodes with `tools/transcap.py` and writes CSV and a PNG (matplotlib optional).
* **Cost**: text +3.7 KB; the overlay member is 15 892 B, which `size` adds to `bss` (real RAM end `_ebss` is unchanged).

## Session record

`session` / `session_store` keep one 16-halfword record (magic 0x4B32, CRC-16) in backup registers DR22..DR37: boot count, CC, Identify state and step, last contract (mV, mA), PDO count and the first three PDOs. It is rewritten when it changes and logged at boot as `[SESS] previous session #N`, together with `[BOOT] reset=<cause>` (power-on, pin, software, watchdog, brown-out), so a restart in the middle of Identify or a trigger is no longer silent. Backup registers DR1..DR3 and DR11..DR18 are not touched.

## UI model

### Rendering and temporary RAM

#### Gravity rotation

`accelerometer.cpp` drives the sensor on the PB8/PB9 bus (the INA bus) at address `0x18`:

- It writes `CTRL_REG1 (0x20)=0x27` (10 Hz, normal mode, XYZ enabled) and
  `CTRL_REG4 (0x23)=0x10` (±4 g), additionally sets BDU (`CTRL_REG4` = `0x90`),
  then verifies both registers. Only `WHO_AM_I (0x0F)=0x33` (LIS2DH12) or `0x11` (SC7A20)
  enables writes; unknown identities are rejected without writes. The installed silicon vendor
  still requires a hardware read.
- It reads X/Y/Z as one coherent six-byte read from `0x28 | 0x80` (I2C auto-increment) and
  converts signed normal-mode output with `mg = (word / 64) * 8` (±4 g, 10-bit left-justified).
  The same word gain (`2/16 = 8/64` mg per register count) applies to both sensors.
  Fake-I2C tests pin both identities' configuration and signed scaling, and reject nearby IDs.
- Screen-axis gravity is `x=-sensorX`, `y=-sensorY`; Z's magnitude rejects flat postures.

The pure tracker requires a dominant in-plane axis with a 250 mg margin, near-1 g magnitude,
and 300 ms of consecutive samples; a gap over 150 ms or invalid sample restarts debounce.
Unsigned timing works across tick wrap. Read errors discard stale data and retry after 1 s,
without probing unrelated addresses or touching PD or power-monitor configuration.
`Ui::feed_gravity` rotates only when unlocked. A physical +/- long chord locks, steps through
four postures, then returns to AUTO; it consumes only that chord and preserves individual events.
The seventh main page, Settings, owns USB Link and Autorotate. Autorotate offers Auto and
Manual 0/90/180/270 deg; choices are session-only and share the chord's lock state. Applying
a setting queues the requested angle until event rendering releases the old viewport, then
redraws once with the new layout. Auto catches up to the latest gravity posture tracked during
Manual. Home has no rotation-help footer; USB Link retains its existing stored/reboot behavior.

`ContentViewport` installs a scoped `lcd::Sink` around every page render/update and chains any
existing screenshot sink via `lcd::get_sink()`. It maps the fixed logical 224x240 grid into the
rotated physical content rectangle with integer pixel-edge scaling and one 240-pixel automatic
row (480 bytes of transient stack, no framebuffer). Text maps only its origin, keeping bitmap
pixels and cell advances native; partial fields offset cells after mapping the field origin.
Composed bands paint native-size text into the mapped band dimensions. Labels pause mapping
and remain beside their physical keys. Tool port diagrams and flow arrows are oriented separately.
Home has only a static arrow beside current and no port drawings (Home 2c: `docs/ui/UI_DESIGN.md` 4.0a). Ordinary
readings still update fields, never call `Ui::redraw`; redraw occurs on a rotation/page change.
Fake-I2C tests exercise the real driver, configuration failures and four axis quadrants.
UI tests compare all page/menu captures against the LCD at all four rotations. Actual device
sensor identity remains unverified; the user confirms autorotation works on hardware.

Status/footer bands combine their layers in one bounded 240-pixel automatic row before streaming
to the LCD. Ordinary text and rotated labels also use automatic row/column buffers instead of
persistent globals (480 and 64 bytes respectively); there is no full-frame buffer.

`LogRing::view()` lends at most two line-aligned spans of the recent USB log. The synchronous
`storage::save_log()` writes those spans directly, including half-words crossing the ring boundary,
so the former 3072-byte duplicate snapshot allocation is gone. The flash writer does not service
USB or log while consuming the spans; the result is logged only after writing finishes.
`snapshot()` still copies for callers that need an independent buffer. Ripple samples belong to
the `Remote` instance rather than a separate namespace global.

Persistent driver/IRQ state, protocol rings, USB/network pools and the screenshot strip still need
static lifetime. Removing their storage or moving kilobyte arrays onto the stack is an unsafe
RAM optimization. The temporary-buffer changes above remove 3616 bytes of `.bss` before the
sensor/reader additions; use the final ELF size for the integrated total.
ARM `-Os -fstack-usage` checks put `gfx_text` at 568 bytes and rotated text at 160 bytes;
band/footer functions peak at 632 bytes per function (plus callees), below the 1024-byte
per-function warning threshold. This is not a whole-program stack high-water measurement.

### Input, pages and ListView

* `include/k2/ui/ui_events.hpp`: a debounced press becomes `Event{button, Short | Long | Hold}`. The global handler sees it first (long Plus = next page, long Minus = previous page; no wrap, so at the ends the press falls through to the page). A Back `Hold` (5 s) reaches no page or menu (`back_hold`: their long Back already fired at 500 ms of the same press); the `Ui` itself still uses it to disarm the trigger and to stop a running charger test, as before. Reboot is the OK + Back chord (`RebootChord` in `include/k2/ui/ui_calc.hpp`, pure, host-tested): `Ui::feed_chord` feeds it the physical and remote key levels each tick; with both keys down it shows the HoldCard from `kHoldCardMs` = 1000 and `Ui::tick` returns `UiAction::Reboot` once at `kChordRebootMs` = 3000; releasing either key cancels. While the chord is held both keys' own Short / Long / Hold events are suppressed (`suppress_chord_`), per key until that key is pressed afresh. Known limit: a key held 500 ms or more before the second one joins has already fired its own Long. On Home, a long Back cycles the hero W -> V -> A (`Ui::set_home_hero`, kept in `uiprefs` bits 5..6, log `[UI] home hero=%u`). Otherwise the active page gets `on_event()`; a declined event is unhandled. There is no auto-repeat.
* `include/k2/ui/ui_pages.hpp`: each screen is a `PageBase` (rotation pages Home, Detail, ChargerTest, Lines, Tools, Settings; twelve submenus incl. Connection and Diag, see section 3) with `draw_static()`, `update()`, `on_event()`, `labels()` and `list_state()`; `Ui` owns the pages and the current one. Interfaces have a protected non-virtual destructor and pages are static members.
* `include/k2/ui/list_view.hpp`: `ListState` (pure offset/thumb arithmetic, clamped, no wrap) plus `ListView` (row-draw callback, redraws only changed rows, scrollbar only when the list overflows). Pd, Tools, E-marker and Diag use it; short Plus/Minus scroll. A slot repaints when its index or highlight changes, or when its optional row signature (`set_row_sig`, a hash of what the row shows) changes: a page whose rows change content passes a signature instead of wiping the body and invalidating the list (the wipe plus a full repaint wrote every pixel twice and flashed black; the Charger page was the first to be fixed this way).
* Panel labels (`include/k2/ui/ui_labels.hpp`): each button slot shows `short/long` using full words in the 12 px panel font (7 px advance): `Back` on every page (reboot is the 3 s OK + Back chord and is not printed; Home shows `Back/Hero`, its OK `Zoom/Reset`), `-/Prev`, `+/Next` (dimmed at the first/last page), page actions in OK (`Rescan`, `Scan`, `Reset`). The slots tile the 240 px edge with `kSlotLenPx = {66, 54, 54, 66}`; the centres in `ui_style.hpp` derive from them. The real button centres are not measured, so to follow them change the lengths (sum 240, outer pair and inner pair equal). Each slot after the first starts with a 2 px light-grey divider (`kDividerPx`, `kPanelLine`), and the text is centred in the zone left after the divider and 4 px padding at both ends (`label_zone()`, `label_origin()`).
* Debug: `DEBUG_PDOS n` (`k2_remote.py debug pdos --fake n`, n = 0..7) makes `pd::active_caps()` return synthetic source capabilities (`pd::fake_fill`, in `src/pd/pd_source.cpp`) so the Connection page and `GET_PDOS` can be exercised without a charger. Refresh on the Connection page clears it.

### Power readout

* `k2/drivers/power_calc.hpp` (pure): `kDeadbandMa = 10`. `apply_deadband()` zeroes |I| < 10 mA (so 9 mA is idle, 10 mA is not), `flow_of()` gives `Flow::{Idle, Forward, Reverse}`, `magnitude()` the absolute value. `power_monitor::read()` applies it before computing power, so idle shows 0.000 A, 0 W and no arrow.
* Forward = power from the input (the side the charger plugs into) to the output (the side the load plugs into) = a positive `current_ma` everywhere above the driver. Measured on hardware (100 W PD charger, 19.7 V, ~1.9 A): the INA226 reports -1892 mA for this case, so `power_monitor::read()` applies `forward_ma()` (`kInaForwardSign = -1` in `power_calc.hpp`, the only place that knows the shunt polarity). `flow_of()`, `direction_of()` ("up" = positive), the WebHID arrow and the energy meter all treat positive as forward.
* Home, Diag, the `[PWR]` line (`... dir=up|down|idle`) and `k2_remote.py state/watch` print magnitudes only (`fmt_abs_fixed`, `StrBuf::put_abs_fixed`; never a '-'). The remote JSON keeps the signed `current_ma` and adds `direction` (`up|down|idle`). Home draws one green vertical arrow (U+2191 positive = bottom port to top port, U+2193 negative, blank idle) beside the A value (the IBUS ledger row, or the hero when A is the hero); ports are never called source or sink by position.
* `EnergyMeter` (Home Wh/Ah, state `energy_mwh`) and the diagnosis (`pd::diag`: peak, draw, mean power) count magnitudes: both directions add, nothing is subtracted.
* Follow-up (not done): one-shot zero-offset calibration of the INA current.

#### Display smoothing

`power_monitor` keeps four views of the same sample, taken every ~20 ms by `poll()`:

| Call | What it is | Used by |
| :--- | :--- | :--- |
| `read_display()` | VBUS and current through the One Euro filter of the chosen preset; power = smoothed V x smoothed I; dead band applied after the filter | the readouts, the graphs and trends (`UiContext::pm`) |
| `read_raw()` | the latest sample as read (dead band only) | the energy meter (`EnergyMeter`), so Wh never depends on the preset |
| `read()` | 128-sample average (~2.5 s), unchanged | remote and web state, logs, link detection, the charger test's current (`UiContext::pm_avg`) |
| `vbus_fast_mv()` | latest VBUS, unfiltered, unchanged | every test and step decision (landed, band, dark, source lost, timeout) |

`k2/ui/smoothing.hpp` is pure code (host tests in `tests/test_smoothing.cpp`, no heap, float on the FPU, no transcendental functions). The One Euro filter (Casiez, Roussel, Vogel, CHI 2012) is an exponential low-pass whose cutoff rises with the signal's speed: `dx_hat = lowpass(dx/dt, d_cutoff)`, `fc = min_cutoff + beta * |dx_hat|`, `x_hat = lowpass(x, fc)`, `alpha = r / (1 + r)`, `r = 2 pi fc dt`. A steady rail is calmed by `min_cutoff`; a step makes the derivative large, the cutoff jumps far above the sample rate and the step passes at once. `dt` comes from `systick::millis()` (32-bit wrap safe). VBUS and current are filtered in volts and amps with the same parameters.

Presets (Settings > Smoothing, default Medium). Measured on the host with 50 Hz samples and +-20 mV uniform jitter on a 9 V rail: noise = output rms / input rms, step = fraction of a 0.5 V step on screen after the 1st / 2nd sample (20 / 40 ms):

| Preset | min_cutoff | beta | d_cutoff | noise left | 0.5 V step, 1st / 2nd sample |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Off | - | - | - | 100 % (identity) | 100 / 100 % |
| Low | 2.0 Hz | 100 | 1.0 Hz | 65 % | 97 / 100 % |
| Medium | 0.5 Hz | 20 | 1.0 Hz | 43 % | 88 / 99 % |
| High | 0.3 Hz | 10 | 1.0 Hz | 35 % | 78 / 96 % |

A drop of 0.5 V therefore shows within one display refresh (one sample) at Low and Medium and within two at High, while the jitter is cut by more than half at Medium. A 1 V/s ramp trails the input by less than 0.1 V at every preset. The preset is applied with `power::set_smoothing()` (re-seeds the filter, the next sample is shown as read) and stored in `/prefs.cfg` byte 6 (see the file table: 0 = default, else 1 + preset index; older firmware ignores it).

Verified on-device 2026-11-04 (cf064ec, Anker Nano II 100W on the bottom port, 9 V contract held via `pd attach 9000 --confirm`): the Settings > Smoothing row cycles Off/Low/Medium/High with the hint text changing on screen, and the home readout at the held 9 V differs between Off and Medium (pixel diff in the readout region; raw VBUS 9.06-9.08 V over 10 s, no hard resets).

## Tools hub and modal submenus

* The ring of view pages and how OK, BACK and long BACK move through it: [ui/UI_SYSTEM.md](../ui/UI_SYSTEM.md) 0.2.
* `Ui` keeps a stack of at most 3 `Menu` ids (`push_menu`, `pop_menu`, `menu_depth`, `menu`, `page_index`). Menus: see "Page indices". Submenu pages are `PageBase` objects with id `Page::Count`.
* While a submenu is open, `Ui::on_button` uses `dispatch_modal` (`include/k2/ui/ui_events.hpp`): long +/- do not page, the OK + BACK chord still reboots, the page sees every other event first, and an unconsumed short BACK returns `Route::Pop`. Leaving a page always calls its `leave()`.
* Tools page: short +/- select a tool (clamped), OK opens it, long +/- page as usual. BACK inside a tool returns to the list.
* Trigger submenu (`include/k2/ui/ui_trigger.hpp`, pure `trig::Model`): short +/- step the target (QC2 levels, QC3 200 mV, SCP 1 V, ...) clamped to the protocol and `power::max_vbus_mv()`; long +/- cycle the protocol (wrap, SCAN is entry 0); OK engages. Above 5 V the first OK arms ("OK again: 9.0V", 3 s window), the second engages. While engaged, short +/- retarget live when the protocol allows it, otherwise stop and re-arm. BACK (and any other way of leaving) calls `fctrig::stop()` (dpdm reset to passive idle) whenever something was armed, engaged, failed, refused or scanned, and pops; if nothing was triggered the bus is left alone (no reset pulse).
* E-marker submenu: `pd::emarker_mode(attached, vbus_known, vbus_mv)` picks the mode per scan. Vconn (VBUS below 800 mV or unknown with nothing attached): the K2 powers the cable and sends SOP' Discover Identity. Sniff (a source is attached, VBUS up): the K2 does not inject; it listens for the source's own SOP' traffic. When a sniff scan decodes nothing the page shows "Listening... N" for `Ui::kListenWindowMs` (5 s, `UiContext::em_listen_until`); a new `cable_seq` ends the window early, otherwise it expires into "Nothing heard" with the replug-the-charger-end hint (`em_quiet`). OK is "Listen" in Sniff mode and "Scan" in Vconn mode.
* E-marker query variants (`k2/pd/emk_variant.hpp`): a Vconn scan tries two orientations (A: CC1 BMC, CC2 VCONN; B: CC2 BMC, CC1 VCONN), each with 40 ms of VCONN settle and then up to three Discover Identity attempts, in the order of one constexpr table of (PD header revision, SVDM version): PD 3.x + SVDM 2.0, PD 3.x + SVDM 1.0, PD 2.0 + SVDM 1.0. The first attempt is what a current source sends; the second finds cables that answer only a PD 3.x header carrying SVDM 1.0 (a Baseus 100 W C-to-C cable, see `docs/features/CHARGER_QUIRKS.md`); the third finds old PD 2.0 cables. Each attempt is one 2 ms flush plus an 80 ms window (about 235 ms measured per silent attempt), so a scan of a line with no cable now costs about 1.63 s (four attempts, 1.16 s, before): 2 x (40 + 3 x 235) ms plus the setup and VCONN-off overhead; the floor with the fake chip's fixed delays is 2 x (40 + 3 x 80) = 560 ms. The learn plan (`emk_learn`) walks the same table for its own Discover Identity, and every later request of the session (Discover SVIDs, Discover Modes, the seeds, the sweep) goes out in the variant that was answered, with that PD header revision and that SVDM version in the VDM header (before, the follow-ups used the header revision to choose the SVDM version: PD 3.x implied SVDM 2.0 and PD 2.0 implied SVDM 1.0, so a PD 3.x + SVDM 1.0 cable could not be learned at all). `fusb302::cable_exchange` sends the header revision and VDM words it is given, so it is transparent to the variant. The log line names the variant: `[EMK] sw0=0x24 attempt 1 (PD 3.0, SVDM 1.0): SOP' GoodCRC after 4 ms`. Callers that wait for a scan: the charger-test START, Identify (which does not use this scan), `emarker learn` (10 s remote timeout) and the spoof guard (refuses before any timing) all have budgets above 1.7 s; the remote `action` wait is 15 s. Where the answered combination is reported (`fusb302::cable_answered()`, an `emk_variant::Answered` of orientation, header revision, SVDM version and 1-based attempt; invalid until a cable answers): (1) the log line `[EMARK] Response on Orientation B (CC2 BMC, CC1 VCONN), PD 3.x header, SVDM 1.0, attempt 2`; (2) the Cable tab of the Connection page, one dim row `Answered  B, PD3, SVDM 1.0` after `Length` (`emk_variant::short_text`, width checked by a `static_assert` for every orientation and table row; with VCONN required it is the ninth and last row of the list); (3) the remote: GET_EMARKER part 2 grows from 10 to 14 bytes (tail: orientation 0 none / 1 A / 2 B, header revision 1 PD 2.0 / 2 PD 3.x, SVDM 1 or 2, attempt 1-based) and the EM_LIB learn summary from 13 to 17 bytes with the same tail; `k2_remote --json emarker learn|learned` and the web tool decode them into `orientation`, `header_rev`, `svdm`, `attempt`, null from older firmware, and the text render adds `answered: orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 2.0, attempt 1`. Not stored: the saved cable record (`emrec`) has no request-variant field (a bump would need a versioned tail), the report card has no spare byte outside its packed fields, and the CDC shell has no cable-read output (its `log on` shows the `[EMARK]` line).
* E-marker scan with a source attached (`k2/pd/emk_attached.hpp`, `fusb302.cpp read_emarker_impl`): a cable chip that lives on the charger's supply (the Baseus 100 W C-to-C cable: silent to a K2 that reads it alone, answers the charger) starves when the alone scan drops the K2's Rd, because SWITCHES0 0x24 (orientation A) and 0x18 (orientation B) carry no pull-down: the charger sees a detach and takes VBUS and VCONN away mid-scan. So when a source is attached the scan changes mode. "Attached" is `attached(Facts)`: the driver has a locked active line, SWITCHES0 before the scan has the pull-down of that line, and any one of the power monitor's VBUS at or above the vSafe5V minimum (`pd::kVSafe5MinMv`, the same source of truth as the rest of the firmware, fed to the driver by `sink_vbus()`), valid source caps of this attach, or a sink engine that is not idle; a charger that only shows Rp (VBUS 0, no caps, sink idle) is the cable-alone case. STATUS0 VBUSOK and the passive `Engine::contract.valid` are not inputs (hardware 2026-11-11: VBUSOK read 0 at 5.02 V, and the flag is only set from a Request seen on the wire, not from the K2's own); they are read and logged for diagnosis. The attached plan is one orientation, the one whose BMC line is the live CC line, with SWITCHES0 = pull-down | measure on the live line | VCONN on the other: active CC1 gives 0x25 (PDWN1 + MEAS_CC1 + VCONN_CC2, SWITCHES1 0x25, orientation A), active CC2 gives 0x1A (PDWN2 + MEAS_CC2 + VCONN_CC1, SWITCHES1 0x26, orientation B). VCONN is never on the live wire (with `active_cc=2` the old 0x24 put VCONN_CC2 on the live CC2 line and dropped the Rd; with `active_cc=1` orientation B did the same on CC1). The attempt order is unchanged (the three variants of the table), the scan stops at the first variant the cable GoodCRCs and waits the full response time for the answer; a variant that was acknowledged and then not answered is logged `[EMK] sw0=0x25 attempt 2 (PD 3.0, SVDM 1.0): acked, no answer` and the next variant is tried. PC13 (`pins::cc_vconn_gnd`, an Ra of about 1 kohm to ground on the CC1 net, `src/pd/emk_ra.hpp`) is driven high for the scan as before, except when the live line is CC1: there it would sit beside the K2's Rd on the live wire, so the attached plan keeps it low (one field, `Plan::pc13`; hardware check pending). The alone scan (no source) is unchanged: two orientations, 0x24 then 0x18, no Rd, PC13 high. The restore at the end of the scan is the same in both modes (the SWITCHES0, SWITCHES1 and POWER the scan found). What the last read did is kept per attach (`fusb302::last_cable_read()`, next to `physical_cable()`): mode none / alone / attached and the number of variants the chip acknowledged; log `[EMK] scan mode attached: active_cc=1 vbus_mv=5023 caps=1 sink=5 (diag vbus_ok=0 contract=0)` (sink = `pd::SinkState` number, 5 = Ready). Remote and web tool: GET_EMARKER part 2 grows from 14 to 16 bytes (tail: read mode 0 none / 1 alone / 2 attached, acknowledged-variant count) and the EM_LIB learn summary from 17 to 19 bytes with the same tail; the learn outcome has a fourth value, 4 `acked-no-answer` (the chip acknowledged the K2 but never answered), sent as outcome byte + 1 like the others; `k2_remote --json emarker ...` and the web tool decode them into `read_mode`, `attached` (true / false, null from older firmware or when no read ran) and `acks`, and the text render adds `read: source attached (Rd kept), 1 variant(s) acknowledged` or `read: cable alone`. This is how the "cable not read" facts tell silent alone from silent with the source attached. A read the driver refuses before it touches the wire (Ra mode on, a live sink inline) clears `last_cable_read()` to mode None and 0 acks first, so a refusal never reports the mode and acks of the read before it (fixed 2026-11-11, `tests/test_fusb302_scan.cpp` `test_refused_read_clears_the_last_read`); only the Sniff path returns earlier and keeps the last read. "Attached" never rests on the FUSB302 VBUSOK bit: it does not see the bottom receptacle's VBUS (STATUS0 0x23 / 0x33 at 5.1 V and 20 V, `docs/hardware/PORTS.md`, "Electrical identity"), so VBUS comes from the power monitor and VBUSOK is only an extra sign in `cc_probe.hpp` `vbus_abort`.
* Silent chip versus no chip (`k2/pd/ra_probe.hpp`, `ra_class.hpp`, `cable_fact.hpp`; pins and levels in `docs/hardware/PORTS.md`, "The CC front end"): an alone scan that finds no e-marker cannot tell a chipless cable from a cable whose chip is present but unpowered or silent, so the driver then runs a short probe of the chip's pull-down (Ra) on the cable's supply pin. It runs only when everything is restored and nothing else is on the wire (no source attached, no contract, no Rd, VBUS down); otherwise it refuses with a reason and the verdict stays "not probed". Three phases of three samples (about 330 ms in all): idle (nothing driven), VCONN on CC1, VCONN on CC2, each sampled at 2, 10 and 100 ms; the 2 ms sample is a transient and is never judged. A pull-down on CC2 collapses the K2's own CC2 idle bias (1.64-1.71 V) to 0 mV; under VCONN a driven pin with a pull-down reads about 2.64 V, a bare CC1 about 2.87 V and a bare CC2 about 3.27 V. Each driven line is judged against its own threshold (CC1 2775 mV, CC2 2960 mV, midway between its loaded and bare levels), never against the other line, and its 10 ms and 100 ms samples must sit on the same side; the line that is not driven is never judged. A verdict needs both signs, a single sample never decides, and anything else (a pin crossing its threshold between 10 and 100 ms, a held PLUS key, a missing sample, an aborted run) is `Unclear`. `fusb302::pull_down()` returns `PullDown` {NotProbed, None, Cc1, Cc2, Unclear}; it is reset at every scan and at detach. The pure `cablefact::classify(read, ReadInfo, PullDown)` folds that with the read outcome into `Fact` {Read, ChipSilent, NoChip, NotRead}: a read cable is `Read`; a chip that acknowledged the K2 without answering, or a pull-down on CC1 or CC2, is `ChipSilent`; no pull-down is `NoChip`; anything else (unclear, not probed, a source attached) stays `NotRead`. The Cable tab says "Chip, no answer" / "No chip" with the footer "Chip silent" / "No chip found", and the charger-test START log prints the fact word next to the limits. Display and log only: the limits still read an unread cable as unread (3 A, 20 V default), whatever the fact. The remote and web tool carry the verdict after the attached-scan fields, which keep their positions: GET_EMARKER part 2 grows from 16 to 17 bytes (byte 16 = pull-down), the EM_LIB learn summary from 19 to 20 bytes (byte 19), and `k2_remote emarker probe --json` (`EmarkerProbe`, 0x56) returns the raw samples of a fresh probe for fitting the thresholds. The thresholds are fitted to the 2026-11-11 hardware runs (empty port, chipless cable, a Baseus cable in both orientations, a CUKTECH 6 A cable; margins in `ra_class.hpp`, raw counts in `tests/test_ra_class.cpp`).
* PD trigger submenu (`PdTriggerPage`, pure model `TriggerSel` in `include/k2/ui/ui_pdtrig.hpp`): lists the source's PDOs. Short +/- adjust the target mV (PPS/AVS, in Adjust mode) or step the item (fixed PDO); long +/- move to the next/previous PDO; OK requests it (`Ui::device_trigger`), with a second confirm above 5 V (`trigger_needs_confirm`); long OK toggles V/A in Adjust mode. BACK releases the contract to 5 V (`fusb302::sink_release`) and pops. The submenu refuses outright when the link is inline (a live sink is attached) or there are no source caps, and leaves by itself if the link goes inline or detaches. A request made over the remote (PD_REQUEST) is not tied to the page: it stays until PD_RELEASE, a hard reset or detach.
* Identify (an entry of the Connection page's Actions pop-up, not a page): runs the Discover Identity / SVIDs / Modes / Get_Sink_Cap / Get_Sink_Cap_Extended (PD 3.x) / Status / Revision sequence (`Action::Identify` = 6, remote IDENTIFY_DEVICE 0x40; op 3 reads the second status part: full step masks, the dual-role reasons `pd::kIdDrp*` and the Sink_Capabilities_Extended block). The partner reads dual-role when its CC toggled before the attach (`WaitKind::DualRolePort`, latched until the port is empty or a steady Rp), when as the source it answered Get_Sink_Cap with a Sink PDO that draws current, or when PDO1 bit 29 is set; the Sink tab shows `Role: Dual-role` and the SKEDB `PDP` / `Sink` rows, and a twin learned from it keeps the SKEDB. The progress and result show in the footer and the answers fill the Sink tab rows (`ID`, `USB`, `Alt`, `Caps`); a skipped step reads "no answer". While a live sink is inline it is refused outright (no confirm): an inline K2 never transmits, and the Sink tab shows the sniffed identity marked "sniff" instead.
* Page names live in four places that `tests/test_page_names.py` keeps equal: `Page`/`Menu` in `include/k2/ui/ui_types.hpp`, `PAGES` in `tools/k2_remote.py`, `PAGES`/`MENUS` in `tools/web/k2proto.js` and the copy embedded in `tools/web/k2.html` (`make web-sync`). `GET_STATE.page` 8 + n decodes as `tools/<menu>` or `settings/<menu>`.

### Charging procedure runner

`ChargerTestSession` (resident in `Ui`; `ChargerTestPage` is only its view) owns `charger_test::Runner`, its bounded 95-step result array and protocol
selection. The pure runner uses the existing PD/FC drivers through a narrow environment;
it owns no hardware globals and allocates no heap. `Ui::tick` polls it with fresh power/link
state independently of rendering, including after page exit while releasing. Capture/redraw
never advances the test state. Text fields and a cached footer limit updates to changed pixels.

PD uses the real advertised PDOs (up to 1 A request, not a current-load test); PPS/AVS sweep
min/mid/max/mid/min on a retained contract. Each PPS APDO ends with one full-current row (top voltage at the APDO's
whole current, cable-clamped; docs/features/CHARGER_TEST_FLOW.md). Fixed/discrete tests reset between targets; continuous
QC/SCP retain the handshake for direction tests. Before advancing across a boundary, release
requires measured 4.75-5.50 V (vSafe5V) and a quiescent driver for 500 ms. Release timeout latches Unsafe,
blocks other tools, and requires a fresh safe baseline before clearing without resuming.
EPR release sends EPR_Mode Exit after the PDO1 PS_RDY, stopping keep-alives at 5 V.
PPS keep-alive renegotiation is allowed during a voltage hold, but hard resets or bad voltage fail.
Each target holds for one continuous second after reaching its required band; QC2 uses +/-2% and
has a bounded longer ramp timeout before the hold starts.
Legacy tests on a live PD table are skipped explicitly; no inline override is used.
QC3 Class B can request 20 V; QC3+ retains its 12 V ceiling and existing trigger UI ranges are unchanged.

The full setup, thresholds and exclusions are in `HW_TEST_PROCEDURES.md`, "On-device charging suite".

## Saved cables and Spoof

Link's Cable tab reads a cable; its Actions save it (`emlib`, `/emk/NN.pk`, menu model `include/k2/ui/ui_emmenu.hpp`).
Spoof answers an SOP' Discover Identity with a saved or built-in record (`emk_spoof::build_reply`: 5 data objects, the
cable-plug bit, the record's spec revision; the FUSB302's Auto-CRC sends the GoodCRC, so arming is refused inline).
A charger asks only when it sees Ra on the second CC: PC13 gives it (Ra on CC1, Rd on CC2). What works, with the
measurements: [hardware/PORTS.md](../hardware/PORTS.md).

## Charger test: PD re-attach for the low programmable rows

A run is a list of independent test units (`charger_test::Unit`: Pd, one per legacy protocol, PdLow), default order is the company-family order of the wizard (2026-11-06; `kDefaultUnits`): the OEM vendor units FCP, SCP, AFC, VOOC, SVOOC, SVOOC65, VIVO (one shared PD-silent attach), then Pd (its Xiaomi unit, the 0x2717 chain row and the modes its before/after diff finds, is the unit's tail, shown under Xiaomi), then QC2, QC3, QC3+, UFCS (a second PD-silent attach), then the low programmable rows last (`low_programmable()`: the C135's 3.3 V step latches the source until a mains replug). The probe order inside each group is fixed (`kDefaultUnits`); the PD rows are planned late when the caps are unknown at START (`Runner::replan_pd`). Every unit is self-contained and declares a session mode (`Mode::Pd` or `Mode::Legacy`), so the order can be rearranged (`Options::units`, remote `Cmd::ChargerUnits` 0x0C, `tools/ct_start.py --units qc2,qc3`; the list serves one START). The old single-sink handover / re-attach (`State::Handover`/`Reattach`, `Env::reattach`) is gone: states 8 and 9 are now `State::Detach` / `State::Attach`.

Unit lifecycle (`Runner::begin_detach` / `begin_attach`, `Env::detach()` / `Env::attach(Mode)`, `fusb302::unit_detach()` / `unit_attach(legacy)`):

1. Detach: sink forgotten (no release Request), Rd off, VBUS dark (below `pd::kVSafe0Mv` held `kDetachDarkHoldMs` = 300 ms, or `kDetachPlainDarkMs` = 100 ms with the Rd off for `kDetachOffMinMs` = 200 ms in all behind an attach that saw no contract above 21 V, no Hard Reset, no dip under vSafe5V and no FCP or SCP level (`Runner::note_rough`), bounded by `kDetachDarkMs` = 10 s; a source that never lets go, e.g. a USB-A port, gets `kDetachQuickMs` from the second unit on, and from the first when no source list was ever heard and VBUS never left 5 V during the detach: an A-to-C cable shows Rp but stays on). A source that sags or listed PD keeps the long bound. A USB-A port has no CC; the unit goes on after the bound. A port that had VBUS at START with no Rp and the K2's Rd off waits for nothing at the run's first detach, nor at its last one when nothing of PD was heard and VBUS never fell (`Runner::no_dark_wait`); a detach between two units keeps the bound. The run's first unit, when it is a Pd unit, has neither step 1 nor step 2's attach when START's own attach still stands (`Input::start_ms`, `Env::keep_attach`: it came up with the run's cable identity, and since its 5 V contract there was no dip, no Hard Reset, no new session and no other list); not on a self-powered run, a one-wire cable, a resumed run, or before the Deep cable check.
2. Attach(mode): Rd on as a fresh attach. `Mode::Pd`: the sink is PD-active, the first Source_Capabilities get exactly one Request (PDO 1), later re-announces are answered; the Runner then waits with `pd::VbusWait` for the caps and up to `kAttachContractMs` (3 s) for a Ready 5 V contract (else every pending row of the unit is `NoReattach`, "no PD after re-attach"; a source with no PD at all gets the plan's NoOffer). `Mode::Legacy`: PD-silent, caps are heard and recorded but never acknowledged. The unit is ready when PD has been quiet for `kLegacyQuietMs` (2.5 s) and VBUS has been steady at 5 V for `kLegacySteadyMs`; Hard Reset VBUS cycles are allowed while the source gives up. No fallback after `kLegacyGiveUpMs` (20 s): detach and one longer retry (`kLegacyRetryMs` = 60 s); still none: the unit's rows are skipped with `Reason::BlockedByPd` ("blocked by PD") and the card's handover outcome says "stayed PD".
3. Rows run (Baseline 500 ms of vSafe5V first; the run's first one counts from START, beside the VID read and the journal arm, unless the K2 is self-powered; a Pd attach's counts from its contract's PS_RDY through the Get_Source_Cap, at least `kAttachTailMs` 100 ms behind the answer, and whole before an EPR entry or after a dip, a Hard Reset or another list), VBUS judged on the latest sample (`power::vbus_fast_mv`), the transition capture armed per row. QC3 / QC3+ rows are a closed loop in `fc::Engine` (`qc::` helpers: `Settle`, `plan_pulses`, `batch_pulses`, `open_loop_limit_mv`): a batch is followed by a stable-VBUS wait (3 samples within 50 mV, bounded at 500 ms without movement), the last QC3 steps go out as single pulses, a QC3 down batch waits while more than 2 V of the descent has not arrived (`qc3-slow-fall-cut`), QC3 aims at the nearest level its steps reach and QC3+ at target - 100 mV, inside a -300 / +150 mV band, and a level above the open-loop bound (expected pulse count plus one step) aborts as overvoltage. Every batch writes Black Box mark 5 (`kMarkQc3Batch`: VBUS in mV, signed pulse count; decoded as `qc3-batch` by `tools/pd_trace.py`). Both lines are held at 0 V for 500 ms after any QC release before the next detection (`Engine::stop`/`abort` stamp it, `start` waits it out). A QC3+ attempt that never leaves ~5 V ends with `fc::Fail::NoResponse`, which the runner records as `Reason::NoQc3Plus` ("no QC3+ response", reason 33 in the 6-bit card field, `kReasonCount` 35; reason 34 is `Reason::ClassAOnly`, "Class A only (no 20 V)": the neutral Skip of a QC Class B 20 V row on a charger that gives no 20 V, no capture): a Skip for the row and the group, never a Fail; the reason is named in `charger_test.cpp`, `report_card.hpp` (`group_why`), `tools/report_card.py`, `tools/k2_remote.py` and the web UI. The card carries a passive label (`report_card::qc_label`: Qualcomm VID 0x05C6 plus a PPS range is "QC4+", at 100 W or more "QC5", otherwise none) shown in the legacy/QC section of the results and the card (`ui_cards.cpp`, `result_layout` `add_note`) and as an optional `"qc"` key of the card JSON; behaviour never keys on it.
4. Release, then detach only at a session boundary (the session mode changes: Legacy to Pd, Pd to Legacy, Legacy to PdLow, and the run's end). Consecutive Legacy units share one PD-silent attach (`Runner::continue_legacy`): the release drives D+/D- to 0 V, the line must be PD-quiet at 5 V again, and the next handshake starts `kLegacyGapMs` (500 ms) after the release at the earliest (the first handshake of a session waits `kLegacyFirstWaitMs` = 1000 ms after the attach settled). PD traffic or a VBUS excursion between two Legacy units falls back to a detach plus a fresh PD-silent attach. A unit list run alone still attaches in its own mode.

A unit failure never stops the run; only `ShutOff` (a PD row cut below its target whose source never returns, "source shut off (needs replug)") skips the rest. A PD row cut whose source then returns is `Reason::CutRecovered` ("VBUS cut, source recovered"), is not retried, and the runner waits (bounded by `kCapsReturnMs`) for valid caps before the next PD row. The PD plan takes its source capabilities from the first Legacy attach (caps are heard there), else from the first Pd attach (`late_pd_`). The identity probe runs at the end of the first Pd unit, while the charger sits in its 5 V contract.

One owner of the Request in Pd mode: the START's first caps queue the single Request for PDO 1 (`handle_frame`, `start_request_blockers`); `pd::VbusWait` holds the START wait for up to `kStartContractWaitMs` (3 s) while that Request is Requesting/Transition/Aborting; `Sink::release` while a PDO 1 Request is in flight only clears `held` and sends nothing (hardware 2026-11-04, UGREEN X865: a release during the pending first Request sent a second Request 12 ms later, TX timeout, two Accept/PS_RDY pairs). The Runner itself calls `request_pd` only for the rows. A reboot inside a unit restores from the journal as Skip(RebootHandover) for a Legacy attach (`Phase::Handover`) or Stopped with the pending rows otherwise.
