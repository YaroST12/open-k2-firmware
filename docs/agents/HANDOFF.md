<!-- SPDX-License-Identifier: GPL-3.0-or-later
     Copyright (C) 2026 Yaraslau Furman -->
# WITRN K2 (AT32F403A) - Handoff

Entry point for a new contributor: how to build, test, flash and debug, the hardware facts the firmware relies
on, and the open issues. Feature status and what is verified on hardware: [`ROADMAP.md`](../ROADMAP.md). Code layout,
flash map, USB modes, PD driver model: [`ARCHITECTURE.md`](../ARCHITECTURE.md). Screen design:
[`UI_DESIGN.md`](../UI_DESIGN.md). Rules: [`CODING_STANDARDS.md`](../CODING_STANDARDS.md).

## Hardware summary

| Item | Value |
|---|---|
| MCU | Artery AT32F403AVGT7, Cortex-M4F, 1 MB flash. 8 MHz HEXT through the PLL to 240 MHz (HICK fallback), APB2 120 MHz, APB1 120 MHz (both /2: SPI3 and USART2 sit on APB1; `src/drivers/crm.cpp`) |
| Pins | `include/k2/drivers/pins.hpp` (the single pin map) |
| PD controller | FUSB302 on the bit-banged I2C bus PB10/PB11, address 0x22 (`include/k2/drivers/fusb302.hpp`) |
| Power monitor | INA226 at 0x40 on the bit-banged bus PB8/PB9; INA228 and INA237 are auto-detected (`include/k2/drivers/power_monitor.hpp`) |
| Accelerometer | LIS2DH12 (id 0x33) or SC7A20 (id 0x11) at 0x18 on the PB8/PB9 bus |
| Display | ST7789V 240x240 on SPI3, CS PA15, 8-bit simplex TX, backlight PB7 as a plain GPIO |
| D+/D- | analog switch matrix PA7/PB0 (D+) and PB1/PB2 (D-); USART2 PA2 (TX to D-) and PA3 (RX from D+) for UFCS/VIVO |
| USB | full-speed device, packet memory at 0x40006000, HID logger VID 0x0716 / PID 0x5060; off by default (runtime setting) |
| Buttons | PA13/PA14/PA15-class lines are shared with the debug port, so SWJ is disabled and there is no debugger |

Flash layout: the bootloader owns `0x08000000..0x08003800`; the application is linked at `0x08003800`
(vector table), with the layout markers in `link.ld`. The writable regions and the read-only device storage are in
`include/k2/drivers/flash_map.hpp` and `docs/ARCHITECTURE.md` ("Flash map").

## First contact with a new K2 (read before the first flash)

The area `0x080E0000..0x08100000` holds data that was on the unit before this firmware: settings and e-marker
records. Since c1b80557 this firmware's volume (`0x080CB000..0x080F7800`) and debug ring (`..0x080FF800`) run over
it, so its first boot formats over those pages. The full backup taken before that is what puts them back
(`k2_remote.py factory-wipe --confirm`, then `k2_flasher.py flash ORIGINAL.k2 --restore-native <backup>`; README
"Going back to the original firmware"). Before flashing anything onto a new unit:

1. Put the K2 in DFU (hold MINUS while plugging in USB), then `python3 tools/k2_flasher.py probe` must report a
   confirmed K2.
2. `python3 tools/k2_flasher.py backup <DIR outside the repo>` (full by default; `flash` also backs up first unless `--no-backup`). Exit 0 = the whole 1 MB was read twice and
   compared. Exit 3 = the bootloader refused above some address (`manifest.json`: `last_readable_address`,
   `refused_at`): the dump is partial, and `flash` refuses this firmware after it.
3. Keep the dump safe (copy it off the machine). Only then use the firmware normally.

Reads up to 0x08100000 are proven by complete full backups; whether the bootloader erases and writes above
0x080E0000 (`restore-native`) is not yet checked on hardware.

## How to work

1. **Set up a worktree**: `git worktree add ../open-k2-<topic> -b k2/<topic> main`, then copy
   `third_party/tinyusb` and `third_party/lwip` from a populated checkout (they are submodule gitlinks and arrive
   empty; see Open issues). `third_party/fonts` is tracked. Without them the build fails.
