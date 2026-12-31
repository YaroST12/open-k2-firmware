<!-- SPDX-License-Identifier: GPL-3.0-or-later
     Copyright (C) 2026 Yaraslau Furman -->
# WITRN K2 (AT32F403A) - Handoff

Updated 2026-12-13: prose pass.

Entry point for a new contributor: how to build, test, flash and debug, the hardware facts the firmware relies
on, and the open issues. Feature status and what is verified on hardware: [`ROADMAP.md`](../ROADMAP.md). Code layout,
flash map, USB modes, PD driver model: [`ARCHITECTURE.md`](../architecture/ARCHITECTURE.md). Screen design:
[`UI_DESIGN.md`](../ui/UI_DESIGN.md). Rules: [`CODING_STANDARDS.md`](CODING_STANDARDS.md).

## Hardware summary

The board, with measured numbers and gotchas: [`hardware/K2.md`](../hardware/K2.md); the ports and the CC front end:
[`hardware/PORTS.md`](../hardware/PORTS.md); every pin: `include/k2/drivers/pins.hpp`. For working on it, three facts matter
most: there is no debugger (PA13/PA14 are keys and PA15/PB3/PB4 drive the LCD, so SWJ is off), USB Link defaults to HID+WebUSB
(K2 > USB), and the bootloader owns 0x08000000..0x08003800 (the app starts at 0x08003800; flash map:
`include/k2/drivers/flash_map.hpp`, [`architecture/STORAGE.md`](../architecture/STORAGE.md)).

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

Reads up to 0x08100000 are proven by complete full backups, and `restore-native` writing above 0x080E0000 was
verified on a K2 on 2026-11-27 (ROADMAP "Native restore").

## How to work

1. **Set up a worktree**: `git worktree add .claude/worktrees/<topic> -b k2/<topic> main`, then fill
   `third_party/tinyusb` and `third_party/lwip` (submodules that arrive empty): `git submodule update --init` (needs the
   network), or copy them from a populated checkout. `third_party/fonts` is tracked. Without them the build fails.
2. **Build**: `make docker-build` (needs the `open-k2-builder` image, `make docker-image` once). The host has no
   ARM toolchain.
