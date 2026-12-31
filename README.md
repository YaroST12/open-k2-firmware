# Open-K2 Firmware

Updated 2026-12-13: prose pass.

**[Charger library](https://yarost12.github.io/open-k2-firmware/chargers/)** · **[Dashboard](https://yarost12.github.io/open-k2-firmware/k2.html)** (Chrome or Edge) · **[Flasher](https://yarost12.github.io/open-k2-firmware/)** (Chrome or Edge) · [Add a charger](https://github.com/YaroST12/open-k2-firmware/issues/new?template=add-charger.yml) · [Releases](https://github.com/YaroST12/open-k2-firmware/releases)

Open-source bare-metal C++23 firmware for the **WITRN K2 USB-PD Analyzer / Power Meter** (Artery AT32F403A). You flash it through the K2's own bootloader, which the firmware never touches.

Not affiliated: WITRN is a trademark of its owner, and this project is independent of it.
[`PROVENANCE.md`](PROVENANCE.md) explains where the hardware knowledge comes from and what this repository holds and omits.
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) lists the bundled third-party components and their licences.

**Jump to:** [What it does](#what-it-does) | [UI walkthrough](#ui-walkthrough) | [Hardware](#hardware) | [Download / flash](#download--flash) | [Build](#build) | [USB link modes](#usb-link-modes) | [Flashing](#flashing) | [Saved data](#saved-data) | [Browser dashboard](#browser-dashboard) | [Recovery](#recovery) | [License](#license)

## What it does

- **Power meter**: volts, amps, watts and energy, trend graphs, a ripple scope, D+/D-/CC1/CC2 line levels.
- **USB-PD analyzer**: passive by default; decodes the charger's offers (Fixed, PPS, AVS, EPR; PD 2.0–3.3), the cable's e-marker and the device's request, inline or standalone. **Trigger** asks for a PDO or a PPS/AVS voltage; **PD Limit** (a build option) narrows what an inline device is offered.
- **Fast-charge triggers** on D+/D-: QC, AFC, FCP/SCP, VOOC and an auto detector.
- **Scan protocols** (the charger test): guided no-load tests of every PD, PPS, AVS and legacy mode, with per-step results saved in the Charger library and shared as a QR code. **Validate PD Spec** checks a PD charger against the specification limits and sweeps its PPS and AVS ranges. The two tests run alone. The K2 shows verdicts and short toasts; the full report (windows, reasons) is on the browser dashboard and the QR results page, and the dashboard adds live step curves.
- **Cables**: e-marker read and save, cable-identity Spoof. The HID-cable Loop probe is a build option (`K2_LOOPPROBE=1`, see `docs/features/LOOP_PROBE.md`).
- **Devices**: Sink library (twins) and **Compat** (offline Charger + Cable + Sink prediction) checked against the attached charger or saved lists.
- **Battery**: charge, discharge and round-trip efficiency of a power bank.
- **Black Box**: a PD trace recorder with trigger-frozen captures that survive a reboot or a crash.
- **USB**: remote control (`tools/k2_remote.py`, `tools/k2sh.py`), a serial shell (CDC-ACM, with HID or WebUSB on), the browser dashboard over WebHID or WebUSB, and a WebHID flasher.

How to use all of it: **[`docs/USER_GUIDE.md`](docs/USER_GUIDE.md)**, with a short Getting started part and a full reference of every page, tool and setting.
`docs/ROADMAP.md` holds what is left to do, `docs/ROADMAP_CHECKS.md` what is built but not yet verified on hardware, `docs/ROADMAP_DONE.md` what is finished.
`docs/dev/HW_TEST_PROCEDURES.md` holds step-by-step hardware test procedures for every protocol and feature, with a results log.

## UI walkthrough

The K2 has a 240x240 screen and four buttons: **BACK**, **MINUS**, **OK** and **PLUS**. A strip along the button edge always shows what each button does on the current page; a blank slot does nothing. The opposite edge carries the page name and live V, A and W.

The Link, Scan protocols, Validate PD Spec, Tools, Charger library and K2 pictures are screenshots from a real K2 with a PD charger on the top plug (an Anker Nano 65W, except Link, which shows a 63 W charger). The other pictures are host renders: the host tests draw the real UI code with stand-in readings (a 100 W PD charger and a live session, a made-up battery round trip). The K2 refuses a screenshot while a timed run is on the wire, so the Running pictures are host renders too. The numbers are examples. The recipe for both kinds ends this section. [`docs/USER_GUIDE.md`](docs/USER_GUIDE.md) describes every page.

### The page ring

Seven stops in one loop: **Home, Link, Numbers, Graph, K2, Log, Tools**. Numbers and Graph each hold two views.

- **PLUS** / **MINUS**: a small box names the next / previous page. Press on to go further; after 0.7 s without a press the page opens. **OK** opens it at once, **BACK** cancels.
- **OK** enters the page; its own rows and actions take the keys, and the page name on the rail turns navy.
- **BACK** steps up one level, then out to the ring; in the ring it goes Home.
- **Long BACK** jumps to the page chosen in K2 > Long Back (Home by default).
- **OK + BACK held 3 s** reboots from any page.
- While a test runs, BACK reads **Stop** and stops it first.

### Home

<table>
<tr>
<td align="center"><img src="docs/img/ui/home.png" width="240" alt="Home: power hero, V and A, three info boxes"></td>
</tr>
<tr>
<td align="center"><sub>Home: W, V, A and three info boxes</sub></td>
</tr>
</table>

- The big number is power, with the flow arrow and a bar against the contract power; volts and amps sit below, each with its contract value and trend.
- Three info boxes (protocol, energy, e-marker by default; K2 > Home boxes) and a bottom block with the trend window, the protocol and CC line, the session time and the diagnosis.
- W turns amber at 90 % of the contract power and red above it; A does the same, except on PPS, where running at the current limit is normal.
- Entered: **PLUS** / **MINUS** change the big number (W, V, A), **OK** cycles the trend window, **long OK** resets energy and peaks.

### Numbers and Graph

<table>
<tr>
<td align="center"><img src="docs/img/ui/lines.png" width="240" alt="Numbers, Lines view: D+, D-, CC1, CC2"></td>
<td align="center"><img src="docs/img/ui/numbers.png" width="240" alt="Numbers, Readings view: every reading in a grid"></td>
<td align="center"><img src="docs/img/ui/graphs.png" width="240" alt="Graph, Trends view: power, volts, amps, energy"></td>
</tr>
<tr>
<td align="center"><sub>Numbers, Lines: signal levels, Rp, PD</sub></td>
<td align="center"><sub>Numbers, Readings: every reading</sub></td>
<td align="center"><sub>Graph, Trends</sub></td>
</tr>
</table>

- Entered, **PLUS** shows the page's second view and **MINUS** the first; the strip names the other view.
- **Readings** (Numbers) lists energy, charge, time, temperature, resistance, contract, cable rating and flow.
- **Lines** (Numbers) draws D+, D-, CC1 and CC2, with the PD revision, the Rp current and the D+/D- signature.
- **Trends** (Graph) plots power, VBUS, IBUS and energy; **OK** (Zoom) changes the time span.
- **Ripple** (Graph) is a scope for the VBUS ripple up to about 500 kHz; **OK** opens its settings, a long **OK** holds the picture.

### Link

<table>
<tr>
<td align="center"><img src="docs/img/ui/link.png" width="240" alt="Link: Charger, Cable and Sink slices and the Contract box"></td>
</tr>
<tr>
<td align="center"><sub>Link: charger, cable, sink, contract</sub></td>
</tr>
</table>

- Three slices: **Charger** (best offer, PD revision, every PDO), **Cable** (e-marker rating, vendor, type) and **Sink** (what the device asked for against what was offered).
- Entered, PLUS / MINUS pick a slice and **OK** opens its actions. Charger and Cable start with **Reset & re-read**; Charger adds Spec & offers, Scan protocols, Validate PD Spec, Library and Log; Cable adds Read e-marker, Save cable, Library and Spoof as...; Sink offers Ask device, Sink details, Save as twin and Library.
- A **Contract** box pinned to the bottom shows the negotiated contract (`PD 5V 3A`) against the measured volts and amps, with the negotiated and actual watts.
- After a detach the slices stay readable in grey with a **LAST** pill until the next attach.
- An inline K2 (between a charger and a device) never transmits on its own: offers and the contract are read from the wire.
- Vendor modes show by name; raw ids (PDO positions, SVID hex, VDOs) are in the shell (`k2_remote.py identity`, `emarker`) and on the dashboard.

### Tools

<table>
<tr>
<td align="center"><img src="docs/img/ui/tools.png" width="240" alt="Tools: PD and other tools"></td>
</tr>
<tr>
<td align="center"><sub>Tools: the default image</sub></td>
</tr>
</table>

| Row | What it does |
| :--- | :--- |
| **PD** | |
| Trigger | asks the charger for a fixed PDO or a PPS / AVS voltage, or for a QC, AFC, FCP/SCP or VOOC level on D+/D- (**Scan** finds what it speaks) |
| Validate PD Spec | no-load checks of a PD charger against the specification limits, with the PPS and AVS sweeps |
| **Other** | |
| Charger library | saved Scan protocols and Validate PD Spec results, one card per charger and offer list, shareable as a QR code |
| Cable library | saved e-marker identities: facts, Compat checks, delete, shareable as a QR code |
| Sink library | saved devices: what each would get from the charger attached now, plus Compat checks |
| Battery | charge, discharge and round-trip efficiency of a power bank |
| Spoof | presents a built-in or saved e-marker identity to the charger |

A row the current setup blocks is grey with a short reason (for example `load`: unplug the load first). PD Limit (`K2_PDLIMIT=1`), PD Stress (`K2_PDSTRESS=1`) and Loop probe (`K2_LOOPPROBE=1`, see `docs/features/LOOP_PROBE.md`) are build options and not in the default image. The Black Box captures are read on the web dashboard (see Log and K2).

### Scan protocols

Start it from **Link > Charger > Scan protocols**, with **nothing on the output** or on the other port. It opens on Review with your last picks filled in, steps through what the charger offers and grades each level. Validate PD Spec is a separate test; neither starts the other.

<table>
<tr>
<td align="center"><img src="docs/img/ui/ct-review.png" width="240" alt="Scan protocols opens on Review, on START"></td>
<td align="center"><img src="docs/img/ui/ct-tests.png" width="240" alt="The Tests list behind Review's Tests row"></td>
<td align="center"><img src="docs/img/ui/ct-confirm.png" width="240" alt="START armed: START?"></td>
</tr>
<tr>
<td align="center"><sub>Review: the plan and START</sub></td>
<td align="center"><sub>Tests: pick a preset</sub></td>
<td align="center"><sub>OK again within 5 s</sub></td>
</tr>
</table>

- **Review** shows the plan. The first **OK** arms START (orange, a 5 s bar), the second starts the run. Its rows Tests, Depth and Spoof open the picks, and **Last result** opens the last run, from memory or from its saved card.
- **Tests** picks a preset (All tests, PD only, Legacy only, Vendor modes, Custom...).
- **Depth** opens Scan setup, where Test level is: **Light** lists what the charger advertises and keeps VBUS at 5 V, **Medium** tests every level, **Deep** adds the QC3, UFCS and SCP sweeps. The PPS and AVS sweeps belong to Validate PD Spec.
- **Spoof** picks the cable identity presented to the charger (default: the built-in EPR 5 A cable).

<table>
<tr>
<td align="center"><img src="docs/img/ui/ct-running.png" width="240" alt="Scan protocols running"></td>
<td align="center"><img src="docs/img/ui/ct-results.png" width="240" alt="Scan protocols results"></td>
<td align="center"><img src="docs/img/ui/ct-steps.png" width="240" alt="Steps list"></td>
</tr>
<tr>
<td align="center"><sub>Running: the volts ladder</sub></td>
<td align="center"><sub>Results: one cell per level</sub></td>
<td align="center"><sub>Steps of one unit</sub></td>
</tr>
</table>

- **Running** shows the step count, pass/fail/skip counters and the clock, a volts ladder with the pass window and the VBUS needle, the requested and measured volts, and the unit's cells.
- **Results** counts pass, fail and skip; green passed, red failed, struck out skipped. **OK** opens the focused unit's steps, **long OK** shows a QR code that opens the full result on a phone. The result is saved to Charger library.
- **Steps** lists each step with the volts it measured; **OK** shows a toast with the reading against its pass window (`9.04V in 8.55-9.45V`) or why the step did not run.
- A level that holds its voltage but folds back on a step up is a **caution**: the step stays a pass, its cell turns amber and its toast names the fold.
- OPPO, OnePlus and vivo chargers (read from the PD vendor ID before START) get the VOOC tests; others skip them.

<table>
<tr>
<td align="center"><img src="docs/img/ui/ct-toast.png" width="240" alt="Step toast over the Steps list"></td>
<td align="center"><img src="docs/img/ui/ct-light.png" width="240" alt="Light results"></td>
<td align="center"><img src="docs/img/ui/sweep-running.png" width="240" alt="Deep run: SCP sweep"></td>
</tr>
<tr>
<td align="center"><sub>OK on a step: reading and window</sub></td>
<td align="center"><sub>Light: listed, not measured</sub></td>
<td align="center"><sub>Deep: an SCP sweep</sub></td>
</tr>
</table>

### Validate PD Spec

<table>
<tr>
<td align="center"><img src="docs/img/ui/pdspec-review.png" width="240" alt="Validate PD Spec review with the Unlocks row"></td>
<td align="center"><img src="docs/img/ui/pdspec-running.png" width="240" alt="Validate PD Spec running a PPS sweep"></td>
</tr>
<tr>
<td align="center"><sub>Review: START and Unlocks</sub></td>
<td align="center"><sub>Running: a PPS sweep</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/ui/pdspec-results.png" width="240" alt="Validate PD Spec results"></td>
<td align="center"><img src="docs/img/ui/pdspec-lists.png" width="240" alt="Validate PD Spec Lists page"></td>
</tr>
<tr>
<td align="center"><sub>Results: one verdict per check</sub></td>
<td align="center"><sub>Lists: one row per run</sub></td>
</tr>
</table>

Start it from **Tools > Validate PD Spec** or **Link > Charger > Validate PD Spec**, with **nothing on the output**. It runs a no-load pass of spec checks over the attached PD charger and judges it against the PD specification limits: offer order, PDP rules, timing of Accept and PS_RDY, VBUS transitions, and the PPS and AVS sweeps. The results are grouped under headings, one verdict per check. **OK** shows the check's worst value and, where it fits, its limit (or why it was skipped) as a toast. The test asks only for levels the charger advertises.

- **Unlocks** (Review, **OK** toggles) repeats the run with the plain cable, the EPR spoof and the Xiaomi 6 A cable, to see what the charger hands out on each.
- A START that made several runs (an unlock pass, or a charger that changes its list) ends on **Lists**, one row per run. A START with one run ends on Results.
- The run adds its results to the charger's card in Charger library. Scan protocols has no PD Spec step. Details: `docs/features/PD_SPEC_CHECK.md`.

### Charger library

<table>
<tr>
<td align="center"><img src="docs/img/ui/results-card.png" width="240" alt="Charger library card"></td>
</tr>
<tr>
<td align="center"><sub>A card: per-protocol results (this Anker reports Xiaomi's vendor ID)</sub></td>
</tr>
</table>

One card per charger and offer list (a charger whose list changes with the cable gets a card for each), titled by its name, else vendor and power (`ANKER 100W N3`): the PD, PPS, AVS and legacy results of its last scan, a NOTES section and the PD SPEC section. **OK** on a row shows its value as a toast; the full sentences and the notes text are in the web report. **Long OK** shares a card as a QR code.

### Battery

<table>
<tr>
<td align="center"><img src="docs/img/ui/place-battery.png" width="240" alt="Battery: no run yet"></td>
<td align="center"><img src="docs/img/ui/place-battery-charging.png" width="240" alt="Battery: charging"></td>
<td align="center"><img src="docs/img/ui/place-battery-done.png" width="240" alt="Battery: done"></td>
</tr>
<tr>
<td align="center"><sub>No run: pick a mode</sub></td>
<td align="center"><sub>Charging: Wh in so far</sub></td>
<td align="center"><sub>Done: the efficiency</sub></td>
</tr>
</table>

- Records what flows into and out of a power bank, in the background while other pages are in use.
- **Start charge**, **Start discharge**, or **Start round trip** (charge, wait, discharge; reports Wh out / Wh in).
- **Wiring**: **Same port** (the bank stays on the output and feeds a load on the input) or **Moved** (the bank moves to the input).
- A phase ends when the current stays under **End below** (50 mA) for **End after** (60 s), or by hand. The newest three runs are kept and shareable as QR. Remote: `tools/k2_remote.py battery`; rules in [`docs/features/BATTERY_RECORDER.md`](docs/features/BATTERY_RECORDER.md).

### Log and K2

<table>
<tr>
<td align="center"><img src="docs/img/ui/log.png" width="240" alt="Log: PD diagnosis"></td>
<td align="center"><img src="docs/img/ui/settings.png" width="240" alt="K2: version and settings"></td>
<td align="center"><img src="docs/img/ui/usblink.png" width="240" alt="K2 page: the USB rows"></td>
</tr>
<tr>
<td align="center"><sub>Log: PD diagnosis</sub></td>
<td align="center"><sub>K2: version and settings</sub></td>
<td align="center"><sub>K2: the USB rows</sub></td>
</tr>
</table>

- **Log** shows the PD diagnosis of the session (resets, refusals, data lanes). The Black Box captures are read on the web dashboard or with `k2_remote.py blackbox`.
- **K2** shows the firmware version, uptime and USB mode, then the settings: Scan setup (Test level, Sweep step and Huawei/Samsung, which shows the FCP, SCP and AFC tests), Autorotate, Rotate buttons, Smoothing, Wake port, Long Back, Display (brightness, dim and screen-off times) and Home boxes, then USB (HID and WebUSB; a change applies after a replug), the QR codes (Boot info, Share log), Memory, Scrub storage and System.

### Regenerating the pictures

Two kinds of picture, both 480x480 (scale 2) and reduced to 128 colours (`Image.quantize(128, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)` in PIL).

**K2 screenshots.** Set K2 > Autorotate to Manual 270 (button strip at the bottom), put a PD charger on the top plug with nothing on the other port, and run `python3 tools/k2_remote.py --k2 <id> screenshot --scale 2 <file>`. Wake a cold charger first (`pd attach`). The K2 refuses a screenshot while a timed run is on the wire, so take the Results, Steps and Lists pictures after the run ends. Restore Autorotate when done.

| Picture in `docs/img/ui` | Screen |
| :--- | :--- |
| `link` | Link, after `pd attach` so the Contract box shows a live contract |
| `tools` | Tools |
| `settings` | K2, entered |
| `ct-tests`, `ct-review` | Link > Charger > Scan protocols: Tests, then Spoof cable, then Review (All tests, Medium) |
| `ct-confirm` | Review, first OK on START |
| `ct-results`, `ct-steps`, `ct-toast` | Results of a Medium run, OK on the PD unit, OK on a step |
| `ct-light` | Results of a Light run |
| `pdspec-review` | Validate PD Spec, cursor on Unlocks |
| `pdspec-results` | Results of a run, cursor on a check |
| `pdspec-lists` | Lists after a START with Unlocks On |
| `results-card` | Charger library, a card |

**Host renders.** The host tests draw each page to a 240x240 buffer. With `K2_DUMP=<dir>` set, the UI test programs write the frames, and `tools/panel2png.py <dir> <out> --scale 2` turns them into PNG files. No firmware build or K2 is needed:

```bash
make host-build/test_ui_mockup host-build/test_ui_charger_test host-build/test_ui_pdspec_tool host-build/test_ui_cards \
     host-build/test_ui_pages host-build/test_ui_connection_page host-build/test_ui_capture
mkdir -p host-build/shots host-build/png
for t in capture mockup charger_test pdspec_tool cards pages connection_page; do K2_DUMP=host-build/shots ./host-build/test_ui_$t; done
python3 tools/panel2png.py host-build/shots host-build/png --scale 2
```

Each picture is one frame of `host-build/png` (the dump name without `k2_` and `.panel`):

| Picture in `docs/img/ui` | Frame | Driver |
| :--- | :--- | :--- |
| `home`, `lines`, `numbers`, `graphs`, `log` | `mock_ring00_home`, `mock_ring01_numbers_view2`, `mock_ring01_numbers`, `mock_ring02_graph`, `mock_ring05_log` | `test_ui_mockup` |
| `place-battery`, `place-battery-charging`, `place-battery-done` | `mock_readme_place_battery`, `_charging`, `_done` | `test_ui_mockup` |
| `usblink` | `mock_usblink` | `test_ui_mockup` |
| `ct-running` | `readme_ct_running` | `test_ui_charger_test` |
| `sweep-running` | `running_sweep_scp_rot3` | `test_ui_charger_test` |
| `pdspec-running` | `pdspec_running_pps_r3` | `test_ui_pdspec_tool` |

The user guide's pictures in `docs/guide/img` come from the same run:

| Picture in `docs/guide/img` | Frame | Driver |
| :--- | :--- | :--- |
| `autorotate`, `link-actions` | `mock_autorotate`, `mock_ring03_link_act` | `test_ui_mockup` |
| `black-box`, `black-box-timeline`, `diag`, `pd-limit`, `saved-cables`, `saved-cable-detail` | `ui_bbox_live_only_r0`, `ui_bbox_timeline_r0`, `ui_sysstate_r0`, `limit_overview_r0`, `ui_saved_cables_first_r0`, `ui_saved_cable_page_r0` | `test_ui_pages` |
| `cable-sheet` | `cable_full_00` | `test_ui_connection_page` |
| `charger-results` | `cards_list` | `test_ui_cards` |
| `spoof` | `spoof_armed_unfocused` | `test_ui_capture` |
| `fast-charge`, `pd-request` | K2 screenshots (`k2_remote.py screenshot --scale 2`) | |

`test_ui_capture` runs first, because its `cards_list` frame has the same name as the guide's frame, which `test_ui_cards` then writes. The host tests build every opt-in tool, so a picture can show a row the default image lacks (PD Stress in `link-actions`, Network in `usblink`).

What the host pictures cannot show: LCD timing and SPI glitches, real readings, a real voltage fold and QR codes that scan.

## Hardware

- **MCU**: AT32F403AVGT7 (Cortex-M4F, 240 MHz from the 8 MHz crystal, 1 MB flash, 96 KB SRAM mapped by default).
- **Display**: ST7789V 240x240 on SPI3 (PA15 CS, PB3 SCK, PB4 DC, PB5 MOSI, PB6 RESET, PB7 backlight as plain GPIO).
- **Buttons**: PB14 BACK, PA14 MINUS, PA9 OK, PA13 PLUS. The pin map is `include/k2/drivers/pins.hpp`.
- **Buses**: FUSB302 on PB10/PB11, power monitor (INA226 on this unit) on PB8/PB9, both bit-banged I2C.
- **Debugging**: no debugger (SWJ is off, its pins are buttons and LCD lines). The channels are USB log lines (`[TAG] ...`), the Black Box and the screen.
- **Flash**: `0x08000000..0x08003800` is the bootloader and is never written. The app is linked at `0x08003800`; the layout rules and the writable regions are in `docs/architecture/STORAGE.md` (code: `include/k2/drivers/flash_map.hpp`).

---

## Download / flash

- **From the browser** (Chrome or Edge, WebHID): open <https://yarost12.github.io/open-k2-firmware/>, press **Connect**, pick the K2, then press **Flash release vX.Y**. The page offers the newest tagged release only. It downloads the image from the site itself and checks its SHA-256 before flashing. To enter the bootloader without the button, leave USB Link on (the default HID+WebUSB works). Otherwise hold **MINUS** while plugging in; see "Flashing" below.
- **A release asset**: every release on the [Releases page](https://github.com/YaroST12/open-k2-firmware/releases) carries `open_k2.k2` (the container to flash), `open_k2.bin`, `open_k2.elf` and `SHA256SUMS`. Flash the `.k2` with the page above (file picker) or `python3 tools/k2_flasher.py flash open_k2.k2 --auto-dfu`.
- **CI builds** of `main` and of pull requests are workflow artifacts (Actions > ci), not releases; the flasher page never offers them.

Cut a release (maintainers): `git tag vX.Y && git push origin vX.Y`. `release.yml` then:

- builds the image with the image checks of `tools/gate.py --ci` and checks the Xiaomi key table (secrets `XIAOMI_KEYS_PRIV` and `XIAOMI_VECTORS_PRIV`, both required);
- derives the version string from the tag with `tools/fw_version.py` (`vX.Y` gives `X.Y.0-0-<hash>`, `vX.Y.Z` gives `X.Y.Z-0-<hash>`; builds after the tag read `X.Y.0-<commits since>-<hash>`; major and minor run 0 to 15 because the container stores them in one byte);
- creates the GitHub Release with the assets and notes;
- redeploys the Pages site so the flasher follows.

One-time repo setup: Settings > Pages > Source: GitHub Actions.

## Build

The host has no ARM toolchain; everything builds in the `open-k2-builder` Docker image.

```bash
make docker-image     # once
make docker-build     # build/open_k2.elf, .bin, .k2 (the container to flash)
make test             # host unit tests (C++, Python, node)
make gate-quick       # build with -Werror, invariants, map check, command ids, all tests, size
make gate             # the same with the wide sweeps, sanitizers and variant images
```

Run `make gate-quick` locally once per batch of finished work, before a push, and `make gate` about once per version bump ([docs/dev/TESTING.md](docs/dev/TESTING.md)). CI builds the image and runs `tools/gate.py --ci` only, the checks that read the ELF and map. A normal `make docker-build` is quick.

**`third_party/` must be populated.** TinyUSB and lwIP are git submodules (`third_party/tinyusb`, `third_party/lwip`). A fresh clone or a new git worktree has them empty, and the build then fails. Run `git submodule update --init third_party/tinyusb third_party/lwip`, or copy them from a populated checkout into a new worktree: `cp -a /path/to/open-k2-firmware/third_party/{tinyusb,lwip} third_party/`.

All firmware is C++23 under `src/` and `include/` (only TinyUSB and lwIP are C). One image holds every USB mode except the network one. The default build compiles out the web interface (lwIP, CDC-NCM, HTTP dashboard) to free RAM and flash; `make docker-build K2_NET=1` brings it back (see "USB modes").
Build identity stamps are non-intermediate, so a changed git hash recompiles the version object even when the host-test object cache uses `.SECONDARY`.

### Code navigation (clangd, IDEs)

Every build writes `compile_commands.json` at the repo root (gitignored): each compile recipe records its exact command in `<object>.cmd`, and `tools/compdb.py` merges them (`make docker-build` for `build/`, `make test` for the host tests in `host-build/`, `make compdb` to merge what exists). Firmware entries use the ARM compiler, files only the tests build (`tests/*.cpp`) use the host `g++`; a file built by both is listed once, as firmware. `build-net/` and other `BUILD_DIR`s never touch the file, and an unchanged build leaves it untouched (no reindex).

The ARM compiler is not on the host. The first `make docker-build` therefore also copies its system headers (newlib, libstdc++, 24 MB) out of the image into `.cache/arm-none-eabi/`, and `compdb.py` adds them to the firmware entries. `make nav-headers` redoes the copy after a toolchain image change. The committed `.clangd` drops the GCC-only flags that clangd does not know. Open the repo with clangd from the repo root. `clangd --check=src/ui/ui_home.cpp` is the quick test: its "errors" count includes harmless "tweak: ... FAIL" probes, and real parse errors are the lines without `tweak:`. A user-level `~/.config/clangd/config.yaml` that removes `-m*`/`-f*` flags makes clangd parse the firmware as armv4t instead of Thumb-2. Drop that rule for exact parsing.

## USB link modes

**USB Link defaults to HID+WebUSB.** A fresh K2 enumerates on the HID port with HID and WebUSB on; you can turn it off or pick another mode in K2 > USB. The choices apply after a replug and persist in flash:

| Mode | What the host sees |
| :--- | :--- |
| Off | nothing; the remote, the log and the smoke test have no channel |
| HID | the logger and remote channel (VID 0x0716 / PID 0x5060), used by `k2_remote.py`, `pd_trace.py`, WebHID |
| WebUSB, HID + WebUSB (default) | the vendor interface carrying the remote protocol, for the browser dashboard (the only way on Android) and `k2_remote.py`; desktop Chrome offers the dashboard page at plug-in |
| HID + Network (**`K2_NET=1` builds only**) | HID plus a CDC-NCM network link; the K2 serves the dashboard at `http://192.168.7.1/` (the host gets 192.168.7.2 by DHCP; Linux, macOS and Windows 11 need no driver) |

The network mode is not in the default build (`K2_NET=0`: no lwIP, no NCM, no HTTP server, no embedded dashboard; K2 > USB shows only HID and WebUSB, and a stored "network" setting runs as HID). To get it back, build with `make docker-build K2_NET=1` and flash that image. `make gate` also builds that variant in `build-net/`, so it keeps compiling. The WebHID dashboard in `tools/web` works in every build.

The mass-storage drive (`K2 DRIVE`) was removed in 1.4; a stored Drive setting from older firmware runs as HID (WebUSB when that was on too). The `tools/k2_remote.py` commands and `make smoke` need HID or WebUSB on (the default); if you turned USB Link off, turn HID back on in K2 > USB first.

**Orientation:** open Settings > Autorotate, select Auto or
Manual 0/90/180/270 deg with short PLUS/MINUS, then press OK to apply. Auto follows gravity;
Manual stays fixed. Orientation choices last for the current boot.

---

## Flashing

1. Get the K2 into DFU mode: with the app running and USB HID on, `--auto-dfu` does it for you (below). Otherwise hold **MINUS** while plugging in the PC USB cable; this always works, also for a K2 that runs nothing useful.
2. Check the connection (DFU mode only): `python3 tools/k2_flasher.py probe`
3. Flash:
   ```bash
   python3 tools/k2_flasher.py flash build/open_k2.k2              # K2 already in DFU
   python3 tools/k2_flasher.py flash build/open_k2.k2 --auto-dfu   # app running, no button; what `make flash` does
   python3 tools/k2_flasher.py flash build/open_k2.k2 --monitor --timeout 20   # then show the boot log
   python3 tools/k2_remote.py dfu --confirm                         # only enter DFU, flash later
   make smoke                                                       # gate, flash, exercise the device, write build/smoke/<hash>/
   ```
   Every `flash` first makes a full backup into `runs/k2-backup-<UTC time>` (`--backup-dir DIR` to choose,
   `--no-backup` to skip; `make flash FLASH_ARGS=--no-backup` passes it on). `make smoke` flashes with `--no-backup`.

The K2 is a shared device. Run no ad-hoc flash loops, and attend every run that changes VBUS.

### How DFU entry works and how to recover

`DFU_ENTER` (remote command 0x30, confirm payload `DFU!`, also the "Enter DFU..." button of the
WebHID dashboard) makes the app program the "K200" model signature word at 0x08004010 to 0 (a
pure 1 -> 0 bit-clear, no erase, from RAM with interrupts off), verify it and reset. The
bootloader no longer recognises the app and stays in DFU. Flashing erases and rewrites that page,
so the signature comes back with the next firmware.

- The bootloader region 0x08000000-0x080037FF is never written; the write path accepts only the two
  half-words of the marker word, and only the value 0.
- If neither the app nor the bootloader responds, hold **MINUS** while plugging in USB, then flash.
- If the bit-clear fails to force DFU, the app boots again (only one marker word changed) and the flasher reports "the app is still answering". The next try is the commit marker 0x08004400, one constant (`kDfuMarkerAddr` in `include/k2/drivers/flash.hpp`).

---

## Saved data

You read everything the K2 keeps over the remote (HID or WebUSB) or the browser dashboard. The USB drive is gone since 1.4.
In the network mode (a `make docker-build K2_NET=1` image only; K2 > USB > Network, replug) the K2 serves the dashboard itself: open http://192.168.7.1/ (the host gets 192.168.7.2 by DHCP; Linux, macOS and Windows 11 need no driver).

- Live readings and the log: `python3 tools/k2_remote.py state`, `log`
- Saved cables (JSON, see `docs/features/EMARKER_JSON.md`): `python3 tools/k2_remote.py emarker list | save | rename <id> "<name>" | delete <id> --confirm | spoof <id>|builtin:<id|name>|off`
- A charger straight in the top plug sees no cable and offers at most 3 A: `python3 tools/k2_remote.py pd attach --cable epr-50v` shows it a 5 A e-marked cable (`--cable none`, `stop` or a reboot clear it; details in `docs/architecture/REMOTE.md`).
- Charger library: `python3 tools/k2_remote.py cards list | show <id> | export --out cards.json`
- Black Box captures: `python3 tools/pd_trace.py captures`
- The saved log (`store save-log` writes it): `python3 tools/k2_remote.py store read-log --out log.txt`, or SAVED LOG on the dashboard's K2 page

Save the cable the K2 currently reads with `python3 tools/k2_remote.py store save-emarker` (same as `emarker save`) and list with `store list`. The native pages at 0x080E3000/0x080E3800 lie inside the volume, and the firmware never addresses them itself. Only these commands write flash. Details: `docs/architecture/ARCHITECTURE.md`, section "Flash store".

---

## Browser dashboard

`tools/web/k2.html` mirrors the K2's page ring in Chrome or Edge, on desktop and Android: Home, Link (Charger, Cable, Sink), Numbers, Lines, Graph, Ripple, K2, Log, Tools and Settings, plus Battery, PD Limit, Sink library and a web-only **Terminal**. A live strip sits on every page; on a phone a MENU button opens the page list.

The web is the full report; the K2 screen keeps a shorter one and the QR card the shortest. Reports on the web show every
recorded field: per-check measured, pass window and where it happened, every step with its window, offset and raw PDO,
and the curves the K2 stored.

<table>
<tr>
<td align="center"><img src="docs/img/web/results.png" width="420" alt="Dashboard: Charger library"></td>
<td align="center"><img src="docs/img/web/pdspec.png" width="420" alt="Dashboard: PD Spec results"></td>
</tr>
<tr>
<td align="center"><sub>Charger library: grid, groups, ranges, every step</sub></td>
<td align="center"><sub>PD Spec: checks grouped, measured vs window</sub></td>
</tr>
<tr>
<td align="center"><img src="docs/img/web/charger.png" width="420" alt="Dashboard: Link > Charger"></td>
<td align="center"><img src="docs/img/web/home-phone.png" width="210" alt="Dashboard on a phone: Home"></td>
</tr>
<tr>
<td align="center"><sub>Link > Charger: offers, PDP, raw words, caps rules</sub></td>
<td align="center"><sub>Home on a phone</sub></td>
</tr>
</table>

<sub>Rendered against the simulated K2 of the web tests (`tests/support/fakek2.js`), not a real session.</sub>

- **Open it** at <https://yarost12.github.io/open-k2-firmware/k2.html>. With WebUSB on, the K2 announces this page: desktop Chrome offers it when the K2 is plugged in. Locally: `make web` serves `tools/web` on http://localhost:8765/k2.html.
- **Multi-port** (`k2multi.html`, linked from the dashboard): connect two or three K2s, one on each port of a charger, and press **Find the power split**.
  The page drives the K2s and measures how the ports share the power. Then choose what each device wants and see the watts every port gets.
  The outputs go up to 28 V on an EPR charger. **Details** keeps the manual controls.
  The page shows one timeline, the react, renegotiate and dark times of each change, and the watts every port was offered. It exports JSON.
  A charger offers more than 3 A only behind a 5 A cable: the **Cable** choice makes the K2 present one (needs a firmware with a port cable).
- **Connect**: **Connect** uses WebHID (K2 > USB > HID). **Connect via WebUSB** uses the vendor interface (K2 > USB > WebUSB); it is the only way on Android Chrome.
- **Terminal**: the `k2_remote.py` commands (state, pdos, emarker, identity, memory, press, page, stop, ...) with help, Tab completion, history and watch, plus Stop and key buttons for phones.
- **Reports**: Charger library and Validate PD Spec read the K2's cards and draw the same report as the results page (one
  renderer, `tools/web/k2report.js`), plus live charts of the run in progress and the stored curves of failed steps.
- **History**: every report read is saved in the browser (IndexedDB), grouped by charger fingerprint (Tools > Saved results; it opens without a K2). Two PD Spec
  runs of one charger can be compared check by check; a value that moves by more than 5 % of its pass window is marked changed. Nothing is uploaded.
- **Paste**: text copied from the results page on a phone (`2c.` card or `K2B.s.` PD Spec) opens and saves here.
- **Settings** reads and writes the K2's settings over USB. A USB Link mode that would drop the dashboard's own
  connection asks for a confirm first.
- **Link > Charger** adds Reset & re-read (a Hard Reset, then the offers again), the PDP, the raw PDO words and the caps
  rules for R3.2 and R3.3.
- Scan protocols and Validate PD Spec start from Link > Charger, as on the K2. Twins, PD Limit and Battery have
  their pages; PD Stress and Loop probe are not on the web yet and say so.
- **Linux**: WebHID needs a udev rule for the hidraw node (`SUBSYSTEM=="hidraw", ATTRS{idVendor}=="0716", MODE="0666"`), WebUSB one for the USB node (`SUBSYSTEM=="usb", ATTR{idVendor}=="0716", ATTR{idProduct}=="5060", TAG+="uaccess"`). Only one program can hold the K2: close `k2_remote.py` and the flasher first.

Details: `docs/architecture/REMOTE.md`, section "WebHID dashboard".

### WebHID flasher (GitHub Pages)

`webhid-flasher/index.html` is a standalone firmware flasher over WebHID, with no Python and no DFU button dance: pick a `.k2`/`.bin` file and press **Flash firmware**. If the app is running, the page first sends it into the bootloader via `DFU_ENTER` (press **Connect** again once the K2 re-enumerates as `WITRN.K2`). A K2 already in DFU (MINUS held while plugging in) is flashed directly. The flow matches `k2_flasher.py flash`: erase, write, read-back verify, commit marker, reboot. The page refuses any image whose erase span would reach the device-storage area (a flash never erases above 0x080E0000). An image that reaches the littlefs volume (0x080CB000 and up) is flashed with a note, and the K2 formats a new volume at the next boot. A flash that stops half way leaves the commit marker clear, so the K2 stays in the bootloader and the next attempt starts over.

**Backup and restore.**

- The backup is full by default: the whole 1 MB (0x08000000..0x08100000), read twice and compared.
- The box **Back up this K2 first (full backup)** is ticked every time the page loads. With it ticked, **Flash** (file or release) makes the backup first, downloads it, then flashes, in one click. Unticking it shows a warning: the flash erases the firmware that is on the K2 now, and without a backup you cannot bring it back.
- **Back up the K2** makes a backup without flashing (the K2 goes into the bootloader the same way as for a flash).
- The download is one ZIP, `K2_BACKUP_<version>_<UTC time>.zip`, with `K2_RECOVERY_<version>.k2` (the file to keep), `flash.bin`, `app.bin`, `bootloader.bin`, `native_nvram.bin` and `manifest.json`. The page also offers the same files one by one under "Individual files".
- To restore, pick the ZIP (or the `.k2` inside it) as the firmware file, or press **Restore this backup** right after the backup. The recovery image stops before the littlefs volume (0x080CB000), so restoring puts the firmware back and leaves the volume untouched.
- The native data area (0x080E0000, settings and e-marker records) is saved in `native_nvram.bin`. Restoring an Open-K2 backup leaves it as it is. Picking a backup ZIP of the original firmware writes it back (see "Going back to the original firmware").
- `manifest.json` has `backup_kind` (`full`, `app-only` or `partial`) and the SHA-256 of `native_nvram.bin`. If the bootloader refuses reads above 0x080E3000, the backup is marked `partial` and the page says that the device-storage part is missing. The advanced option "application area only" reads 0x08000000..0x080E3000 and says so in the result.
- The Python flasher does the same. `k2_flasher.py backup <folder>` is full and writes the ZIP next to the folder (`--app-only` for the application area only; `--full` is accepted and changes nothing). `k2_flasher.py flash` makes a full backup into `runs/k2-backup-<UTC time>` (or `--backup-dir`) first unless you pass `--no-backup`.

```bash
make webhid   # stages the page with tools/web/k2proto.js under build/webhid/ and serves it on http://localhost:8765/
```

The page is published to GitHub Pages by `.github/workflows/pages.yml` on pushes to `main` and on manual runs, at `https://<owner>.github.io/<repo>/`. One-time setup: Settings → Pages → Source: GitHub Actions. The workflow stages `tools/web/k2proto.js` next to the page, so no file is tracked twice.

`release.yml` starts the workflow on `main` after it creates a release. A deploy from a tag ref does not go live, so a release made by hand in the GitHub UI needs a manual "Run workflow" on `main`.

Pages builds no firmware. It adds the newest release's `open_k2.k2` as `fw/open_k2.k2` plus `fw/latest.json` (`tools/stage_fw.py`, checked against the release's `SHA256SUMS`), and the page's release card reads them. GitHub release assets carry no CORS headers, so the page cannot fetch them from GitHub directly. Without a release there is no `fw/` and the card stays hidden. `make site` stages a local build the same way, labelled `local-<git>`. Protocol code: `webhid-flasher/k2boot.js` (bootloader protocol + `.k2` container, byte-tested against `tools/k2_flasher.py` in `tests/test_k2boot.mjs`).

### Site layout and the results page

The Pages site is the flasher at the root plus everything under `docs/site/`, which the workflow copies over the root
(`cp -r docs/site/. _site/`), so the flasher keeps its address and other pages can sit beside it.

| Path on the site | Source | What |
|---|---|---|
| `/` | `webhid-flasher/` | the WebHID firmware flasher |
| `/fw/` | newest GitHub release | `open_k2.k2` + `latest.json`, staged by the workflow (absent until a release exists) |
| `/r/` | `docs/site/r/` | Scan protocols results: the page a K2 report-card QR code opens |

The K2 shows a report card as a link code (long OK on the Scan protocols Results page or in Tools > Charger library); a phone
camera opens `https://yarost12.github.io/open-k2-firmware/r/#<card>` and the page shows the report in the dashboard's
style (same renderer), with the sweep graphs the QR carries. The card travels after the `#`, so it never reaches the
server; the page is static, loads only its own files and works offline once opened.

- **History**: every opened card is saved in the browser, shared with the dashboard on the same site.
- **Copy text / Share link** hand the card to another device: copy on the phone, paste into **Paste** on the PC (here or
  in the dashboard) to see it on a large screen.

<img src="docs/img/web/r-phone.png" width="210" alt="Results page on a phone"> Format and golden tests: `docs/features/QR_SHARE.md`, `tests/test_cardpage.mjs`. `make site` stages the whole tree under
`build/site/` the way the workflow does.

---

## Recovery

### First contact with a new K2 (do this before flashing anything)

The area 0x080E0000..0x08100000 holds data that was on the unit before this firmware: settings and e-marker
records. This firmware's littlefs volume (0x080CB000..0x080F7800) and debug ring (..0x080FF800) run over it, so
its first boot formats over those pages. Keep a full backup taken before that: it is what puts them back when
you go back to the original firmware.

1. Put the K2 in DFU (hold MINUS while plugging in USB), then `python3 tools/k2_flasher.py probe`.
2. `python3 tools/k2_flasher.py backup /path/outside/the/repo/k2-dump` (full by default; every `flash` also
   backs up first). It reads 0x08000000..0x08100000 twice and compares. Exit 3 means the bootloader refused
   above some address; the readable part is saved and `manifest.json` names `last_readable_address`.
3. If the dump is partial, do not flash this firmware: the native area would be lost. `k2_flasher.py flash`
   refuses this firmware after a partial backup (`--no-backup` overrides); so does the web page.
4. Store the dump outside the repo, then flash and use this firmware normally.

Reads up to 0x08100000 are verified (complete full backups); whether the bootloader writes above 0x080E0000 is
not (see "Going back to the original firmware").

### Going back to the original firmware

1. Pick the full backup made before this firmware's 0x080CB000 layout first ran (the backup that the first
   flash onto it made). `restore-native` refuses a backup whose `flash.bin` already holds this layout's volume.
