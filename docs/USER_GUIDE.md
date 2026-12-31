# Open-K2 user guide

How to use the K2 with this firmware. Part 1 gets you running in a few minutes. Part 2 is the full reference, with one section per page, tool and setting.

Updated 2026-12-13: prose pass.

- [Part 1: Getting started](#part-1-getting-started)
- [Part 2: Reference](#part-2-reference)

Status words used below: **verified** means it was checked on real hardware, **partly verified** means some of it was, **not verified** means it is implemented but untested on a device. The authoritative list is [`ROADMAP_CHECKS.md`](ROADMAP_CHECKS.md) for what is not verified yet and [`ROADMAP_DONE.md`](ROADMAP_DONE.md) for what is.

---

# Part 1: Getting started

## What it is

The K2 is a pocket USB-C power meter and USB Power Delivery (PD) analyzer. It has a 240x240 screen and four buttons. It sits between a charger and a device, or in front of a charger alone. It shows voltage, current, power, what the charger offers, what the cable can carry, and what the lines (CC, D+, D-) are doing.

Open-K2 is a free replacement application for it. It is **passive by default**: the PD chip only listens, so plugging the K2 in leaves the charger and the device as they were. Features that talk to the charger (triggers, the charger test, cable reading, spoofing) run when you start them.

## Install it

You need a Chrome or Edge browser and a USB cable.

1. Open <https://yarost12.github.io/open-k2-firmware/>.
2. Press **Connect** and pick the K2 in the browser dialog.
3. Leave **Back up this K2 first (full backup)** ticked. It is ticked every time the page loads.
4. Press **Flash release vX.Y**. The page makes a full backup and downloads it as `K2_BACKUP_<version>_<UTC time>.zip`. It then checks the image's SHA-256, writes the firmware, verifies it and restarts the K2. Keep the ZIP somewhere safe. It restores the K2 to its previous state.

If the K2 is running the app when you press Flash, the page sends it into the bootloader. Press **Connect** again when it reappears as `WITRN.K2`, then press Flash again. The backup runs at that point.

If you untick the box, the page warns you that the flash erases the current firmware, and without a backup you cannot restore it.

If the K2 is not recognised (it runs nothing useful, or you turned USB Link off), hold **MINUS** while you plug in the USB cable. This puts it in the bootloader, ready to flash.

Other ways: pick a `.k2` file with the page's file picker, or use the Python flasher: `python3 tools/k2_flasher.py flash open_k2.k2 --auto-dfu` (it also makes the full backup first, into `runs/k2-backup-<UTC time>`; `--backup-dir <folder>` chooses the place, `--no-backup` skips it). Details: [Backup, restore and recovery](#backup-restore-and-recovery).

## USB link

USB Link is **HID+WebUSB** on a fresh K2, so the remote control and the browser tools work after the first flash. You can turn it off, or pick another mode, on the K2 page:

1. On the K2 press PLUS until the box in the middle says **K2** (4 times from Home), then OK. This opens the K2 page.
2. Go down to **USB**, select **HID** or **WebUSB**, press OK to toggle.
3. Unplug and replug the K2 (the left port, C-to-A or C-to-C).

## The four buttons

The strip along the button edge **always shows what each button does right now**. A blank slot does nothing. The opposite edge shows the page name and live V, A and W.

| Button | In the ring | On an entered page |
| :--- | :--- | :--- |
| **BACK** | Home | up one level, then out to the ring; reads **Stop** while a test runs |
| **MINUS** | previous page | up / previous / decrease |
| **OK** | enter the page | the focused row's action |
| **PLUS** | next page | down / next / increase |

- **Long BACK** (0.5 s): in the ring, jump to the page chosen in Settings > Long Back (Home by default); on an entered page, back to the ring on the same page.
- **Long OK**: a second action where the strip shows one (Share, Reset, Delete...).
- **OK and BACK held together for 3 s** reboot the K2 from any page. A card ("Reboot in N", "release to cancel") appears after 1 s. Release either button to cancel.
- **MINUS and PLUS held together** rotate the screen through the four orientations (remembered across boots).
- BACK held for 5 s stops a running charger test.

## Navigation map

Seven pages in one ring; Numbers and Graph hold two views each. PLUS / MINUS walk it (wrapping round), OK enters a page, BACK leaves it.

A press on PLUS or MINUS does not switch the page at once. A small box names the page you are about to open, with its neighbours. Press again to go on, press OK to open and enter it, press BACK to stay. With no press for 0.7 s the page opens. When a running test keeps a page closed, the box says why.

```
Home > Link > Numbers > Graph > K2 > Log > Tools > (Home)

 Home ......... W, V, A, three info boxes; entered: hero W/V/A, trend window, reset energy
 Link ......... Charger, Cable and Sink slices; OK on a slice opens its page, the actions over all it knows:
   Charger        Reset & re-read, [Ask for 5A/EPR offers]
   Cable          Read e-marker, Save cable
   Sink           [Reset & re-read], Ask device, Save as twin
 Numbers ...... every reading in a grid; entered, PLUS shows Lines: D+, D-, CC1, CC2 levels, Rp, PD revision
 Graph ........ power, VBUS, IBUS, energy trends; entered: Zoom, and PLUS shows Ripple, the VBUS ripple scope
 K2 ........... version, serial, uptime, USB mode and the settings
 Log .......... the PD diagnosis
 Tools ........ Charger (Scan protocols, Trigger, [PD Limit], Validate PD Spec, [PD Stress])
                Other (Battery, Spoof,
                       Charger library, Sink library, [Loop probe])
```

![Home](img/ui/home.png) ![Link](img/ui/link.png) ![Tools](img/ui/tools.png)

## Common tasks

### Read volts, amps and watts

1. Plug the charger into one port and the device into the other (the K2 sits inline).
2. Look at **Home**: power (W) is the big number at the top; volts and amps are the two cells below it. Enter Home (OK) and PLUS / MINUS make V or A the big number instead (remembered across boots).
3. On entered Home, OK changes the trend window (10 s, 60 s, 10 min) and long OK resets the energy counter and the peaks. For every reading at once, go to **Numbers** (PLUS twice from Home).

### See what a charger offers over PD

1. Plug the charger in.
2. Go to **Link** (PLUS once from Home). The Charger slice shows the best offer, the PD revision and the offers. Opening it sends nothing. Inline, the K2 reads the offers from the wire, and before any read it says so.
3. Enter Link, select Charger and press OK: the full list of offers is there, the one in use marked. PLUS goes on to the identity and the charger's answers. **Reset & re-read** asks the charger again.

### Run the charger test and share the result

1. Plug the charger in with **no load** and nothing on the other port. Go to **Tools** and choose **Scan protocols**.
2. Pick the depth and a preset (for example **PD only**), then a cable identity, then the Review step.
3. Press OK on START, then OK again within 5 seconds. Wait while the K2 steps through voltages and holds each briefly.
4. On Results, long OK shows a QR code. A phone camera opens a results page with badges for what the charger achieved. The result is kept in **Tools > Charger library**.

### Read a cable's e-marker

1. Plug the cable into the bottom port alone, or with its other end in a charger. No phone or laptop on the other port.
2. Go to **Link**, enter it, select **Cable**, press OK and choose **Read e-marker**. When the read ends, the chip details stand under the actions. The record stays through sleep and unplug until the K2 reads a different cable identity. With a device inline the K2 never transmits. The cable read only listens and uses no VCONN.
   - Cable alone and no answer: the K2 keeps asking ("Reading. Wiggle cable") until it reads or you press BACK. A chip that stays silent ("Chip, no answer": "Wiggle, or use a charger") often answers on a charger. Silent beside a charger that waits on the cable unpowered: **Reset & re-read** on the Charger page wakes the charger, which asks the cable when it attaches.
   - On a charger and no answer: the K2 cycles the line so the charger asks the cable itself. A K2 powered only by the charger asks first (REBOOT CHARGER). A read that only listens and hears nothing, and the Cable tab with a device inline, say "Replug charger to read": the charger asks the cable when it is plugged in.
3. **Save cable** keeps it. Saved cables are listed in **Tools > Cable library** and exported as JSON with `k2_remote.py emarker`.

### Ask a charger for a voltage

1. Plug a PD charger in. Leave the output **empty**.
2. **Tools > PD Trigger**: pick the offer, the voltage and the current, then press OK on Send. Anything above 5 V needs a confirm.
3. BACK ends it and returns the charger to 5 V.
For QC, AFC, FCP, SCP and VOOC chargers use **Tools > FC Trigger** (start with **SCAN**).

### Check the system

1. Enter the **K2** page and go down to **System**: the link, PD chip, power meter, uptime and model, with the detected hardware revision (for example `HW Q6.03`).
2. **Share log**, under QR codes on the same page, shows the log as a QR code. The **Log** page holds the PD diagnosis.

## Safety in one place

- Check your unit's voltage rating. The K2 comes as a **36 V** or a **48 V** model, and this firmware is tested on the 36 V one. Never trigger above your model's limit.
- Only these features can put more than 5 V on the port: **FC Trigger**, **PD Trigger**, the **Charger test**, **PD Spec** and **Sink library** (Prove live). All of them expect **no load** on the output.
- Every trigger above 5 V asks for a confirmation (two OK presses within a few seconds) and returns to 5 V when you leave.
- **Spoof** and **Read e-marker** use the CC line and VCONN. Do not run them with a phone or laptop on the other port.
- Quick Charge at 20 V fails as expected, because the K2 limits QC2 and QC3 to 12 V in normal use. This is not a fault.
- Only these actions write flash: Save cable, Delete, Settings that are "remembered", Charger library, Battery runs and Sink library. See [Where things are stored](#where-things-are-stored).

---

# Part 2: Reference

## Contents

- [Controls in detail](#controls-in-detail)
- [The ring pages](#the-ring-pages): [Home](#home), [Graphs](#graphs), [Numbers](#numbers), [Lines](#lines), [Ripple](#ripple), [Link](#link), [Tools](#tools), [Charger test](#charger-test), [Settings](#settings)
- [Tools reference](#tools-reference): [FC Trigger](#fc-trigger), [PD Trigger](#pd-trigger), [PD Limit](#pd-limit), [Spoof](#spoof), [Link slices in detail](#link-slices-in-detail), [Cable library](#cable-library), [Black Box](#black-box) (web and tools only), [Charger library](#charger-library), [Device twins](#device-twins), [Compat](#compat), [PD Stress](#pd-stress), [PD Spec](#pd-spec), [Diag](#diag)
- [Battery recorder](#battery-recorder)
- [Share (QR)](#share-qr)
- [Settings](#settings-reference): [USB Link](#usb-link), [Autorotate](#autorotate), [Other settings](#other-settings)
- [USB link modes](#usb-link-modes)
- [Remote control and dashboards](#remote-control-and-dashboards)
- [Backup, restore and recovery](#backup-restore-and-recovery)
- [Erase this firmware's data](#erase-this-firmwares-data)
- [Where things are stored](#where-things-are-stored)
- [Troubleshooting](#troubleshooting)
- [Glossary](#glossary)

## Controls in detail

A press is **short** (acts on release), **long** (fires at 0.5 s while still held) or **hold** (5 s).

- **Ring view** (a page is shown, its name in grey on the rail): short PLUS / MINUS show the next / previous page, wrapping round. Short OK enters the page. Short BACK goes Home. Long BACK jumps to the page set in Settings > Long Back (Home by default). A page that is not entered has no focused row.
- **Entered** (the page name on a navy cell): the page takes the keys. PLUS / MINUS scroll or step its rows (on Link, the Charger, Cable and Sink slices), and OK runs the focused row. Short BACK steps up one level (out of a detail, a tool, a menu) and, at the top, leaves to the ring on the same page. Long BACK also returns to the ring on the same page.
- **Tools** opened from Link or Tools return there on BACK.
- **OK + BACK held together (3 s)** reboots the K2 from any page. After 1 s a counting card ("Reboot in N", "release to cancel") appears. Release either button before it reaches zero to cancel. While both are held, each button's own action is off until its next press.
- **A BACK hold (5 s)** stops a running charger test. While any test runs, BACK reads **Stop** in red and stops the test first. A second BACK leaves.
- **MINUS and PLUS held together** cycle the screen orientation (remembered across boots).
- **Label strip**: lists read Up and Dn, value pages read - and +, and OK reads one verb. A blank slot means the button has no action there.

Colours mean the same everywhere: green is good or ready, amber is caution, red is fault or failed, and grey is not applicable or stale.

## The ring pages

The K2 starts on **Home** in the ring view. Home, Lines, Numbers, Graph and Ripple are live meter pages and leave the charger and device as they are.

### Home

![Home](img/ui/home.png)

The live meter. The K2 boots into it.

- **One big number** at the top: power (W) by default.
  - `Max/Peak` (the contract maximum and the session peak) sits at the top right, with the flow arrow.
  - A **limit bar** shows a tick at 90 % of the contract.
  - On entered Home, PLUS / MINUS make V or A the big number instead.
- **V and A** below: each with the maximum of the offer in use and its peak (`20V/20.04V`, `5A/1.83A`) and a trend.
- **Three info boxes**: by default PD CHG/SNK (the charger's offer in use, `5-11V 5A`, over what the sink asks), ENERGY (Wh and Ah) and E-MARKER (the cable rating and USB speed). Settings > Home boxes picks each from PD CHG/SNK, ENERGY, DROP, E-MARKER, CC1/2, D+/D-, BATT and LOAD R. A box whose reading starts to move shows a small cyan dot for 5 s.
- **Alarms**: power turns amber from 90 % of the contract ("93% OF 100W") and red above it ("OVER 100W LIMIT"). The
  current does the same against the contract current, except on PPS, where the charger runs at its current limit by design.
  Volts have no alarm.
- Two info rows at the bottom: the trend window, the protocol and CC line and the elapsed time; then the PD diagnosis.
- **NO VBUS** pill (top right) when the port has no voltage. A dim word at the bottom right gives the K2's role: `inline`
  while it is passive, `sink` while it draws power itself.

| Button | In the ring | Entered |
| :--- | :--- | :--- |
| OK | enter Home | cycle the trend window: 10 s, 60 s, 10 min (all three traces) |
| long OK | | reset the energy counter, the peaks, the sag and the cards |
| PLUS / MINUS | next / previous page | change the big number: W, V, A (remembered across boots) |
| BACK | | back to the ring |

Readings are filtered by the **Smoothing** setting; see [Other settings](#other-settings).

### Graphs

![Graphs](img/ui/graphs.png)

Four stacked live graphs over the same time window: **POWER** (W), **VBUS** (V), **IBUS** (A) and **ENERGY** (Wh), each with its current value and, where the contract gives one, its ceiling after a slash. An info line under them names the protocol.

Entered, **OK** (Zoom) cycles the trend window 10 s, 60 s, 10 min (the same window Home uses); BACK returns to the ring.

### Numbers

![Numbers](img/ui/numbers.png)

Everything at once, with no actions of its own. The three live values (V, A and W) sit at the top in large type, each with a colour key. Under them is a two-column, eight-row receipt:

| Row | Left | Right |
| :--- | :--- | :--- |
| 1 | Energy (Wh) | PDO in use (the contract) |
| 2 | Charge (Ah) | Cable rating |
| 3 | Time | Max (the contract's maximum W) |
| 4 | Temp (MCU) | D+ level |
| 5 | R | D- level |
| 6 | CC1 level | Fast-charge protocol |
| 7 | CC2 level | USB version |
| 8 | Flow (direction arrow) | Alternate mode |

Use it when you want the contract and the line levels next to the live numbers. It has no actions; entered, only BACK works.

### Lines

![Lines](img/ui/lines.png)

The voltages of **D+**, **D-**, **CC1** and **CC2**, two to a row, then:

- **Rp**: the current advertised on a CC line (for example "3.0A on CC2") when a source is attached,
- **D+/D-**: what the data lines look like,
- **VREF** and the MCU temperature,
- **Result**: what the lines say in one word or line.

Read-only. Use it to see whether a charger is waiting, which CC line the cable uses and what D+/D- are doing.

### Ripple

A small oscilloscope for the ripple on VBUS. The top line shows peak to peak and the frequency, with RMS below. They cover the last half second.
Entered, OK opens the settings and a long OK holds the picture.

- **Time / div** and **Scale** follow the signal in Auto. The chips show the values in use, with an `A` in front for Auto.
- **Trigger** Auto keeps a repeating signal still. Free shows each capture as it comes.
- **Envelope** keeps every place the trace has been in dark green, so a rare spike stays visible.
- `PA1 < floor` means there is no more ripple than the K2's own noise. `PA1 clipped` means the ripple is too large to measure.
- The millivolts are those at the K2's pin PA1. Their ratio to VBUS is not measured yet, so use them to compare, not as a VBUS figure.
- The K2 sees ripple up to about 500 kHz. Faster switching ripple and edge spikes need a real oscilloscope.

### Link

![Link](img/ui/link.png)

Three slices, one per party on the two ports: **Charger** (the best offer in W, the PD revision, the offer count and the offers), **Cable** (the e-marker rating, vendor and type) and **Sink** (what the device asks for, of the offer it uses). Chips mark exceptions (`LIMIT`, `3A?`, `WARN`, `NO PD`). After a detach the slices stay readable in grey with a **LAST** pill until the next attach. Entered, PLUS / MINUS step the slices and OK opens that slice's page: its actions on top, all it knows below. A cable that was read is there at once. PLUS past the last action gives the list the whole page and scrolls it. OK returns to the actions.

![Charger actions](guide/img/link-actions.png)

| Slice | Actions |
| :--- | :--- |
| Charger | Reset & re-read; Ask for 5A/EPR offers when the cable may hold the charger at 3 A |
| Cable | Read e-marker, Save cable |
| Sink | Ask device, Save as twin; Reset & re-read with a device inline |

Scan protocols, PD Spec, Spoof and the three libraries open from [Tools](#tools).

**Reset & re-read** rescans the link; with a device inline it is a Hard Reset behind a two-press confirm (VBUS drops for about 0.8 s), refused while the K2 is powered from that line. Details: [Link slices in detail](#link-slices-in-detail).

### Tools

![Tools](img/ui/tools.png)

| Row | Opens |
| :--- | :--- |
| **Charger** | |
| Scan protocols | [Charger test](#charger-test); BACK returns to Tools |
| PD Trigger | [PD Trigger](#pd-trigger) |
| PD Limit | [PD Limit](#pd-limit) (tail: `Off` or the armed limit in amber); only in builds made with `K2_PDLIMIT=1` |
| PD Spec | [PD Spec](#pd-spec) |
| **Other** | |
| FC Trigger | [FC Trigger](#fc-trigger) |
| Battery | [Battery recorder](#battery-recorder) |
| Spoof | [Spoof](#spoof) |
| Charger library | [Charger library](#charger-library) |
| Sink library | [Device twins](#device-twins) |
| PD Stress, Loop probe | only in builds made with `K2_PDSTRESS=1` / `K2_LOOPPROBE=1` (in PD / Other respectively) |

A row the setup blocks is grey with a short tail (for example `load`) and says why in its note.

### Charger test

![Charger test: Review](img/ui/ct-review.png)

Start it from **Tools > Scan protocols**. It runs alone: PD Spec is a separate test (**Validate PD Spec**), and neither starts the other. A guided, no-load test of what a charger really negotiates: fixed PDOs, PPS and AVS ranges and the legacy protocols. It checks **voltage negotiation**, not maximum current or loaded power. Full description of the units and their order: [`CHARGER_TEST_FLOW.md`](features/CHARGER_TEST_FLOW.md). Status: **partly verified** (PD and several legacy units were run on real chargers; not every unit on every charger).

The page opens on **Review**, on START, with your last picks filled in: two OK presses run the same test again. To change a pick, move up to **Tests**, **Depth** or **Spoof** and press OK. A pick brings you back to START; BACK without a pick brings you back to the row. BACK on Review leaves the page.

1. **Tests**: the presets. OK picks one. The pick lasts until the K2 restarts, which goes back to All tests.

   | Preset | What |
   | :--- | :--- |
   | All tests | Everything, including QC Class B 20 V |
   | PD only | PD fixed, PPS and AVS levels, plus the Xiaomi 6 A step |
   | Legacy only | D+/D- protocols: vendor modes, QC, UFCS |
   | Vendor modes | OPPO, vivo; with Settings > Huawei/Samsung ON also Huawei, Samsung |
   | Custom... | Pick families and individual tests |

   The number at the right of a preset is how many tests that run would make at the **Depth** in force (Light, Medium or Deep), so PD only grows from Light to Medium (for a typical charger 1 at Light, 17 at Medium). It follows the charger's real offers when the K2 has read them, and a typical SPR charger's list when it has not. It counts tests and spec checks, the same way on every row.

**FCP, SCP and AFC are hidden by default** (Settings > Huawei/Samsung, OFF on a fresh K2). They take a long time to run.
- Hidden means they are not in any preset, in Custom or in the plan. The step counts leave them out, and Results has no rows for them.
- Turning the switch ON brings them back everywhere.
- Detection elsewhere (Fast charge, passive readouts) is unaffected.
- `ct_start.py --units fcp,scp,afc` (or `k2_remote charger-units`) runs them whatever the switch says.

   **Custom**: six families (Huawei/Honor, Samsung, OPPO/OnePlus/vivo, Xiaomi/Redmi, USB PD, QC/UFCS; four with the switch OFF, without Huawei/Honor and Samsung) with counts as ON, OFF or PART. Short OK toggles a family, long OK opens its group (inside, short OK sets one test, long OK toggles the whole group). The Xiaomi family cannot be toggled on its own because it rides on PD. The last row is Done.

2. **Spoof**: the cable identity the K2 presents to the charger (it answers the charger's cable query).
   - The list is the shared one: **Off (real cable)** (no identity), built-ins (for example EPR 50 V 5 A, Xiaomi 6A, OnePlus 100W) and your saved cables.
   - **Xiaomi 6A** is a Xiaomi-branded 20 V 5 A cable without EPR. The K2 still tries EPR entry with it. An EPR charger that checks the cable is expected to refuse, so its EPR levels usually end skipped. It also answers the charger's Xiaomi cable check, which some Xiaomi-family chargers ask before they offer their 6 A mode.
   - The default is **EPR 50 V 5 A**: with nothing picked yet, Review shows that cable and the K2 presents it. A charger that advertises EPR then gets its EPR levels and EPR AVS tested instead of being skipped for an unread cable.
   - OK picks the row under the cursor and goes back to Review. The choice is remembered, **Off (real cable)** included (an explicit Off stays Off).
   - The default is remembered from the first START you confirm on the K2. A boot that has nothing remembered arms nothing.
   - The spoof applies to the PD units only.

3. **Review**: Tests, Depth and Spoof (OK opens each), Peak and Power for information, START and **Last result**. Depth opens Scan setup, where Test level is (see [Test levels](#test-levels)). START has the focus and reads "other port must be empty": its own arm and CONFIRM are the acknowledgement, so make sure the other port is empty before the first press.
   - The first OK on START arms it: the cell turns orange and reads `START?`, with a bar that drains over 5 s, and the toast "Press again to start".
   - **Last result** opens the results of the last run. Its tail says which: "In memory" is the run the K2 still holds for this charger, "Saved" is the card in Charger library. Move to the row to see the name of the card.
   - The second OK starts the test. BACK, a changed setting, or 5 s with no OK closes the window.
- If a real cable is between the charger and the K2 (an Ra guard check), the screen says "Cable connected: the spoof won't reach the charger." It offers **Start anyway** or **Start, skip spoof**. Skip spoof runs without the identity, and the remembered pick stays. BACK also returns to Review. On a USB-A port that pulses VBUS with no sink, the same screen reads "USB-A port": its A-to-C cable has no e-marker, so the spoof won't apply. Home shows "Port pulses" and "No sink" while the pulses last.

4. **Waiting for charger**: a bar counts down while the K2 waits for a source. OK or BACK cancels. On a direct plug with no VBUS the K2 tries one CC line at a time (never both): the hint reads "CC1 picked. Waking charger", then "Now on CC2. Waking charger" after a move, and the checklist row says which line holds the Rd. If nothing wakes, it reads "No VBUS. Hold + few secs": hold PLUS for a few seconds, which wakes some chargers.

5. **Running** (see the picture in the [README](../README.md#charger-test)): a run strip on top (steps done / total, pass, fail and skip counts, the clock) with the progress bar under it. Then the rows Step (for example `AVS 9-15V`), Phase, VBUS in large digits, Window (`min - set - max`) with a one-line bar (the pass band, the ticks and the VBUS needle) and Error, and the unit's cells. On a PPS or AVS sweep row the bar zooms on the set point and VBUS shows to the mV. BACK reads **Stop**: it stops the run; a BACK hold cancels too. When it ends or stops, the K2 returns to 5 V and checks it.

6. **Results**: Running's run strip and a grid.
   - Strip: steps done / total, then the pass, caution (amber, only when a step is a caution), fail and skip counts.
   - A summary strip sits above a grid of units: PD first, then QC, UFCS and the vendor modes, the "No reply" and "Skipped" rows last.
   - If the PD handover failed or rebooted the K2, the summary strip reads "Handover fault" or "Rebooted in the handover" in red. A charger that went dark after its legacy tests reads "Charger dark: unplug 3min": unplug it from the wall for 3 minutes.
   - Facts about the charger (QC label, vendor, SCP cap) are not on the screen. The shell and the web report keep them.
   - OK opens the Steps list of the focused unit (on a "Changes" row, the diff against the previous run).
   - OK on a step raises its toast: the reading against the window it was judged in ("7.14V in 6.78-7.50V"), or why it has none ("Not run: no VCONN from source").
   - Long OK on Results shares the saved card once it exists.
- A **voltage fold** is a **caution**, not a failure. A PPS or AVS level that holds its voltage but whose output drops back on a step up keeps its pass.
  - Its cell turns amber, and its row note reads "Caution: folds back".
  - Its toast names the fold ("folds to 9.2V above 10.5V"): the lowest value measured from the fold on, and the last setpoint that still tracked.
  - A real track break keeps its own verdict.
   - **Probe rows**: the Xiaomi 6 A probe at a level has a grid row of its own.
   - **SV cap** (Deep runs on a SuperVOOC charger only): the highest current ask the charger kept the session going under, for example "6.3A claimed", "<=11.1V, 10.9A 121W claimed" or "stopped at 3.3s, <=11.0V, 10.9A 120W claimed". It is the K2's own ask read from the protocol, never a drawn current or power (the watts are VBUS times the ask); the K2 does not load the charger. Status: host-tested only; the hardware check was parked because the probe ends about 3.3 s after the wake.

7. **Resume**: if the K2 reset mid-run (a journal survives), it offers OK = Resume or BACK = abandon.

Notes:

- VOOC tests run only on chargers whose PD vendor ID is OPPO, OnePlus or vivo; the K2 reads the ID before START when it does not hold one. A VOOC unit that gets no answer gives up after 20 s; a PD block skips the rest of the VOOC family.
- START takes over a released 5 V contract (for example after PD Request); a contract still held refuses it.
- Units run in two session modes: **PD** (the PD link stays up) and **Legacy** (PD-silent, D+/D- only). Legacy units run first.
- QC at 20 V failing is normal (Class B) and is not a finding. QC2 and QC3 are limited to 12 V in the normal tests.
- Never put a load on the output during a run.
- Every run saves a card in **Charger library** (see [Charger library](#charger-library)) identified by what the charger did, so repeat runs of the same charger update one card.

#### Test levels

| Level | What runs | VBUS |
| :--- | :--- | :--- |
| **Light** | Only asks the charger what it offers: Source_Capabilities, every PDO and APDO (5 V too) listed, the EPR list asked once in normal mode when the first offer is EPR-capable, identity. No PD request is sent. The legacy protocols (QC, AFC, FCP, SCP, ...) still get their 5 V handshake ("speaks it" / "no reply") | stays at 5 V: nothing above 5 V is asked |
| **Medium** (default) | Every selected test at every level, no deep sweeps | each level the tests ask for |
| **Deep** | Medium plus the QC3, UFCS and SCP deep sweeps (SCP from 4.5 V to the adapter's listed max, at 1 A, in steps set by Settings > Sweep step: 100 mV by default) and the SuperVOOC ceiling step on a SuperVOOC charger. The PPS and AVS sweeps run in **Validate PD Spec** | the whole range of each swept protocol |

- A Light run never shows a green pass for something it did not measure. On the K2, the only thing it measures is each legacy protocol's 5 V handshake, which passes as usual. Every PD offer (the 5 V one too) reads **Listed** in its step toast and a legacy level above 5 V reads **Not run**; both cells have no fill and a grey bar on their left edge. The Results counters count them with the skips, the PD group of the card reads as passed (advertised), and a listed PPS or AVS range reads "advertised". EPR levels come from the EPR list the charger sends on request; the K2 does not enter EPR mode.
- The run summary (`charger_summary.py`) says "advertised" for a listed level and "not asked" for a legacy level above 5 V.
- On a Light card the PD rows read "Advertised", never a measured pass; the card's JSON names the level (`"level":"light"` or `"deep"`).
- From the computer: `python3 tools/ct_start.py --level light|medium|deep` (default medium). `--cable` follows the K2's own choice (EPR 50 V 5 A until somebody picks another, `--cable off` or a pick on the K2 is remembered); the script prints which cable the run will present. `--scp-sweep` / `--no-scp-sweep` turn the SCP deep sweep on or off at Deep (Deep turns it on; Tests list line "SCP sweep" under Huawei); below Deep `--scp-sweep` is refused. `--sweep`, `--no-sweep` and `--avs-sweep` are refused: `tools/pd_spec.py` runs the PPS and AVS sweeps. `k2_remote.py charger-level light|medium|deep` sets the level of the next run without starting it.

### Settings

![Settings](img/ui/settings.png)

The **K2** page. The top shows the firmware version, this K2's serial, uptime and the USB mode; it scrolls away as you go down the rows:

| Row | Value | Kept |
| :--- | :--- | :--- |
| Scan setup | opens the next three rows | |
| Test level | Light / Medium / Deep (default Medium) | across boots |
| Huawei/Samsung | On / Off (default Off): FCP, SCP, AFC in the charger test | across boots |
| Sweep step | the Deep UFCS and SCP sweep step: 100mV (default), 200mV, 20mV | across boots |
| Autorotate | Auto, or Fixed 0 / 90 / 180 / 270 deg: OK cycles | across boots |
| Rotate buttons | On / Off | across boots |
| Smoothing | Off / Low / Medium / High | across boots |
| Wake port | On / Off (default Off) | across boots |
| Long Back | the page long BACK jumps to from the ring (default Home) | across boots |
| Display | Brightness, Dim after, Screen off | across boots |
| Home boxes | the three info boxes on Home | across boots |
| USB | HID, WebUSB: On / Off ([USB Link](#usb-link)) | across boots |
| QR codes | Boot info, Share log: OK shows the QR code | |
| Memory | RAM, stack and file system use; Scrub storage | |
| System | the [Diag](#diag) rows | |

Entered, MINUS / PLUS select. OK opens, toggles or cycles (the label on the OK button says which). BACK returns to the ring.

---

## Tools reference

Each tool opens from **Tools**; Diag from **K2 > System state**. BACK from a tool returns where it was opened.

### FC Trigger

![FC Trigger](guide/img/fast-charge.png)

Opens from **Tools > Other > FC Trigger**.

**Puts voltage on the output.** Requests a voltage over D+/D- from fast-charge chargers. Protocol facts: [`FASTCHARGE_PROTOCOLS.md`](protocols/FASTCHARGE_PROTOCOLS.md) (Quick Charge is its section 1). Status: **not verified on hardware in this build** (VOOC and related modes need a load to be meaningful); UFCS handshake verified on one charger.

Stages: **Pick**, **Edit**, **Review**, **Live**.

| Entry | Choice |
| :--- | :--- |
| SCAN | one-click auto-detector, steps up to 9 V and names what answered |
| QC2 | 5, 9, 12, 20 V |
| QC3 | 3.6 to 20 V in 200 mV steps |
| QC3+ | 3.6 to 12 V |
| AFC | 9 or 12 V |
| FCP | 5, 9 or 12 V |
| SCP | 3 to 11 V in 1 V steps |
| VOOC, SVOOC, SVOOC65 | fixed modes |

Buttons: on Pick, Up/Dn choose and OK goes Next. On Edit, +/- change the voltage (long press for a big step) and OK goes to Review. On Review/Live, OK = Send, Confirm or Stop; the SEND cell says what the next press does ("Above 5V. Empty other port", then "Send again: 12.00V").

Safety: anything above 5 V needs **two OK presses within 3 s**. Targets are clamped to the monitor ceiling. While running, BACK shows "Stop"; leaving releases the charger to 5 V. Run with no load. 20 V results on QC are expected to fail.

### PD Trigger

![PD Trigger with a load inline](guide/img/pd-request.png)

Opens from **Tools > PD > PD Trigger**.

**Puts voltage on the output.** A wizard that makes the K2 request a specific offer from a PD charger: **Offer** (choose a PDO, Next, Dn/Up), **Voltage** (+/- 1 V, for PPS/AVS), **Current** (+/- 0.5 A), **Confirm** (OK = Send), **Live** (the contract is active; BACK releases). Status: **verified** for fixed and PPS on a lone charger.

If it refuses, a checklist shows why: **Charger seen**, **PD caps read**, **Other empty** (the other port must be empty), with the hint "Plug PD charger in". The tool is refused while a live sink is inline.

### PD Limit

![PD Limit](guide/img/pd-limit.png)

Not in the default build since 2026-12-13: build with `K2_PDLIMIT=1` to get it; without it the web page and `k2_remote pd-limit` say it is not in this build.

Opens from **Tools > PD Limit**. With the K2 inline, it rewrites the charger's offers before the device sees them, so the device can only ask for what you keep. One screen, one row per kind: **Fixed** (the charger's levels), **PPS**, **SPR AVS** (a kind the charger lacks reads `not offered`), then **Apply** with the resulting list (for example `4 PDO 65W`).

- OK on a kind edits it: PLUS / MINUS pick the top voltage kept, OK goes on to the current (0.25 A steps), OK saves.
- A Fixed cut that leaves no room for PPS strikes the PPS row (`cut by Fixed`); Confirm then offers **Cut**: drop PPS, or keep it.
- **Apply** opens CONFIRM ("resets link"); a second OK resets the link and the device sees the new list.
- While armed, the Tools row shows the limit in amber (for example `9V`, note "limit active: 9V"), and Link and Home show an amber `LIM` pill. Off removes it.

Status: **partly verified** (a 100 W charger with a laptop inline).

### Spoof

![Spoof](guide/img/spoof.png)

Opens from **Tools > Spoof**. The saved cables are in its list.

Makes the K2 answer a charger's cable query (SOP') as if it were a chosen cable, so you can see how a charger reacts to, say, a 5 A or EPR cable without owning one. Facts and measurements: [`hardware/PORTS.md`](hardware/PORTS.md). Status: **verified** on the top port with a charger and no cable (a 5 A and an EPR 28 V contract were obtained with a spoofed identity).

The page shows State (OFF or ARMED) and the cable list: "Off (real cable)", built-ins (EPR 50 V 5 A, Xiaomi 6A, OnePlus 100W), then your saved cables (marked "saved"). OK = **Arm**, **Disarm** or **Off**. The armed row wears an amber ARMED pill. How many cable queries the charger sent and the K2 answered: `k2_remote.py emarker spoof status`. Arm first, then plug the charger in alone, so the identity is presented at attach. Refused while a live sink is inline. Do not use with a phone or laptop attached.

### Link slices in detail

![Cable spec sheet](guide/img/cable-sheet.png)

The [Link](#link) page holds the three records: **Charger** (the source), **Cable** (the e-marker) and **Sink** (the device on the other port). Each has one page with its actions on top and the full record below; long OK shares the offers or the cable record as a QR code. Background: [`SOURCE_SINK_DETECTION.md`](protocols/SOURCE_SINK_DETECTION.md).

- **The offers** (Charger). The headline is the charger's rated watts (its extended capabilities' PDP, the EPR rating when it has one), else its best offer; the line under it counts the offers and says what the identity read found. Then one group per kind, always in this order: **SPR** (the fixed voltages up to 20 V, grouped by current: `5/9/15V 3A`, `20V 5A`), **EPR** (28 V and up), **PPS** (one row per range: `3.3-21V 5A`) and **AVS** (`15-28V 140W`, rated in watts). A kind the charger does not offer reads a dim `none`; EPR on a charger that can do it but was not read yet says why (the survey's word) instead. Then the contract in use and the identity rows.
- **On attach** the K2 asks the charger for its identity, vendor name, modes and extended capabilities by itself, once, when it holds the contract and nothing else uses the link. A toast shows "Reading charger 3/5", then "Read: 4 got, 1 unsupported", while the rows fill in. Load current or another device's request stops it; the rows then say `inline: blocked`. Each question has its row: the answer, `no answer`, `not supported` or `refused`. Rows never asked read `not asked`. Reset & re-read asks everything again.
- **A sleeping charger or power bank** (no VBUS and nothing else on the port, for example a bank that idles dark, or after a K2 reboot on the PC's USB): the Charger slice wakes it once. The K2 presents Rd, the toast says "Waking charger", then the read above follows.
  - An empty port gets the same single try and then says "No charger". A dual-role bank and a charger waiting with VBUS off are woken the same way.
  - The K2 tries once per page open and once per replug (up to three). To try again, leave the page and come back, or use Reset & re-read.
  - After a Reset & re-read Hard Reset, a bank that drops VBUS and falls asleep is woken once more after about 2 s.
  - The wake never runs while a load, a test or a spoof is on the port.
- Vendor PD protocols are named from the partner's SVIDs: Xiaomi PD, OPPO PD, Huawei PD, Vivo PD, Injoinic PD, UFCS; SVIDs without a name count as `+N`. The K2 shows no raw ids: the PDO position of the contract, the SVID numbers, the cable VDOs and undecoded modes are in the shell (`k2_remote.py identity`, `emarker`) and on the dashboard.
- **Inline** (charger -> K2 -> device) the K2 never transmits on its own: offers, the contract and the device's request are read from the wire. **Read e-marker** then only listens (no VCONN). **Ask device** is refused; the Sink record shows what the device already told the charger, marked "sniff". **Save as twin** asks for a two-press confirm and resets the link to ask the device itself.
- **Read e-marker** and **Ask device** are active on their own: they drive CC and VCONN. Run **Read e-marker** with the cable alone in the bottom port or on a charger, never with a phone or laptop attached. Status: both **verified** (cable read and save; Ask device on a Pixel). With only a charger on the K2, Ask device ends in "Charger only, no sink side".
- A blocked action says why when chosen: "No caps yet", "No cable read", "Live sink. Unplug load", "No device seen".

### Cable library

![Cable library](guide/img/saved-cables.png)

Open it from **Tools > Cable library**. It lists your saved cables, up to 140. Labels: Back, Up, **View**, Dn. OK opens a cable:

![Saved cable detail](guide/img/saved-cable-detail.png)

The name, then VID:PID, Vendor, PD (version), Rating (for example "5A 50V"), Type and Speed. The raw VDOs are in the exported JSON. Two rows follow: **Compat** checks the cable with a charger and a sink, **Delete cable** asks with `DELETE?` and deletes on a second OK. Any other key keeps the cable. Long OK shares it. The library is exported as JSON and managed with `k2_remote.py emarker`; format: [`EMARKER_JSON.md`](features/EMARKER_JSON.md). Saving and deleting write flash.

### Black Box

A passive recorder of the PD conversation, always running. Trigger events freeze the recent window into a capture, one of three kept in RAM (the oldest replaced). A reboot (OK + BACK, the remote reboot, a crash) keeps them (the web marks them "previous boot") and adds a **Reboot** capture with the last messages before it; a power-off loses them. Triggers: Contract (a new contract), Hard reset, VBUS dip, Detach, D+/D- edges, "6 A refused", Reboot.

The K2 has no Black Box page (removed 2026-12-12). Read it on the web dashboard, **Log > Black Box captures**, or with the tools:

- **Web**: each capture has **Open** (VBUS, current and the PD messages on a plot, with the link the PD traffic announced) and **Download**; captures kept over a reboot read "previous boot". **Download live ring** saves the ring as it stands; **Clear captures** drops them.
- **Download file**: a `k2-blackbox` JSON file, the raw records plus a decoded copy. `python3 tools/pd_trace.py decode FILE` (or `diagnose FILE`) and `python3 tools/k2_remote.py blackbox decode FILE` read it, with no K2 attached.
- **Shell**: `k2_remote.py blackbox captures` lists them, `blackbox save 0|1|2|live --out FILE` writes the same file, `blackbox noinit` says what the last reboot kept, `blackbox clear-captures` drops them.

For the raw trace use `python3 tools/pd_trace.py live | dump | captures | capture N`. See [`DEBUG_STREAMING.md`](architecture/DEBUG_STREAMING.md). Status: capture **verified**; the reboot capture is **not verified**. To keep a run, record it: `python3 tools/k2_stream.py record`.

### Charger library

![Charger library](guide/img/charger-results.png)

Opens from **Tools > Charger library**.

Every charger test run is stored as a card for that charger.
- The list shows the name, two icons and, on the focused row, the tally.
  - The name is the one you set. Without one it is the vendor or VID:PID and the power, then the card number: `ANKER 100W N3`. With neither, it is `Charger N3`.
  - The icons are charger test **T** and PD Spec **S**: pass, caution, fail or not run.
  - The tally reads like `Scan 3/6 pass, spec 30/37`.
- The store holds up to 64 cards. Saving a new charger when full drops the oldest.
- A card opens on the per-protocol results grid (PD, PPS, AVS, legacy), then a NOTES section of one-word rows (handover, QC, OPPO, SCP, lists, Xiaomi), then the PD Spec section. Delete is inside the opened card.
- OK on any row shows its value as a toast at the top (`Caps at 19.4V of 3.3-21V 5A`, `5V max, failed at 10V`, `Back to 5V, link kept`). The full sentences are in the web card and the shell.

| Where | Button | Action |
| :--- | :--- | :--- |
| List | +/- | Move |
| List | OK | Open the card |
| Card | +/- | Move between rows |
| Card | OK | The row's value as a toast |
| Card | long OK | Share (QR) |
| Card | + past the last row | Delete page: OK arms, OK again deletes |
| Card | BACK | Step back |

Cards are saved in flash and exported with `k2_remote.py cards list | show | export | rename | delete`. Format: [`QR_SHARE.md`](features/QR_SHARE.md).

### Device twins

Opens from **Tools > Other > Sink library**.

**Will this charger charge my device, and how fast?** A twin is a stored device: its sink capabilities (what it asks a charger for), and optionally the Request it was seen to make.
- The page lists your twins against the charger that is attached now.
- Each row shows the contract that device would get (for example `PPS up to 33W`, `36W of 55W`, `5V only`, `no contract`). A PPS charger gives a range, so the figure is the ceiling. The device may settle on a lower voltage.
- The focused row says what limits it: the device, this charger or the cable.
- The prediction sends nothing.

- **Learn from device** (last row): learns a twin from the last **Ask device** (Identify) of a device that sat alone on the K2. From the shell or host: `twin learn identify` (device alone) or `twin learn sniff` (a device and its charger, K2 between them).
- **Learn with the device inline** (the device charging from its charger through the K2): OK shows "Resets the link. Confirm"; a second OK lets the K2 reset the link, ask the device itself (identity, what it can take, its PD revision) and reset the link again, so the device's charging stops for a moment twice. A toast follows it ("Resetting the link", "Asking the device"); BACK stops it. It is refused while a test or tool runs, while the K2 holds its own contract, or when the K2 is powered from that line. From the shell or host: `twin learn inline confirm` / `twin learn inline --confirm`.
- **Ask charger again** (a device inline, but the K2 never saw the charger's list, so the page says "No charger. No predictions"): the last row of the list. OK shows "Resets the link. Confirm"; a second OK sends one Hard Reset, the charger restarts and lists again ("Asking the charger again", then "Charger offered again"), and the predictions fill in. The device's charging stops for a moment. It is refused while a test or tool runs.
- **Prove live** (OK on a twin opens it: its predicted contract, the charger's and the device's levels, then Details, Prove live, Re-learn from device and Delete twin; OK on Prove live, OK again within 5 s): the K2 answers the charger as that device, sends the Request it predicted and checks that the charger accepts it and VBUS settles. It needs a PD charger attached and the K2 as an active sink (not inline with a live device), asks for a confirmation (the contract changes), and returns to 5 V when done. BACK stops it.
- A twin cannot predict vendor fast-charge modes or what a battery will pull; see [`DEVICE_TWIN.md`](features/DEVICE_TWIN.md) for the rules, the record format, the USB data a twin keeps and the limits.

Shell: `twin list | predict | run n confirm | status | cancel | learn | rename | delete`. Host: `k2_remote.py twin ...`; `k2_remote.py twin show N` also gives the request position and the modes, which the K2 leaves out.

### Compat

Opens from a saved **charger card** (past its last row), a **saved cable** or a **sink twin**, each with a `Compat` row.
- One page: the verdict, the predicted contract (`Pick`) and what limits it (`Limit`), then the **Source**, **Cable** (default `Plain 3A`) and **Sink** rows and the charger's offers. The item it was opened from is filled in, and so is anything attached that the libraries know.
- OK on one of the three rows picks another item, and the verdict follows at once.
- While something is missing, the top line says what to do: `PICK A CHARGER`, `PICK A SINK`, or `SCAN CHARGER FIRST` when the saved charger has no PD list.
- Nothing is sent on CC.

### PD Stress

A separate tool, started from the computer. A build made with `K2_PDSTRESS=1` also lists **PD Stress** in Tools.
- It renegotiates the attached charger hard, inside the PD protocol and with nothing on the output, and scores the result (0 = ideal).
- While it runs, a one-line note on whatever page is up shows the sequence.
- Start it with `python3 tools/pd_stress.py run --charger NAME --confirm`.
- Sequences, safety rules, the score table and how to retune it: [`PD_SPEC_CHECK.md`](features/PD_SPEC_CHECK.md), appendix PD Stress.

### PD Spec

![PD Spec results](img/ui/pdspec-results.png)

Opens from **Tools > PD Spec** (in the default build; `K2_PDSPEC=0` leaves it out). It runs a no-load pass of spec checks over the attached PD charger.
- It steps through every pair of fixed levels up and down, and steps PPS by 20 mV.
- It lets the PPS and EPR keep-alives lapse, sends a Hard Reset and takes its Rd away.
- It judges each measurement against the USB PD limit it names.

The pages:
- Review shows the charger and the number of checks, and asks for a two-press START.
- Waiting wakes the charger.
- Running shows the family, VBUS and the counts. BACK stops the run and returns the charger to 5 V.
- Results groups the checks under headings, two to a row. A cell shows the worst value, or `ok` / `fail` / `note` for a check without a number; a dash is a skipped check. OK on a check shows its limit and how often it failed (or why it was skipped) as a toast. Long OK shares the result.

The full report is on the dashboard's PD Spec page and the QR results page. It holds the one-line why, the measured value and the window of every check. The score is a penalty: 0 = ideal. A failing check adds its weight once, five or ten times, by the share of its measurements that failed (under 4 %, under 33 %, more).

Before you start, leave the output empty. The K2 must not be powered by the charger under test (the K2 refuses).

From the computer: `python3 tools/pd_spec.py run --charger NAME --confirm`, or `k2_remote.py pd-spec start --confirm | status | result | stop`. Checks, limits, weights and the safety rules: [`PD_SPEC_CHECK.md`](features/PD_SPEC_CHECK.md).

### Diag

![Diag](guide/img/diag.png)

The **System** rows at the end of the K2 page.

Nine rows: Link (USB), RST/ISR, TX/drop, FUSB302 (PD chip, its ID), RX (which CC line), Poll gap, Meter (power monitor chip), Uptime, Model. Each healthy row carries a green tick. **Share log**, higher on the page, shares the recent log as a QR code.

### Battery recorder

It opens from **Tools > Other > Battery**. It measures what flows into and out of a power bank over hours, from the power monitor, and keeps running while you use other pages. The page headline says where it stands: `No run`, `Charging 1h05m, 12.34Wh`, `Round trip 80.0%`.

| Mode | What it records |
| :--- | :--- |
| Charge | one charge phase |
| Discharge | one discharge phase |
| Round trip | a charge, a wait, then a discharge; the efficiency is Wh out / Wh in |

- The page starts with the identity block (the last result, or "No run"), then the facts of the run (**In**, **Out**, **Time**, **Efficiency**) and the actions: **Start charge**, **Start discharge**, **Start round trip**, **Wiring**, **End below**, **End after**, **Saved runs** and **Share as QR**.
- **Wiring**: **Same port** or **Moved**. The K2 reads the direction of the current to tell energy in from energy out, so set it before you start.
  - **Same port**: the charger is on the input and the bank on the output. To discharge, the bank stays on the output and feeds a load on the input.
  - **Moved**: to discharge, the bank moves to the input and feeds a load on the output.
- A phase ends by itself when the current stays under **End below** (default 50 mA) for **End after** (default 60 s). By hand: **End charge** or **End discharge** (OK, then OK again within 5 s); **Finish run** ends a round trip after its charge alone. A round trip waits after its charge until you press **Start discharge** or the bank starts feeding current out.
- The newest three runs are kept. **Share as QR** shows a run as a QR code. Shell: `k2_remote.py battery ...`. Rules, the record format and the wiring table: [`BATTERY_RECORDER.md`](features/BATTERY_RECORDER.md).

---

## Share (QR)

Any "Share (QR)" action opens a QR screen. The code fills the whole screen, centred, with no button labels. A bigger record needs a bigger code, so its modules get smaller (3 px up to a medium code, 2 px above); hold the phone a little further back and let it focus. A big link shows "Preparing code..." for a moment first.

- **Link form** (charger cards, cable records, source offers): a phone camera opens a page on the project's site (`https://yarost12.github.io/open-k2-firmware/r/#1<kind>.<data>`). All data is after the `#`, so it never reaches the server; the page works offline once opened. OK toggles **Link** and **K2 data**; K2 data is the raw frame that `tools/k2_qr.py` imports.
- **Multi-part** (for example the log): the QR is several frames. OK cycles **Auto** and **Hold**; +/- go to the previous or next frame; BACK returns.

Captions say what the code contains: "Scan: full results" (card), "Scan: cable details", "Scan: charger offers", "Scan: firmware info". A caption shows under the code only when the margin has room for it. **Long OK** shows a text view instead (what the code is, its QR version and module size, the keys); long OK or BACK returns to the code, any other key acts on it. A code too dense for the main camera says "Use the wide camera" there (none of today's records need it). Format: [`QR_SHARE.md`](features/QR_SHARE.md).

---

## Settings reference

### USB Link

![USB Link](img/ui/usblink.png)

The **USB** rows of the K2 page. Toggles: **HID** (logs and remote) and **WebUSB** (the remote over a vendor interface, for the browser dashboard; the only way on Android), each On or Off. Valid sets: HID, WebUSB, HID + WebUSB. With HID or WebUSB on, the K2 also offers a CDC-ACM serial shell. OK toggles. Changes apply **after a replug**. The focused row says "Replug to apply" while the stored choice differs from what is running. The top of the page names the mode of this boot.

A network row exists only in `K2_NET=1` builds, which are not released. Stored in flash; a fresh K2 starts as HID + WebUSB. If the flash write is refused the row keeps showing the stored value.

### Autorotate

![Autorotate](guide/img/autorotate.png)

Radio rows: **Auto** (follows gravity), then **Manual** 0, 90, 180, 270 degrees. OK on Apply applies it; the choice is remembered.

### Other settings

- **Rotate buttons**: ON makes the buttons follow the display orientation; OFF keeps the physical key meaning ("Follow the display" vs "Physical keys"). Remembered. Remote presses (`k2_remote.py press`, the dashboard, scripts) are not affected: plus is always next / down and minus previous / up, whatever the rotation or this setting, and the remote cannot trigger the rotation gesture.
- **Smoothing**: Off ("Raw readings"), Low ("Light calming"), Medium ("Balanced"), High ("Steady, slower"). OK cycles. Applied at once, remembered. It filters the display readings only, not the recorded data.
- **Wake port**: OFF by default, and the idle K2 then presents no Rd and stays passive. Remembered.
  - ON lets an idle K2 hold its own Rd on one line at a time (2 s each) when that line reads like a sleeping source (about 3.0 to 3.3 V open, for example a splitter port with nothing plugged in). The source can then wake and the PD list appears without any pin.
  - With it ON, every waiting charger also sees the K2 as a sink for a moment. Turn it off again when you do not need it.
  - It never acts during a charger test or a cable/source tool. Turning it off lets go of the line at once.
- **Test level**: the level each new charger test starts at: Light ("Checks what charger offers"), Medium ("Tests each advertised voltage", the default) or Deep ("Runs Medium, then sweeps QC3, UFCS and SCP levels"). OK opens the row, - and + change it. Remembered. The Depth row of the charger test's Review opens this page too. See [Test levels](#test-levels).
- **Sweep step**: the step of the Deep UFCS and SCP sweeps: **100mV** (default), **200mV** (fewest points) or **20mV** (20 mV on SCP, 100 mV on UFCS; most points). Remembered. A K2 that already had saved preferences when 100mV became the default stays on 200mV until you change this row. The Phone step was removed on 2026-12-19, and a K2 that stored it uses 100mV.
- **Long Back**: the page a long BACK jumps to from the ring view, any of the ten (default Home). Remembered.
- **Home boxes**: what the three info boxes on Home show. Remembered.
- **Display**: **Brightness**, **Dim after** and **Screen off** (the screen never turns off while VBUS is present). Remembered.
- **Huawei/Samsung**: ON puts the Huawei FCP, Huawei SCP and Samsung AFC units into the charger test (presets, Custom, plan, Results). OFF, the default, leaves them out: they take a long time. OK toggles. Remembered. `k2_remote charger-test view` reports the state as `FCP/SCP/AFC shown|hidden`.

---

## USB link modes

| Mode | What the host sees |
| :--- | :--- |
| Off (default) | nothing |
| HID | the logger and remote channel (VID 0x0716, PID 0x5060): `k2_remote.py`, `pd_trace.py`, WebHID tools |
| WebUSB, HID + WebUSB | the remote over a vendor interface: the browser dashboard (desktop and Android Chrome) and `k2_remote.py`; desktop Chrome offers the dashboard page at plug-in |
| HID + Network | only in `K2_NET=1` builds; HID plus a network link serving a dashboard at `http://192.168.7.1/` |

HID and WebUSB are toggles under USB on the K2 page. The read-only USB drive was removed in 1.4: a stored Drive setting runs as HID (WebUSB when that was on too). C-to-A and C-to-C cables both work on the left port. In a build without network, a stored "network" setting runs as HID.

## Remote control and dashboards

With HID on, from a computer:

| Tool | What |
| :--- | :--- |
| `python3 tools/k2_remote.py ping` / `info` | firmware version, hardware revision and parts, serial, git hash, uptime |
| `... state`, `... pdos`, `... emarker list`, `... cards list` | read data |
| `... press ok`, `... press --long plus` | press buttons |
| `... page home`, `... page tools` | switch page by name: `home`, `detail` (Numbers), `lines`, `graphs`, `ripple`, `connection` (Link), `tools`, `battery`, `diagnosis` (Log), `settings` (K2), or a tool such as `pdtrigger`, `spoof`, `pdspec` |
| `... screenshot out.png --scale 2` | save the screen as a PNG |
| `... fc scan`, `... pd request ...` | active triggers (above 5 V needs `--confirm`) |
| `python3 tools/pd_trace.py live` | stream the Black Box |
| `python3 tools/ct_start.py` | start a charger test remotely |

`k2_remote.py --help` lists everything. One device tool at a time: they share a lock.

**Several K2s on one PC.** Each has its own serial (8 characters): the K2 page shows it, and so do `info`, the dashboard and `python3 tools/k2_select.py list`. Every tool takes `--k2 <serial>`. Firmware before it reported `0001` on every K2, so after the update the browser asks you to pick the K2 once more, and Windows gives its serial port a new COM number once.

![Dashboard: Link > Charger (simulated K2)](img/web/charger.png)

![Dashboard: Charger library (simulated K2)](img/web/results.png)

The browser dashboard `tools/web/k2.html` mirrors the K2 ring in Chrome or Edge, desktop or Android.
- Pages: Home, Lines, Numbers, Graph, Ripple, Link (Charger, Cable, Sink), Tools, Log, K2 and Settings, plus Battery, PD Limit, Sink library and a web-only **Terminal** (the `k2_remote.py` commands with help, Tab completion, history and watch).
- Open it at <https://yarost12.github.io/open-k2-firmware/k2.html> (desktop Chrome offers it when a K2 with WebUSB on is plugged in), or run `make web` and open http://localhost:8765/k2.html.
- **Connect** uses WebHID. **Connect via WebUSB** uses the vendor interface.
- The web adds what the K2 screen leaves out: Twins with Position, SVID numbers and Modes, the spoof's asked / replied counts, and each charger-test step's window and reading.
- PD Limit (state, both lists, the cut, two-press ARM and OFF), Sink library and Battery are web pages.
  - Sink library: save, rename, delete, `ASK DEVICE` and inline twin learning with live phase/step status, plus `SAVE AS TWIN` on `#sink`.
  - Battery: run, totals, phases. Start and end stay on the K2.
  - Only PD Stress and Loop probe, off in the default build, say "not on web yet".
- The web **Settings** page reads and writes every K2 Settings row (stored on the K2 as if set there). A USB Link mode that would drop the page's own connection asks for a second press, and the change applies at the next replug.
- Charger, Cable and Sink carry **Reset & re-read** (two presses: a Hard Reset, charging stops briefly).
- `k2_remote.py settings` and `settings set KEY VALUE` do the same from a shell.
- On Linux, WebHID needs a udev rule for the hidraw node (`MODE="0666"` for VID 0716). WebUSB needs one for the USB node (`TAG+="uaccess"`).
- Details: [`ARCHITECTURE.md`](architecture/ARCHITECTURE.md).

**Reports and Saved results.**
- Tools > Charger library shows the selected card in full: the results grid as the K2 draws it (a handover fault, a reboot or a dark charger in red where the best line stands), groups, ranges, every step with set and measured volts, and the source lists.
- PD Spec shows each check with what was measured, the pass window, where and why. With newer firmware it also shows the VBUS curve of each fixed transition (and of a PPS/AVS pass's hold) as the run goes.
- Charger > Offer details decodes every PDO (flags, raw words, caps rules, fingerprint).
- Everything the dashboard reads is saved in the browser. Tools > **Saved results** lists it by charger and opens it again without a K2. It compares two runs of one charger. It takes a pasted result text or results link (from the phone's **Copy text** on the results page).
- With newer firmware the Charger test page also draws the VBUS curve of each fixed step after the step.

## Backup, restore and recovery

**Every flash starts with a full backup.** The backup reads the whole 1 MB (0x08000000..0x08100000) twice and compares.

- In the browser: <https://yarost12.github.io/open-k2-firmware/>. The box **Back up this K2 first (full backup)** is ticked on every page load; **Flash** then backs up, offers the ZIP and flashes in one click. **Back up the K2** makes a backup without flashing.
- The download is one ZIP, `K2_BACKUP_<version>_<UTC time>.zip`, with six files: `K2_RECOVERY_<version>.k2` (the file to keep), `flash.bin`, `app.bin`, `bootloader.bin`, `native_nvram.bin`, `manifest.json`. They are also offered one by one under "Individual files".
- To restore, pick the ZIP (or the `K2_RECOVERY_<version>.k2` in it) as the firmware file, or press **Restore this backup** right after the backup.
- From Python: `python3 tools/k2_flasher.py backup <folder>` is full and writes the ZIP next to the folder. `--app-only` reads the application area only; `--full` is accepted and changes nothing. `python3 tools/k2_flasher.py flash FILE` makes the full backup first into `runs/k2-backup-<UTC time>` (`--backup-dir <folder>` to choose, `--no-backup` to skip). A failed backup stops the flash before anything is erased.

What is saved and what is restored:

- The **recovery image** holds the firmware and stops before the volume this firmware uses for its own data (starts at 0x080CB000). Restoring puts the firmware back and leaves that data alone.
- The device's **native data area** (settings and e-marker records, 0x080E0000..0x08100000) is saved in `native_nvram.bin` and `flash.bin`. This firmware's volume runs over it, so its first boot formats over those pages. The page does not write them back; the Python flasher does, when you go back to the original firmware (below).
- `manifest.json` has `backup_kind` (`full`, `app-only` or `partial`) and the SHA-256 of `native_nvram.bin`.
- If the bootloader refuses reads above 0x080E3000, the backup is marked **partial**: everything it served was read twice and compared, and the page and the command line say that the device-storage part is missing. The web page still flashes; `k2_flasher.py flash` refuses to flash this firmware then, because its volume would run over the part that is missing (`--no-backup` overrides).
- The advanced option "application area only" (Python: `--app-only`) reads 0x08000000..0x080E3000 and says so in the result.

**The K2 shows a WRONG APP or does not boot, or stays in the bootloader:**

1. Hold **MINUS** and plug the USB cable in (the bootloader always starts this way).
2. `python3 tools/k2_flasher.py probe` should report a K2.
3. Flash a good `.k2` (a release or your recovery image) with the web flasher or `python3 tools/k2_flasher.py flash open_k2.k2`.

The bootloader area (0x08000000 to 0x080037FF) is never written by this firmware or by the flashers.

**Going back to the original firmware:** keep the full backup made before this firmware's 0x080CB000 layout first ran (the one the first flash onto it made). A backup taken after this layout ran is refused, because its native area holds our volume.
1. Run `python3 tools/k2_remote.py factory-wipe --confirm`. It leaves the K2 in the bootloader.
2. Straight away run `python3 tools/k2_flasher.py flash ORIGINAL.k2 --restore-native <that backup folder or ZIP>`. It writes 0x080E0000..0x08100000 back (only the 2 KB sectors that differ, each read back), then flashes the original firmware.

If the original firmware is already on the K2, hold **MINUS** while plugging in and run `python3 tools/k2_flasher.py restore-native <backup>`.

With the web flasher, pick that backup ZIP with Choose file and press Flash. The page makes its own full backup first. It then erases this firmware's file system, writes 0x080E0000..0x08100000 back from the ZIP (the same per-sector check as above), and flashes the original firmware from the ZIP. The page refuses a ZIP made after this layout ran, or one whose files do not match its manifest. Flashing an original `.k2` on its own asks first, because the stored data stays missing.

A sector the bootloader does not take is listed and stops the flash. Not yet checked on hardware: whether the bootloader writes above 0x080E0000.

## Erase this firmware's data

`python3 tools/k2_remote.py factory-wipe --confirm` (needs HID on) erases this firmware's volume and debug ring (0x080CB000..0x080FF800), reads them back as erased, and leaves the K2 in the bootloader for another `.k2`. It exits non-zero and stays in the app if any erase fails. It does not touch the bootloader; the native pages inside that range are left erased (`restore-native` puts them back). Flash the next image straight away; do not replug first.

## Where things are stored

| Item | Where | Notes |
| :--- | :--- | :--- |
| USB link choice | flash, `/usb.cfg` | HID + WebUSB by default, applies after replug |
| Smoothing, Rotate buttons, Autorotate, Wake port, Test level, Huawei/Samsung, Sweep step, Long Back, Home boxes, Display | flash, `/prefs.cfg` | remembered |
| Cable identity for the charger test | flash, `/cable.cfg` | remembered once picked (Off included); never written while the EPR 50 V 5 A default is in force |
| Saved cables (up to 140) | flash | `k2_remote.py emarker` exports them as JSON |
| Charger library (up to 64 cards) | flash | `k2_remote.py cards export` |
| Black Box captures (3) | RAM | survive a reboot, not a power-off |
| Orientation, Rotate buttons | RAM | reset at every boot |
| Energy counter, trends | RAM | reset at boot (and by long OK on Home) |

## Troubleshooting

| Problem | Do |
| :--- | :--- |
| The K2 does not appear on the computer | USB Link may be off: K2 > USB, enable HID (or WebUSB), replug. Use the left port. |
| `k2_remote.py` finds no device | Enable HID and replug. Close other tools (one at a time). On Linux check the udev rule. |
| Web flasher does not list the K2 | Use Chrome or Edge, press **Connect**, pick the K2. After a flash or DFU entry press **Connect** again once the K2 re-enumerates. |
| WRONG APP, or the K2 does not boot | Hold **MINUS** while plugging in, then reflash a good `.k2`. |
| Home shows NO VBUS | Nothing is delivering voltage. A charger alone keeps VBUS at 0 V until a sink asks: that is normal in passive mode. |
| A tool row is grey with the tail `load` | A load is inline. Unplug the device first. |
| Spoof refused | A live sink is inline. Plug only the charger. |
| QC 20 V fails | Expected (Class B); not a fault. |
| The screen is rotated | MINUS+PLUS together cycle orientation; or Settings > Autorotate. |
| The K2 rebooted in the middle of something | OK + BACK held together for 3 s reboots on purpose. If it was not you, note what you were doing and report it. |

## Glossary

| Term | Meaning |
| :--- | :--- |
| **PD** | USB Power Delivery: a message protocol on the CC line that agrees voltage and current. |
| **PDO** | Power Data Object: one offer from a charger (for example "9 V 3 A"). |
| **Fixed** | A PDO at one voltage. The Charger record lists them as the **SPR** rows (up to 20 V) and the **EPR** rows (28 V and up). |
| **PPS** | Programmable Power Supply: a range of voltage and a current limit, adjustable in 20 mV steps. |
| **AVS** | Adjustable Voltage Supply: another adjustable range, used for higher power. |
| **SPR / EPR** | Standard Power Range (up to 20 V) and Extended Power Range (up to 48 V, up to 240 W). |
| **RDO** | Request Data Object: the message that asks for one PDO. |
| **Contract** | The voltage and current the charger and device agreed on. |
| **CC** | Configuration Channel: the wire PD talks on; its resistors (Rp, Rd, Ra) also say who is source and sink. |
| **Rp / Rd / Ra** | Pull-up of a source (also its current advertisement), pull-down of a sink, and the cable's VCONN resistor. |
| **VCONN** | A 5 V supply on the unused CC line that powers the chip in an e-marked cable. |
| **e-marker** | The chip in a cable that states its current (3 or 5 A), voltage and speed. |
| **SOP / SOP'** | The address of a PD message: SOP to the port partner, SOP' to a cable plug. |
| **VDM / SVID** | Vendor Defined Message, and the Standard or Vendor ID that names a protocol or vendor. |
| **Alt mode** | An extra function on the USB-C pins, such as DisplayPort. |
| **Hard reset** | A PD signal that drops the supply back to 5 V. |
| **QC, AFC, FCP, SCP, VOOC, UFCS** | Older and vendor fast-charge protocols that negotiate voltage on D+/D- (or, for UFCS, a separate data channel): Quick Charge, Adaptive Fast Charging, Fast Charge Protocol, Super Charge Protocol, VOOC flash charge, Universal Fast Charging Specification. See [`FASTCHARGE_PROTOCOLS.md`](protocols/FASTCHARGE_PROTOCOLS.md). |
| **Class B** | The QC voltage class that includes 20 V. |
| **Passive** | The K2 is not driving CC; it only measures and listens. |
| **Sink / Source** | The device that takes power, and the charger that gives it. |
| **Inline** | The K2 between a charger and a device. |
| **INA226 / INA228 / INA237** | The power monitor chips the firmware auto-detects (voltage, current, power). |

For charger-specific behaviour and quirks seen in testing: [`CHARGER_QUIRKS.md`](features/CHARGER_QUIRKS.md). For the build and architecture: [`ARCHITECTURE.md`](architecture/ARCHITECTURE.md).