3. **Gate**: `make gate-quick` once per batch of finished branches, before a merge into `main`, a flash or a push (a branch alone:
   its targeted tests and the ARM build): build with -Werror, layout invariants, stack,
   map, boot emulator, command ids, doc links, quirk guards, all tests, size. `make gate` about once per version bump: the same
   with the wide test sweeps, the sanitizers and the variant images ([TESTING.md](TESTING.md#the-two-gates)). Docs-only commits need neither.
4. **Smoke**: `make smoke` = gate + flash + `tools/hw_smoke.py`, results in `build/smoke/<hash>/`. It needs the K2
   on the HID port (C-to-A cable) with USB Link on (K2 > USB > HID; HID+WebUSB is the default). The K2 is a shared device with one owner, the coordinator: nobody flashes it or changes VBUS
   unattended, and run no ad-hoc flash loops.
5. **Flash by hand**: `python3 tools/k2_flasher.py flash build/open_k2.k2 --auto-dfu` (app running, no button). If
   the app does not answer, hold MINUS while plugging in USB. Log: `build/k2_flasher.log`.
6. **UI check**: the `k2-qa` agent drives `tools/k2_remote.py` (press, `page home|pd|diag|lines|tools`,
   screenshots) against `ui/UI_SYSTEM.md` and the `k2-micro-gui` rules. It never flashes and never triggers voltages.
7. **Debug PD**: the board has no debugger, so use these:
   - **Black Box**: `python3 tools/pd_trace.py live` (or `dump`, `captures`, `capture N`, `decode FILE`) shows every PD message, FUSB302 event and VBUS/IBUS sample with timestamps. Trigger-frozen captures survive a reboot or a fault (RAM, `.noinit`) and are lost at power-off.
   - **Log lines**: add a `[TAG] ...` log line to make a hypothesis observable. `[BOOT] reset=` and `[SESS] previous session` tell why and where the last run ended.
   - **Fast transitions** (a charger that drops VBUS right after an Accept): `python3 tools/pd_trace.py transition arm` (or let the charger test arm it), reproduce, `transition trigger` when it happens, then `transition dump --png out.png` (CSV with `--csv`; `transition list` / `dump --seq N` for the files the charger test kept; `transition decode FILE` for a raw dump). The window is 1.92 s at about 1 kHz.
   - **Whole-run record** (log, PD records, power samples, charger-test run events, heartbeat, in one timeline; no device lock, so it runs next to `ct_start.py`): `python3 tools/k2_stream.py record --out runs/<name> --until-run-end`, then read with `k2_stream.py view runs/<name>`. `docs/architecture/DEBUG_STREAMING.md` also inventories every source the device holds. See `HW_TEST_PROCEDURES.md` T25.
   - **Two K2s on one PC**: `python3 tools/k2_select.py list --ping` (serial, firmware, HW revision, port), then `--k2 <serial>` or `--k2 <port path>` (or `K2_DEVICE=`) on k2_remote, k2_flasher, k2_stream, k2_mixsoak, ct_start, pd_spec, pd_stress and the other K2 tools. The serial is 8 hex digits from the chip's ID, the same after a reset, flash or factory wipe (firmware before it: `0001` on every K2). A selector is resolved to the USB port path at the start, since the bootloader reports `20230727` on every K2 and the port survives the flash's app, bootloader, app re-enumeration; the flasher waits for the bootloader on the same port, never another K2's. A K2 already in the bootloader can only be named by port. No selector and two K2s: refuse and list. Locks: a selected tool holds the lock file `k2-device-<port path>.lock` exclusively and the global `k2-device.lock` shared (both in the lock directory, see `tools/k2_lock.py`), so tools on different K2s coexist and an old-style tool (no selector, `K2_DEVICE=any`) waits for all of them. `python3 tools/k2_select.py free --k2 <id>` is the check; it also names a program that has the K2 open without the lock, such as a browser. Per-K2 flasher log and backup names carry the port; the CDC port comes from sysfs (the `/dev/serial/by-id` name carries the serial, but K2s with older firmware share one). Run mixsoaks side by side with different `--k2` and `--out`. perf_gate, proto_lab, pd_trace and sniff_stream open the shell of the selected K2, or refuse when several are plugged in and none is selected.
   - **Hardware test procedures** (safety rules, setup, one section per protocol or feature, results log): `docs/dev/HW_TEST_PROCEDURES.md`.
   - **Interactive terminal**: `python3 tools/k2sh.py` (prompt `k2> `, history `~/.k2sh_history`, Tab completion from the k2_remote argparse tree). Every k2_remote subcommand runs in-process. Each one opens the link and takes the device lock for itself, so other tools run between commands and a replugged K2 is picked up. Use `help [cmd]`, `:json`, `watch [-n s] <cmd>`, `!<line>` / `sh <line>` to the CDC shell (msg# decoded; closing it resets the shell's D+/D-/FC/PD overrides, back to 5 V), and `-c 'state; pdos'` for scripts.
   - **Raw register writes** (lab `accp raw`, shell register pokes): the adapter keeps what was written until it is powered off. Undo them, or power-cycle the charger, before judging any of its limits or results. A raw SCP session on the FH22 left its UFCS 11 V cap at 1820 mA instead of 4000 mA until a power cycle (2026-12-08).
8. **Commits**: `<type>(<scope>): <summary>`, sections Summary / Rationale / Key Changes, explicit `git add`.
9. **Zero-wait placement** (`tools/zw_hot.txt`, measured basis: `docs/research/hw-memory.md`): the link puts the
   list's pins (P) and the hot tables in the asserted hot block, then its sampled code (H) hottest first; what does
   not fit runs past 0x08040000. Gate step "hot" prints the names matched, the bytes kept and the share of the
   profile's samples in the window: refresh when it drops or once per release (about 15 min):
   `make docker-build BUILD_DIR=build-prof K2_PCPROF=2`, flash it, `k2_stream.py record --out runs/<run>/stream
   --kinds log` and `python3 tools/zw_workload.py --out runs/<run>/work --phases idle,pages,ct,ctm,pdspec` (charger
   on the bottom port), then `python3 tools/zw_plan.py list --log runs/<run>/stream/log.jsonl --map
   build-prof/open_k2.map --elf build-prof/open_k2.elf --b1 3.07 --b2 3.07 --keep-pins tools/zw_hot.txt --out
   tools/zw_hot.txt`. P lines carry over by name; add a deadline function by hand as `P 0 0 <mangled name>`.
   A profile knows only the pages and protocols it ran. On 2026-12-30 the new list alone put the e-marker and vendor-name helpers past the
   window (`pd_codec` +59 %), so the list is the new profile plus 0.3 of the old one's heat, cut at 165.5 KB of H lines (more pushes the
   selftest's timed bodies out). Run `make perf-check` after a refresh.
   Placement comes from the profile only (2026-12-16): no source marker places code, and unlisted code runs past the
   window (the window's tail holds whatever the linker puts after the list). Which files are compiled for speed (-Os
   rather than -Oz) is `tools/speed_files.txt`. `K2_COLD` (include/k2/core/hot.h) marks an error, recovery or setup path
   inside hot code: out of line, in `.text.unlikely`, never placed. Gate step "hot" fails when a P line lies outside the
   hot block, when an H line (profile heat > 0) lies past 0x08040000 (the window is full: trim the hot block, mark a
   cold path, or drop the coldest H lines), and in the selftest image when the body of a deadline or hot check, or a helper it
   is timed with, is past the window. Unlisted k2 functions are info only.
10. **Passes over the link's assembly** (`tools/link_as.py`, called as the LTO link's assembler): `tools/asm_memzero.py` joins the zero load
   and the call of `memset`; `tools/asm_outline.py` moves repeated sequences of cold code into shared pieces named `k2_outlined_<hash>`
   (-7.7 KB, about 9 s of a full build). Left alone: `tools/zw_hot.txt` with its lambdas, what an interrupt or a fault reaches, RAM and
   hot-block code, inline asm, the timed drivers and PD code (`TIMED` in the pass) and what the selftest measures
   (`tools/outline_keep.txt`; the gate says when a name is missing). `tools/outline_check.py` runs in every link: it inlines the pieces of
   the linked image back and compares each function with the compiler's own assembly; an error there fails the build.
   - **Bisect**: `make docker-build BUILD_DIR=build-lab K2_OUTLINE=0` leaves the outliner out.
   - **A fault address in a piece** reads as `k2_outlined_<hash>` without a source line. If the piece ends in `bx lr`, the saved LR is the
     call site: decode that. If it ends in a jump or a return it may have been entered by `b.w`, and LR says nothing about the site:
     `arm-none-eabi-objdump -d` and search for the name lists the few places it can be.
11. **Perf check** (the selftest image, `docs/dev/MATH_SELFTEST.md`): `make gate` (not `gate-quick`) also builds `build-selftest/`, which copies
   `build/`'s zero-wait placement. With the K2 free: flash `build-selftest/open_k2.k2`, `make perf-check`, then flash
   `build/open_k2.k2` back.

## Headless dashboard QA on a real K2

Two ways to run `tools/web/k2.html` in headless Chrome against the K2.

**Relay (the QA path).** `tools/k2_web_relay.py` holds the K2 (the device lock, for the whole session) and passes the page's
frames over HTTP; `?relay` in the page URL selects it. `tools/web_qa_real.mjs` starts the relay, runs the checks (connect, Home,
Charger library list / card / idle / rename, results: the charger-test page and the card's results with its PD Spec
report, Settings) and writes a screenshot per check and `verdict.json`:

    python3 tools/k2_stream.py record --out runs/<name>/stream --kinds log,trace,run   # first: it needs the lock for a moment to start
    node tools/web_qa_real.mjs --runs runs/<name>/web --idle 60

The rename check renames the open card through the relay's `/relay/cmd` (k2_remote cannot run while the relay holds the
lock) and names it back; a card without a given name is skipped unless `--rename-any`. Card reads are counted from the
relay's per-command frame counts (`/relay/stats`). `--fake` (with `--answers a120m`: a charger's PD and UFCS answers from `tests/fixtures/charger_answers.txt`) puts `tools/k2_fake_wire.py` behind the relay (no K2; the node
test does this). For manual use: `python3 tools/k2_web_relay.py`, then open `http://127.0.0.1:8766/?relay`.