2. **Build**: `make docker-build` (needs the `open-k2-builder` image, `make docker-image` once). The host has no
   ARM toolchain.
3. **Gate**: `make gate` = build with -Werror, layout invariants, map check, command-id uniqueness, all tests,
   size against `tools/size_baseline.txt`. About 20 s with parallel make. Docs-only commits do not need it.
4. **Smoke**: `make smoke` = gate + flash + `tools/hw_smoke.py`, results in `build/smoke/<hash>/`. It needs the K2
   on the HID port (C-to-A cable) with USB enabled (Settings > USB Link > HID), because the USB link is **off by
   default**. The K2 is a shared device with one owner, the coordinator: nobody flashes it or changes VBUS
   unattended, and there are no ad-hoc flash loops.
5. **Flash by hand**: `python3 tools/k2_flasher.py flash build/open_k2.k2 --auto-dfu` (app running, no button). If
   the app does not answer, hold MINUS while plugging in USB. Log: `build/k2_flasher.log`.
6. **UI check**: the `k2-qa` agent drives `tools/k2_remote.py` (press, `page home|pd|diag|lines|tools`,
   screenshots) against `UI_DESIGN.md`. It never flashes and never triggers voltages.
7. **Debugging PD**: there is no debugger. Use the Black Box: `python3 tools/pd_trace.py live` (or `dump`,
   `captures`, `capture N`, `decode FILE`) shows every PD message, FUSB302 event and VBUS/IBUS sample with
   timestamps; trigger-frozen captures survive a reboot or a fault (RAM, `.noinit`), not a power-off. Add a `[TAG] ...` log line to make a hypothesis
   observable; `[BOOT] reset=` and `[SESS] previous session` tell why and where the last run ended.
   **Fast transitions** (a charger that drops VBUS right after an Accept): `python3 tools/pd_trace.py transition
   arm` (or let the charger test arm it), reproduce, `transition trigger` when it happens, then
   `transition dump --png out.png` (CSV with `--csv`; `transition list` / `dump --seq N` for the files the charger
   test kept; `transition decode FILE` for a raw dump). About 1 kHz, 1.92 s window.
   **Whole-run record** (log, PD records, power samples, charger-test run events, heartbeat, in one timeline, no
   device lock, runs next to `ct_start.py`): `python3 tools/k2_stream.py record --out runs/NAME --until-run-end`,
   read with `k2_stream.py view runs/NAME`; see `docs/DEBUG_STREAMING.md` (also the inventory of every source the
   device holds) and `HW_TEST_PROCEDURES.md` T25. Hardware test procedures (safety rules, setup, one section per
   protocol or feature, results log): `docs/HW_TEST_PROCEDURES.md`.
   **Interactive terminal**: `python3 tools/k2sh.py` (prompt `k2> `, history `~/.k2sh_history`, Tab completion
   from the k2_remote argparse tree). Every k2_remote subcommand runs in-process; each one opens the link and takes
   the device lock for itself, so other tools run between commands and a replugged K2 is picked up. `help [cmd]`,
   `:json`, `watch [-n s] <cmd>`, `!<line>` / `sh <line>` to the CDC shell (msg# decoded; closing it resets the
   shell's D+/D-/FC/PD overrides, back to 5 V), `-c 'state; pdos'` for scripts.
   **Raw register writes** (lab `accp raw`, shell register pokes): the adapter keeps what was written until it is
   powered off. Undo them, or power-cycle the charger before judging any of its limits or results; a raw SCP
   session on the FH22 left its UFCS 11 V cap at 1820 mA instead of 4000 mA until a power cycle (2026-12-08).
8. **Commits**: `<type>(<scope>): <summary>`, sections Summary / Rationale / Key Changes, explicit `git add`.
9. **Zero-wait placement** (`tools/zw_hot.txt`, measured basis: `docs/agents/research/hw-memory.md`): the link puts the
   list's pins (P) and the hot tables in the asserted hot block, then its sampled code (H) hottest first; what does
   not fit runs past 0x08040000. Gate step "hot" prints the names matched, the bytes kept and the share of the
   profile's samples in the window: refresh when it drops or once per release (about 15 min):
   `make docker-build BUILD_DIR=build-prof K2_PCPROF=2`, flash it, `k2_stream.py record --out runs/<run>/stream
   --kinds log` and `python3 tools/zw_workload.py --out runs/<run>/work --phases idle,pages,ct,ctm,pdspec` (charger
   on the bottom port), then `python3 tools/zw_plan.py list --log runs/<run>/stream/log.jsonl --map
   build-prof/open_k2.map --elf build-prof/open_k2.elf --b1 3.07 --b2 3.07 --keep-pins tools/zw_hot.txt --out
   tools/zw_hot.txt`. P lines carry over by name; add a deadline function by hand as `P 0 0 <mangled name>`.
   `K2_HOT` still picks -Os over -Oz for its file; its code goes into the window after the list, so new code
   takes the room left until the next profile.

## Headless dashboard QA on a real K2

Two ways to run `tools/web/k2.html` in headless Chrome against the K2.

**Relay (the QA path).** `tools/k2_web_relay.py` holds the K2 (the device lock, for the whole session) and passes the page's
frames over HTTP; `?relay` in the page URL selects it. `tools/web_qa_real.mjs` starts the relay, runs the checks (connect, Home,
Charger library list / card / idle / rename, results: the charger-test page and the card's results with its PD Spec
report, Settings) and writes a screenshot per check and `verdict.json`:

    python3 tools/k2_stream.py record --out runs/<run>/stream --kinds log,trace,run   # first: it needs the lock for a moment to start
    node tools/web_qa_real.mjs --runs runs/<run>/web --idle 60

The rename check renames the open card through the relay's `/relay/cmd` (k2_remote cannot run while the relay holds the
lock) and names it back; a card without a given name is skipped unless `--rename-any`. Card reads are counted from the
relay's per-command frame counts (`/relay/stats`). `--fake` puts `tools/k2_fake_wire.py` behind the relay (no K2; the node
test does this). For manual use: `python3 tools/k2_web_relay.py`, then open `http://127.0.0.1:8766/?relay`.