2. `python3 tools/k2_remote.py factory-wipe --confirm` (below): erases this firmware's volume and debug ring,
   so none of its data stays below 0x080E0000 either, and leaves the K2 in the bootloader.
3. Straight away, without replugging: `python3 tools/k2_flasher.py flash ORIGINAL.k2 --restore-native <backup dir
   or K2_BACKUP_*.zip>` (ORIGINAL.k2: the original firmware, for example the `K2_RECOVERY_*.k2` of a backup taken
   while it ran). After the usual backup it writes 0x080E0000..0x08100000 back, per 2 KB sector and only where
   the flash differs, reads each one back, then flashes the image. It refuses an image of this firmware.
4. If the original firmware is already on the unit: hold MINUS while plugging in, then
   `python3 tools/k2_flasher.py restore-native <backup>` (it reboots when done).

The flash lists any sector the bootloader rejects by page (settings, e-marker slot, e-marker library) and stops, leaving the K2 in the bootloader.

With the web flasher, pick the backup ZIP from step 1 with Choose file and press Flash. After its own backup, the page erases this firmware's file system and writes 0x080E0000..0x08100000 back from the ZIP, per sector as above. Then it flashes the original firmware from the ZIP. It refuses a ZIP made after this layout ran, or one whose files do not match its manifest. An original `.k2` picked on its own flashes only after a confirm, because its stored data stays missing.