**WebHID with a saved grant (not yet run with the K2).** Headless Chrome has no device chooser: `requestDevice` never
answers, and CDP `DeviceAccess` does not see the HID chooser (Chrome 158). What was checked (2026-12-10, Chrome 158, a
non-K2 HID device, listed only, never opened): headless Chrome returns a grant found in the profile's `Default/Preferences`
through `navigator.hid.getDevices()`, and the page opens a granted K2 by itself. The entry was written by hand:

    "profile": {"content_settings": {"exceptions": {"hid_chooser_data": {"http://localhost:8765,*": {
      "setting": {"chosen-objects": [{"name": "Open-K2 Logger", "vendor-id": 1814, "product-id": 20576, "serial-number": "4ED13138"}]}}}}}}

The serial is that K2's own (`python3 tools/k2_select.py list`), one entry per K2. A grant that needs no serial and covers
every K2 is Chrome's policy, in `/etc/opt/chrome/policies/managed/k2.json` (from the Chrome policy list; not tried here):

    {"WebHidAllowDevicesForUrls": [{"devices": [{"vendor_id": 1814, "product_id": 20576}], "urls": ["http://localhost:8765"]}]}

Not checked: that a headed Connect writes this same entry and that it survives a restart (Chrome keeps a grant across
restarts only for a device with a serial number, which every K2 has). Steps:
1. `make web`, then `google-chrome --user-data-dir=$HOME/.cache/k2-webhid http://localhost:8765/k2.html`, press Connect, pick
   the K2, close Chrome. The grant belongs to that exact origin (host and port). Or write the entry above, Chrome closed.