**WebHID with a saved grant (not yet run with the K2).** Headless Chrome has no device chooser: `requestDevice` never
answers, and CDP `DeviceAccess` does not see the HID chooser (Chrome 158). What was checked (2026-12-10, Chrome 158, a
non-K2 HID device, listed only, never opened): headless Chrome returns a grant found in the profile's `Default/Preferences`
through `navigator.hid.getDevices()`, and the page opens a granted K2 by itself. The entry was written by hand:

    "profile": {"content_settings": {"exceptions": {"hid_chooser_data": {"http://localhost:8765,*": {
      "setting": {"chosen-objects": [{"name": "Open-K2 Logger", "vendor-id": 1814, "product-id": 20576, "serial-number": "0001"}]}}}}}}

Not checked: that a headed Connect writes this same entry and that it survives a restart (Chrome keeps a grant across
restarts only for a device with a serial number; the K2 reports "0001"). Steps:
1. `make web`, then `google-chrome --user-data-dir=$HOME/.cache/k2-webhid http://localhost:8765/k2.html`, press Connect, pick
   the K2, close Chrome. The grant belongs to that exact origin (host and port). Or write the entry above, Chrome closed.
2. `google-chrome --headless=new --user-data-dir=$HOME/.cache/k2-webhid --remote-debugging-port=0 http://localhost:8765/k2.html`.
Delete the profile's `DevToolsActivePort` before each start: a stale one from the last run names a dead port, and a CDP
client that reads it hangs. Pressing Disconnect in that profile forgets the K2 (repeat step 1). No frame counts on this
path; use the relay for the library checks.

## Verified on hardware vs not

Verified: PD trigger (fixed) and PPS on a lone charger; Identify on a Pixel; e-marker read and save; Black Box
capture (flash persistence retired in 1.4.3); the inline-load loop fix; the charger test on the author's chargers (per-charger
evidence in `CHARGER_QUIRKS.md`).

Not verified: Spoof acceptance by a charger; Pixel replug after Identify; PPS step-down; WebHID in Chrome. (The cable
resistance meter was removed in 1.4.)