### Erase this firmware's data and leave the app

`factory-wipe` removes everything this firmware keeps in flash (the littlefs volume and debug ring,
0x080CB000..0x080FF800) and leaves the K2 in the bootloader, ready for another `.k2` container:

1. Flash this firmware (`make flash`); keep USB Link on (the default HID+WebUSB), so the remote works.
2. `python3 tools/k2_remote.py factory-wipe --confirm`. The K2 unmounts the volume, erases its 105 sectors
   (the bootloader, the info page and the kept top page 0x080FF800 stay untouched), reads every erased one
   back as 0xFF, clears its own backup registers (DR22..DR37) and enters DFU without booting the app
   again. The command prints the sector counts and exits 0. On any erase or verify failure it exits 6, and the
   K2 stays in the app and does not enter DFU. The erase leaves the native pages inside that range blank; put them
   back with `restore-native` (above).
3. While the K2 is in DFU, flash the next container with `python3 tools/k2_flasher.py flash <file.k2>` (no
   `--auto-dfu`). Flash without replugging: the app marker is already cleared, so the K2 stays in
   DFU either way.

## License

Open-K2 Firmware is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public
License for more details.

You should have received a copy of the GNU General Public License along with this program (the file
[`LICENSE`](LICENSE)). If not, see <https://www.gnu.org/licenses/>.

Copyright (C) 2026 Yaraslau Furman. Every first-party source file carries
`SPDX-License-Identifier: GPL-3.0-or-later`. Code under `third_party/` keeps its own licence, listed in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

Not affiliated with WITRN. WITRN is a trademark of its owner.