2. `google-chrome --headless=new --user-data-dir=$HOME/.cache/k2-webhid --remote-debugging-port=0 http://localhost:8765/k2.html`.
Delete the profile's `DevToolsActivePort` before each start: a stale one from the last run names a dead port, and a CDP
client that reads it hangs. Pressing Disconnect in that profile forgets the K2 (repeat step 1). No frame counts on this
path; use the relay for the library checks.

## Open issues, each with the next step

The full list is [`ROADMAP.md`](../ROADMAP.md) (Current bugs) and [`ROADMAP_CHECKS.md`](../ROADMAP_CHECKS.md) (not yet verified on hardware). The RAM budget and what could be saved:
[`research/hw-memory.md`](../research/hw-memory.md) "RAM audit".

| Issue | State | Next step |
|---|---|---|
| Self-powered boot (PLUS held at plug-in) | `bootmode` presents Rd on CC2 (PLUS) or CC1 (OK) and shows a `SELF-PWR` chip. Hardware result (2026-11-01, charger alone on the bottom port): the K2 runs only while PLUS is held and dies on release. `SELF-PWR` stays up only when the K2 is plugged into a laptop's USB-C port (which supplies 5 V on its own). A key mode pins one Rd and moves it once; Rd on both lines is never presented (it is the Debug Accessory signature, and a OnePlus brick latched its Rp off). A warm reset keeps the pin only when the pin mark (backup register DR21, written by a pinned boot) says the K2 was pinned; the chip register is never read. HID-powered regression check: T24. A charger run survives power loss by resuming from the `/jr` journal (`mt.rec` = self-supplied flag, units, cable, seq; `at.rec` = per-unit loss count; a reboot always auto-resumes after 0.5 s of steady VBUS, the 3rd loss in one unit skips it as "rebooted 3x" and the run goes on; BACK at boot cancels; a K2 running from the measured port's VBUS with no key is "bus-powered" (`power_source`, `[PWR] supply:`) and runs like a self-powered one). Procedure: `HW_TEST_PROCEDURES.md` T23. | Run the boot power trace (`[BOOT] t=.. vbus=.. cc1=.. cc2=..`, `[SESS] last boot trace`) with PLUS held, with the HID cable attached through a C-to-A cable whose 5 V is cut (data only), so the trace is visible while the charger is the only supply. Open question: whether the charger ever sees our Rd on the bottom port and whether the K2's supply runs from that port's VBUS at all. |

## Protocol and format references

[`FASTCHARGE_PROTOCOLS.md`](../protocols/FASTCHARGE_PROTOCOLS.md) (D+/D- and UFCS: decisions and measurements),
[`PORTS.md`](../hardware/PORTS.md), [`EMARKER_JSON.md`](../features/EMARKER_JSON.md),
[`CHARGER_QUIRKS.md`](../features/CHARGER_QUIRKS.md). Where the hardware
knowledge comes from: [`PROVENANCE.md`](../../PROVENANCE.md).