## Open issues, each with the next step

| Issue | State | Next step |
|---|---|---|
| Self-powered boot (PLUS held at plug-in) | `bootmode` presents Rd on CC2 (PLUS) or CC1 (OK) and shows a `SELF-PWR` chip. Hardware result (2026-11-01, charger alone on the bottom port): the K2 runs only while PLUS is held and dies on release. `SELF-PWR` only stays up when the K2 is plugged into a laptop's USB-C port (which supplies 5 V on its own). A key mode pins one Rd and moves it once; Rd on both lines is never presented (it is the Debug Accessory signature, and a OnePlus brick latched its Rp off). A warm reset keeps the pin only when the pin mark (backup register DR21, written by a pinned boot) says the K2 was pinned; the chip register is never read. HID-powered regression check: T24. A charger run survives power loss by resuming from the `/jr` journal (`mt.rec` = self-supplied flag, units, cable, seq; `at.rec` = per-unit loss count; a reboot always auto-resumes after 0.5 s of steady VBUS, the 3rd loss in one unit skips it as "rebooted 3x" and the run goes on; BACK at boot cancels; a K2 running from the measured port's VBUS with no key is "bus-powered" (`power_source`, `[PWR] supply:`) and runs like a self-powered one). Procedure: `HW_TEST_PROCEDURES.md` T23. | Run the boot power trace (`[BOOT] t=.. vbus=.. cc1=.. cc2=..`, `[SESS] last boot trace`) with PLUS held, with the HID cable attached through a C-to-A cable whose 5 V is cut (data only), so the trace is visible while the charger is the only supply. Open question: whether the charger ever sees our Rd on the bottom port and whether the K2's supply runs from that port's VBUS at all. |
| Spoof timing | Replies are sent from the 20 ms `poll()`; a source's tVDMSenderResponse is about 30 ms, and the FUSB302 cannot present Ra on the second CC (unknown whether `cc_vconn_gnd` can) | Move the SOP' reply into the FUSB302 interrupt path or poll at 1 ms during an armed spoof; capture a real charger's query with the Black Box to see whether it ever asks without Ra. |
| `third_party` not in git | `tinyusb` and `lwip` are gitlinks (mode 160000) whose contents are absent in a fresh worktree; the build fails until they are copied in | `git submodule update --init` needs the submodule URLs recorded in `.gitmodules` and network; either record them and pin the commits, or vendor both trees. Until then, copy from a populated checkout. |
| Pixel replug after Identify | not verified | Replug a Pixel after Identify with `pd_trace.py live` running and check that the link guard releases. |
| RAM footprint ideas (reviewed 2026-11-07, not taken) | The default build (K2_NET=0) has about 17.7 KB free above `.bss` and 11.5 KB of PSP spare; the K2_NET=1 build about 9.3 KB free (floor 8192) and 2.3 KB of PSP spare, so RAM only matters for the network build. Rejected: a union of the Tools menu pages inside `Ui` (loses per-page selection state, skips `leave()` of stacked menus); shrinking the Black Box ring, captures, the HID log ring, the HID TX queue, BinLog, ADC sweeps and ripple samples (all take from the diagnostic channels); the lwIP pool shrink (about 3 KB, unverified against HTTP throughput); serving the dashboard from littlefs instead of `.rodata`. | If the net build runs short of RAM: the lwIP pool shrink first (measure a dashboard load with `pd_trace.py` idle), then move `pdtrace` captures into the overlay. |

## Protocol and format references

[`FASTCHARGE_PROTOCOLS.md`](../FASTCHARGE_PROTOCOLS.md) (D+/D- and UFCS: decisions and measurements),
[`K2_PORTS_SPEC.md`](../K2_PORTS_SPEC.md), [`EMARKER_JSON.md`](../EMARKER_JSON.md),
[`FEATURE_PROTOTYPES.md`](FEATURE_PROTOTYPES.md), [`CHARGER_QUIRKS.md`](../CHARGER_QUIRKS.md). Where the hardware
knowledge comes from: [`PROVENANCE.md`](../../PROVENANCE.md).
