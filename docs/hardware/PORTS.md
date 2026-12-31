# K2 USB-C ports: per-port capability spec

Updated 2026-12-13: prose pass. 2026-12-31: closing the CC switches on a live contract.

What each of the K2's USB-C connections (top plug, bottom receptacle, left PC port) can do electrically and in
firmware. Written 2026-11-05.

Sources: our firmware (`src/pd/emk_spoof.cpp`, `src/drivers/fusb302.cpp`, `include/k2/drivers/pins.hpp`), hardware runs
2026-11-04/05 (`docs/features/CHARGER_QUIRKS.md`).

The per-combination ground truth (power, partners, cables, orientation, with a status per row) is
[`CONNECTION_MATRIX.md`](../features/CONNECTION_MATRIX.md); where this page disagrees with it, the matrix wins.

Evidence tags used below: **[measured]** hardware log or run, **[code]** our source, **[inferred]** reasoning with
no direct witness.

## Status: top-port e-marker spoof SOLVED (2026-11-06)

Verdict: PC13 puts an Ra of about 1 kOhm on CC1 (cc1 about 322 mV with the charger waiting and the K2
passive, as a real cable's Ra). With it high before Rd appears on CC2 alone, a source sees a sink plus a
powered cable, sends SOP' Discover Identity, and the armed e-marker spoof answers on the Rd line
[measured 2026-11-06].
- Recipe (Ra mode: `fusb302::ra_set(true)`, then `rd_for_run(true)`): PC13 high, then Rd on CC2 only. The e-marker scan is
  skipped (VCONN would fight the Ra), the spoof is armed, and the VCONN switches never close. Ra survives the units'
  detach/attach cycles until the run ends. `k2_remote pd-reread --ra on|off` is the manual route.
  - The mode refuses with a sink inline, in a contract, while busy, with a boot pin that reaches CC1 (OK key), or with
    VCONN applied. The K2's own self-hold contract of a pinned Rd does not count as a contract.
    `fusb302::ra_refusal()` names the reason and `emkra::refuse_footer` words it.
  - A PLUS pin (Rd on CC2 alone) is the very Rd this mode presents, so a charger-powered run may spoof. The Ra guard
    cannot judge a PLUS boot: PLUS pulls CC2 down, so the lines never both read Rp. It assumes a direct receptacle
    charger on the top plug.
  - Caveat: a charger that reads the cable at its attach (`cable-look-at-attach`) never sees an Ra raised by a K2 that
    boots from its VBUS. On a PLUS boot the spoof therefore reaches only a charger that looks later, unless the charger
    test plans a re-attach. In a re-attach the Rd drops for 30 ms with the Ra kept, the K2 dies in the VBUS dark, and
    the comeback boot answers the charger's fresh attach (`/rd.rec`, `k2/core/rd_comeback.hpp`). The lab ops for
    measuring this are `k2_remote pd-reread --pin N`, `--relook` and `--rd-glitch MS`.
- Evidence: Baseus 140 W run with the spoof armed passes "EPR fixed: 28 V, all pass" (28.28 V measured); the same trigger on the bottom/passive path negotiates 28 V 5 A.
- UI: one identity list, opened by the Spoof row of the charger test's Review. Its rows are OFF, the captured built-ins
  below (with their chip labels), then one row per saved clone in the e-marker library. The built-ins show even with an
  empty library. The chosen row has the solid square. OK on a row only selects it and arms nothing. OFF means no Ra and
  no spoof.
  - START (Review) takes two OKs. The first opens the confirm window and changes nothing. The second runs the Ra guard
    (a refusal opens the Refuse stage with nothing armed), arms the chosen identity, turns Ra mode on until the run ends
    and presents Rd. The wait for the charger is the last stage, and the run then starts by itself.
  - The last choice is the default and persists across power cycles in `/cable.cfg`. Review shows it as the "Spoof" row
    and the card header shows "SPOOF: <name>".
  - Port cable (`k2_remote pd attach --cable`, `core/port_cable.hpp`; seen on a Baseus 140W 2026-12-22): the same Ra
    mode as a property of the port, outside a test. The topology is not read first: a one-wire cable is seen once the Ra is up
    (`ra-on-the-cable-cc`) and drops it.
  - Remote: `k2_remote charger-cable [off|builtin|builtin:<id|name>|saved:N]` (CMD 0x0D; kind Builtin carries the
    built-in id in seq) and `ct_start.py --cable` (default off).
- Ra guard (`include/k2/pd/ra_guard.hpp`, host-tested in `tests/test_ra_guard.cpp`; built, not yet on hardware): the Ra
  spoof works only with a receptacle charger plugged DIRECTLY into the top plug (the charger then sees Ra + Rd = sink
  on a powered cable). Through a cable the single CC wire carries one Rp. On CC1 the charger sees an Ra alone ("cable,
  no sink") and never turns VBUS on. On CC2 it cannot see our Ra, and the e-marked cable answers SOP' itself.
  - Field report 2026-11-06: hub PD output, USB 3.2 C-to-C cable on the bottom port, a saved clone chosen. Nothing came
    up, and the K2 froze about 2 s in START and dropped back.
  - The guard therefore reads the topology BEFORE any Ra goes on (K2 passive, source waiting unattached) and
    classifies: Rp on both CC lines = direct receptacle (allowed); Rp on one line = cable (refused); none = no source
    (refused); no reading, not passive or VBUS up = unknown (allowed).
  - Thresholds [measured 2026-11-06]: Rp present at >= 2400 mV (a waiting charger shows Rp 3.2 to 3.3 V on both lines;
    idle CC2 net 1.7 V, Ra 0.3 V, idle CC1 0 V). "Already attached" means VBUS >= 1000 mV. The guard samples every
    100 ms into a peak window of 8 samples (~0.8 s), so a PLUS press that sags a line cannot turn a direct charger
    into a "cable".
  - Refusal: a full-width message ("Spoof needs the charger plugged in the K2 directly (top plug). Through a cable the
    cable itself answers.") with "Run with OFF" and "Cancel". BACK is Cancel and leaves the refusal on Review. The
    guard speaks on the SECOND OK (the first only opens the confirm window), still before anything is armed. OFF is
    always allowed. `ct_start.py --cable ...` prints the same text and exits 6 after cancelling the refusal.
- START wait (non-blocking): the second START OK with Rd needed (an identity, or a sink-less charger alone) used to
  block the main loop up to ~21 s (VBUS 5 to 10 s, caps 2 s, one Rd re-present). It is now the "Waiting for charger"
  stage, driven by `poll()`. `fusb302::service()` and the UI tick keep running, and the screen shows "Rd on Ns" and the
  VBUS reading. OK or BACK cancels the START and releases the Rd (remote stage name `waiting`, index 13). Because a
  press in that stage cancels, remote callers poll the stage and press OK only at `review` (`ct_start.py` does, twice).
  Waiting is the LAST stage before the tests. When it ends, the final preflight runs on the fresh reading and the run
  starts by itself with no third press. A refusal there lands on Review with the reason on the footer and a passive K2.
- Built-in cable identities (`k2::emrec::builtin_info`, `emarker spoof builtin:<id|name>`, spoof sub-command
  `[5, 3, id]`). All answer SOP' Discover Identity as PD spec rev 2 passive cables. Provenance: ids 1 and 4
  are captured from the user's cables 2026-11-06, id 2 from a Xiaomi-VID 0x2717 cable 2026-11-11 (every VDO word is
  byte-exact; id 1 is the set that passed EPR 28 V on the Baseus 140 W); id 0 is a synthetic generic 20 V 5 A cable.

  | id | Label | Names accepted by `emarker spoof` | Rating | In the dialog |
  |---|---|---|---|---|
  | 0 | generic 20V 5A | `generic` | 20 V 5 A, no EPR | no (remote only) |
  | 1 | EPR 50V 5A | `epr-50v`, `generic-epr` | 50 V 5 A, EPR | yes (default built-in) |
  | 2 | Xiaomi 6A | `xiaomi-6a`, `cuktech-6a`, `cuktech-240w` | 20 V 5 A, no EPR; VID 0x2717 | yes |
  | 3 | (retired alias of 4) | `oneplus-mag` | as id 4 | no |
  | 4 | OnePlus 100W | `oneplus` | 30 V 5 A | yes |

  Id 3 was a second capture of the OnePlus cable ("OnePlus 100W (mag)"). It duplicated id 4 (same VID, same ratings)
  and is retired. The id stays reserved so stored data keeps working: a remote `[5, 3, 3]`, a CHARGER_CABLE seq 3, an
  old `/cable.cfg` record or a journal-resumed run with 3 all read as id 4 (OnePlus 100W), and every reply, stored
  record and report card kind then carries 4. Ids are never renumbered.

  Ids 5, 6 and 7 were sniffed identities on test builds (5 the Xiaomi-VID cable whose words id 2 now carries, 6 a
  Xiaomi-VID EPR variant, 7 a Kowsi clone). Removed 2026-11-17, they read as id 1 wherever they arrive. Until
  2026-11-17 id 2 was "CUKTECH 6A", the CUKTECH bundled cable 0x2B01:0x4051 (50 V 5 A, EPR); those words are gone.
  While id 2 is armed, the K2 also answers the source's SOP' 0x27170104 cable-auth challenge (reply 0x27170204 + a
  4-word digest; the shape is inferred, not hardware-proven). `k2_remote mi-cable-auth` overrides the shape or turns
  the answer off until the next set or a reboot. No other identity answers the challenge.

  The OnePlus USB-C to USB-A SUPERVOOC cable has no e-marker (it gives no answer to Discover Identity in either
  orientation). Identifying an A-to-C SUPERVOOC cable is therefore out of scope, and id 4 is the e-marked USB-C to
  USB-C OnePlus cable only. The report card's cable kind records the built-in id (0 = saved clone).
- The investigation below (parked 2026-11-05) is kept for its evidence. Routes 0 to 3 are superseded.

Earlier verdict (2026-11-05, parked): with the chargers on hand (Baseus 140 W, CUKTECH 10/120 W), no software route
made a charger query the top captive plug's "cable" (SOP'), so the spoof had nothing to answer.
- Both chargers run cable discovery only after seeing Ra at attach. Baseus: EPR bit set, Enter_Failed data 2 (not
  VCONN source), VCONN_Swap Not_Supported. CUKTECH: no SOP' on a fresh attach, VCONN_Swap Accept then VBUS drop.
- No existing K2 configuration presented Ra, and an MCU-driven pull-down is unsafe (C3 below).

Routes considered at the time:
0. **Ra-only adapter (best route, needs a cheap part, no K2 change)** [inferred]. Use a male-to-female USB-C
   pass-through with VBUS, GND and CC straight through, and **1 kΩ from the male plug's B5 (VCONN) to GND**.
   B5 is not passed to the K2, and the adapter has no e-marker chip. Charger → adapter → K2 (top plug, or a
   dumb cable to the bottom port).
   - The charger sees Rd from the K2 plus Ra, so it becomes VCONN source (about 5 mA into the resistor).
     Its VCONN never reaches the K2's CC nets or ADC pins.
   - It then sends SOP' Discover Identity on the CC wire. The K2 spoof is the only responder, so there is
     no chip to collide with.
   - Risks: the spoof's reply timing and content are untested against a real charger, and the charger may
     re-query or use SOP''. The spoofed cable VDO must claim EPR, 50 V and 5 A.
1. Bottom port, CUKTECH + a cable known to have no e-marker, spoof armed. This settles the unlogged
   2026-11-04 "CUKTECH sent SOP', spoof answered" report and proves the spoof end to end.
2. TRIED 2026-11-05, no route: the keys cannot present Ra. Baseus on the top plug, K2 passive, polled
   with raw ADC and VBUS [measured]: at rest cc1 = cc2 = about 3.2 V (the
   3 A Rp). PLUS held about 5 s: CC2 steady 1.72 V, CC1 unchanged at 3.2 V, about 5.2 kOhm against the
   3 A Rp (330 uA), i.e. an Rd. The Baseus took it as a sink and raised VBUS to 5.12 V with no load, and
   fell back on release. OK held: no change on either net (minimum 3199 / 3200 mV). The earlier
   ~5.5 kOhm figure came from one tap with the K2's own Rd also on. An Rd gets a sink attach, never the
   cable query, so the top-port spoof still has no route short of a real Ra (route 3 below or an
   external Ra-only adapter).
3. Hardware: a switched ~1 kΩ Ra to GND on one CC net. This needs a board inspection first (ADC
   series resistor, switch rating).

## Connector gender

- **Top port: captive male USB-C plug** on the K2's own lead, the charger plugs into it directly, no
  intermediate cable. The "cable e-marker" the charger sees is whatever chip is in that captive plug.
- **Bottom port: female USB-C receptacle**, takes any cable; the charger sees that cable's e-marker.

The spoof rule below therefore applies with the captive top plug as the "cable" on the top port.

## Electrical identity of the two ports

Both USB-C ports are **electrically identical** from firmware's point of view:

- One port's CC pair maps to CC1, the other to CC2; the PC14/PC15 analog switch matrix
  (`pins.hpp:27-28`) routes the CC lines to the single FUSB302B [code]. **`active_cc` is not an orientation
  label** [measured 2026-11-05, top port]: it is whatever line the attach scan chose. With Rd on both lines
  a tie goes to CC1 by scan order (`include/k2/pd/pd_ccscan.hpp`, `detect_cc_orientation`) [code], and a reboot
  clears it. **Both CC pins of the top plug reach K2 nets**: an unattached charger's Rp shows on both,
  about 3.2 V each (Baseus 3208 mV, CUKTECH saturated at the 3.3 V ADC limit) [measured].
- **The FUSB302B's VBUSOK comparator does not see the bottom receptacle's VBUS** [measured 2026-11-11, NOVOO RG100 on
  the bottom receptacle, K2 sink contracts at 5.10 V and 19.96 V]: STATUS0 stayed 0x23 / 0x33 (COMP, BC_LVL) and the trace
  logged no VBUSOK change, while the power monitor read the full voltage.
  The chip's VBUS pin is not wired to this port's VBUS (top plug not checked). The power monitor is the only VBUS source
  of truth; VBUSOK stays an extra "VBUS present" sign in the CC and Ra probes (`cc_probe.hpp` `vbus_abort`), where a
  0 only removes one refusal reason, never adds one.
- PC13 is the VCONN supply control; used with `SWITCHES0` VCONN_CC1/2 to read a cable e-marker on the
  line that is not the active one [code]. Its physical function is not proven.
- **No firmware-controlled Ra path exists.** The FUSB302B can only pull down with Rd 5.1 kΩ (PDWN1/2); the
  PC13/14/15 pins only drive switch inputs, so no pin-mode setting makes a resistor on a CC net [code,
  `debug_cc_matrix`]. (Ra is about 1 kΩ, not 5.1 kΩ; older text in this repo called it 5.1 k.) The old
  claim that the 2026-11-04 `debug cc-matrix` sweep "verified" this is **withdrawn**: that sweep ran with
  SOP' receive (ENSOP1) off whenever Auto-CRC was on, so it could not have seen a charger SOP' request
  (see "Blind-receiver bug" below). It proved nothing either way.

### Blind-receiver bug (found and fixed 2026-11-05, k2/emk-top-port)

Before 2026-11-05, with Auto-CRC on, CONTROL1 had ENSOP1 clear even while the spoof hook was armed [code;
fixed in `636bdd3`, merged as `fa36a8e`: `pd_phy::control1(auto_crc, sop_prime)` sets bit 0 while a hook is
armed]. Every earlier "spoof requests=0" result from an *active sink* is therefore blind: the
2026-11-04 cc-matrix sweep (`9cbaa2a`) and the Baseus runs of build `e1692fa`. Passive sniffing had ENSOP1
on and is unaffected. New runs (c1..c4, build after the fix) show `CONTROL1 <= 0x05 ENSOP1` while a
contract is held [measured].

## Can we spoof the e-marker? Only in response, and only if the charger asks

The spoof responder is **port-agnostic** (`emk_spoof::on_sop_prime`, hooked for every received
SOP' frame on the attached line) [code]. It fires when a **charger-initiated SOP' Discover
Identity REQ** arrives on the active CC line.

A source sends SOP' Discover Identity only if, at attach, it saw **Ra** on the pin that is not Rd and
applied VCONN there [inferred from the Type-C rules; consistent with every observation below].

| What the charger sees between it and the K2 | Charger sends SOP' to K2? | Spoof fires? |
| :--- | :--- | :--- |
| Dumb: top captive plug, no Ra on its second CC pin | **No** [measured: Baseus, CUKTECH, fresh Rd attach, spoof armed, ENSOP1 on] | No |
| Real e-marked cable on the bottom port | The charger queries the cable chip; whether the K2 also hears it on the shared CC wire is **not tested** with the fixed receiver | Unknown |
| Bottom port + cable, PLUS/OK-held boot (2026-11-04 note) | Reported yes (CUKTECH), log not retained, cable type not recorded, not reproduced | Reported yes |

So the earlier table row "Dumb ... Yes, on re-attach (observed CUKTECH)" is **not established**. The one report rests
on a note whose evidence was not kept (`bc4d78a`, "PLUS/OK boot both engage a CC resistor"), and on the top port the same
charger was silent in the 2026-11-05 runs. Both can be true if the PLUS/OK key coupling (below) produces an Ra-like
level at attach, or if the cable used then was e-marked. Neither is shown.

### Top-port results, 2026-11-05 (post-fix receiver) [measured]

- **Baseus 140 W** (top plug): PDO1 has the EPR bit; EPR_Mode Enter -> Enter_Acknowledged, then
  **Enter_Failed data 2** (source failed to become VCONN source). VCONN_Swap -> **Not_Supported**. No SOP'
  at any time. So the charger *wants* to see the cable (EPR needs a VCONN-powered cable check) but there is
  no cable chip and the K2 refuses/cannot take the VCONN role.
- **CUKTECH 10/120 W** (top plug): Source_Caps max 20 V 3 A (PDO1 5 V 3 A ... PDO5 20 V 3 A, PPS 5-11 V,
  PPS 5-20 V 3 A, both power-limited) while its SCEDB PDP is 120 W. A fresh Rd attach with the spoof armed
  gave **no SOP'** (`c4-replug`, ENSOP1 on, Request 1.8 ms after caps). VCONN_Swap -> **Accept**; the K2
  then put VCONN on the non-active net (`SWITCHES0=0x25`, PC13 on). Within ~3 ms the charger's CC level
  dropped (BC_LVL 1) and VBUS fell to 0 within ~320 ms with no Hard Reset message; a later re-attach
  recovered. See "C3" for what this implies.

### Baseus 140 W on the top captive plug, earlier entry (2026-11-05, build e1692fa), corrected

Spoof armed (saved cable 1 USB4G3-240W, then builtin `generic-epr`), then each provocation tried: plug-in, Hard Reset
(`pd reset`), Get_Caps reread (`pd-reread`), `debug detach`/`attach`, `debug cc-matrix` CC pulses (both orientations,
0.3-1.5 s low), and a full QC2+QC3 run. Result every time: spoof requests=0, replies=0. **That run was blind** (ENSOP1
off under Auto-CRC), so it does not show that the charger stayed silent. The post-fix runs above do.
- Its caps list of 6 PDOs (5/9/12/15/20 V 3 A + PPS 3.3-11 V 3 A) holds no EPR PDOs in the SPR capability list. The
  old wording "no EPR" was wrong: the charger sets the EPR bit in PDO1 and offers EPR (28 V 5 A, PDO8) over a path where
  the cable satisfies it (`docs/features/CHARGER_QUIRKS.md`, Baseus 140W).
- 28 V is reached when the charger accepts the cable check. With the captive plug it answers Enter_Failed data 2.
- QC2/QC3 over D+/D- pass at 5/9/12 V and leave the PD caps unchanged. Report card 28 (v5) records the cable block as not
  observed, default limit 20000 mV / 3000 mA.

## C3: Ra on the plug's second CC pin — safety and feasibility study (2026-11-05)

Goal: make the charger see Ra on the pin that is not Rd at attach, so it applies VCONN and asks the
"cable" (the K2) for SOP' Discover Identity, which the spoof answers. No schematic exists; every
component value below is therefore **[inferred]** unless tagged.

### Q1. What is on each CC net

- FUSB302B CC1/CC2 pins sit behind the PC14 (CC1) / PC15 (CC2) analog switches, high = closed; PC13
  `cc_vconn_gnd` is the VCONN supply control, our code drives it high for "VCONN on" [code,
  `fusb302.cpp:153-157`]. PC13..15 are the CC/VCONN switches: wrong levels disconnect or short
  the CC path; PC13's physical function is unproven. Switch part and voltage rating: unknown; it passes the
  K2's own VCONN, so it is at least rated for that (below).
- MCU: ADC1 channel 4 = **PA4 = CC1**, channel 5 = **PA5 = CC2**, 12-bit, full scale 3.3 V, converted
  `raw * 3300 / 4096` [code, `adc_calc.hpp:20`, `fusb302.cpp` `cc_net_mv`]. **No divider**: an attached Rd line reads about
  1.57-1.58 V = 330 µA x 5.1 kΩ [measured, c1]. A net can read at or above full scale (CUKTECH Rp raw 4092,
  3294 mV) [measured], so the ADC cannot show anything above 3.3 V. A series resistor in front of the pin
  cannot be ruled in or out.
- Which side of the switches the ADC taps is **not established**: all hardware runs had both switches closed
  (mask 3); the mask-0 data of the 2026-11-04 sweep was not retained.
  Consequence for the UI: the Who's attached page's port-aware empty-state hints ("top plug" / "via cable") are a
  **passive** classification of the Rp level on the two CC lines (`raguard::classify`; Rp >= 2400 mV on both =
  direct receptacle, on one = single-CC cable; Unknown unless passive and VBUS < 1000 mV). They are the likely
  reading of that pattern, not proof of which physical port or side is sensed, and the hint never drives an
  active CC operation.
- PA0 aux (ADC channel 0) sits behind an 11:1 divider and reads about 5.02 V: a 5 V board rail, the likely
  VCONN source [measured value, inferred role].
- PLUS (PA13) is hard-wired to the CC2 net; see "Known port-specific quirk".

### Q2. Voltage on a net during a VCONN event

- Our e-marker read: 5 V VCONN through `PC13=1`, `PC14/PC15` and `Switches0` VCONN_CC1/2 onto the
  non-active CC pin [code]. Bounds what the net tolerates: about 5 V from the board's own source.
- Our K2 did the same in the CUKTECH VCONN_Swap run (`SWITCHES0=0x25 PDWN1 MEAS_CC1 VCONN_CC2`, PC13 on)
  [measured, c4/s5]. The ADC read **3292-3294 mV** on that net before and after, i.e. at its ceiling,
  so the actual voltage is **unobservable** with this ADC [measured]. No K2 fault or reset shows in the
  dump [measured].
- Not 3.3 V: our reader uses a 5 V supply [code]; the CUKTECH reacted within 3 ms as if the
  net had risen above its own Rp level [measured, inferred cause].

### Q3. Risk if a charger puts 5 V VCONN onto the K2 net

- **FUSB302 pin and analog switch**: the same pin and switch carry the K2's own 5 V VCONN [code], so
  a 5 V source is within what they already see [inferred]. Charger VCONN is 4.75-5.5 V class [inferred]; a
  few hundred mV above our own rail is the unquantified margin.
- **MCU PA4/PA5**: analog mode, VDDA 3.3 V. 5 V is above the usual "VDD + 0.3 V" absolute rating, so the
  pin would conduct through its clamp diodes. Injection current = (5 V - ~3.6 V) / (series R + source
  impedance); with no series R evidenced it is limited only by the charger's VCONN current limit. The K2
  already exposes the pin to its own VCONN with no recorded damage [measured, one run], so the risk is
  real but already taken, not new [inferred].
- **Back-feed**: a charger-applied 5 V onto the net could reach the K2's VCONN source through the
  FUSB302 VCONN switch's body path [inferred]; consequence unknown.
- **Charger side, Ra about 1 kΩ**: 5 V / 1 kΩ = 5 mA, normal and far below a VCONN current limit
  (typically hundreds of mA) [inferred]. **Hard short**: OCP trips; the port shuts, VBUS drops, a replug or
  re-attach recovers [inferred; the CUKTECH VCONN event is the nearest evidence: BC_LVL 1 within 3 ms, VBUS
  0 within ~320 ms, no Hard Reset, recovered on re-attach, measured].

### Q4. Does any existing configuration present Ra-like load (< ~0.8 V at 3 A Rp)?

- **Matrix / pin modes: no.** The sweep logs (13 combos) are gone and it was blind, but by construction
  PC13/14/15 are control inputs of switches; changing their pin mode (including InPull-down) loads the
  control line and creates no resistor on a CC net [code, `debug_cc_matrix`].
- **PDWN1/2**: Rd 5.1 kΩ on a line, 1.68 V at 3 A Rp. Rd on both lines is a debug-accessory pattern, not
  Rd + Ra [code, inferred].
- **PLUS key (CC2 only)**: pressed with an Apple 60 W attached (1.5 A Rp, BC_LVL 2 before), CC2 sagged to
  477 mV (BC_LVL 1) [measured, `docs/features/CHARGER_QUIRKS.md`]. With a 180 µA source that is Rd || R = 2.65 kΩ,
  so the key's coupling is roughly 5.5 kΩ [inferred from one number], an extra Rd-class pull-down, **not
  1 kΩ**. Alone in parallel with PDWN2 it gives about 2.7 kΩ = 0.88 V at 330 µA, just above the Ra band
  of a 3 A source, so not a dependable Ra. A K2 held-PLUS boot on the bottom port stays powered "only while
  PLUS is held, with or without our Rd" [measured 2026-11-04], so
  the coupling is itself a pull-down the charger accepts as a sink.
- **OK key (CC1)**: the 2026-11-04 note says OK-boot also "engages a CC resistor"; no measurement kept.
- **MCU pin as pull-down** (PA4/PA5 output low): a hard low is below vRa so a source would read Ra, but it
  is a 25-50 Ω driver: 5 V VCONN would push ~100-200 mA into a pin rated for tens of mA [inferred]. Rejected.

### Q5. Verdict and test proposal

- **Any MCU-driven Ra: unsafe**, and with no resistive Ra not useful.
- **C3 as written (Ra from the existing hardware): not available**. No configuration presents a defined
  ~1 kΩ; a real Ra would be a board change (1 kΩ ±20 % to ground on the plug's second CC pin).
- **PLUS/OK key-assisted attach: safe with conditions, outcome unknown.** It creates no electrical state the
  board has not already had: PLUS-boot attach is a normal boot path and was run on
  2026-11-04 without damage. What is open is only whether the charger classifies ~0.9 V on the second pin as
  Ra. Conditions: (1) charger alone on the plug, no phone or laptop on the other port, no load; (2) K2 powered
  from the HID port (C-to-A) or the charger itself, not both; (3) Rd on **one** line only, the other pin left
  to the key coupling; (4) stop on any VBUS drop below 4 V for more than 100 ms, or any BC_LVL on the Rd
  line other than the Rp level; (5) CUKTECH only first (known recovery), never a charger that has latched
  off before; (6) no `fault`, no VCONN from our side during the test (swap refuse stays on).

Proposed sequence (a proposal; no device was used):

1. Boot in passive inline mode; arm the spoof (saved id 5 or builtin `generic-epr`), ENSOP1/ENSOP2 on with
   Auto-CRC on (post-fix receiver), `vconn` state forced `off`.
2. Pre-arm **before attach**: FUSB302 `SWITCHES0 = 0x02` (PDWN2 only), CC
   switches mask 3, PC13 low. Black Box trigger on the first received SOP'.
3. User holds PLUS, then plugs the top plug into the charger; release after 5 s.
4. Log lines: `[CCATT]` with BC_LVL/ADC raw for both lines at +1, +10, +100, +500 ms after attach; the
   `SWITCHES0/1`, `CONTROL1` values; count of SOP' RX and the first Source_Capabilities time; `[VCONN]`
   marks if any.
5. Pass: a charger-initiated SOP' Discover Identity is received and answered, VBUS stays up. Fail: no SOP'
   within 3 s, then record both nets' mV. Abort: condition 4.
6. Repeat once with OK held and Rd on CC1 (`0x01`); then record the null result in
   `docs/features/CHARGER_QUIRKS.md` so the question is closed.

Unknowns only a schematic or a probe on the board can close: series resistor in front of PA4/PA5, which
side of PC14/PC15 the ADC taps, the analog switch's rating, the PLUS coupling resistance, whether PC13
selects a 5 V source or ground.

## The CC front end: what the code states and what the numbers imply (2026-11-11)

`debug cc-probe` below is in a `K2_DIAG_CMDS=1` build only since 2026-12-29 (the shipping image answers UnknownCmd).

Written before the silent-cable-chip probe (`include/k2/pd/ra_probe.hpp`). Each line is tagged **[code]** (stated by the
source, file:line given), **[measured]** (a hardware number from the 2026-11-11 cable runs, bottom port, no charger) or **[inferred]**.

**Pins and switches**
- PC13 `cc_vconn_gnd`, PC14 `cc1_switch`, PC15 `cc2_switch` are push-pull outputs (`include/k2/drivers/pins.hpp:28-30`). PC14/PC15 high =
  the analog switch to the FUSB302's CC1/CC2 pin closed [code]. `cc_switches()` writes all three (`src/drivers/fusb302.cpp:258`);
  PC13 follows `emkra::pc13_high(vconn, g_ra)` (`include/k2/pd/emk_ra.hpp`) [code].
- PC13 high is a ~1 kohm Ra to ground on the CC1 net (a waiting charger's CC1 fell to ~322 mV, 2026-11-06; `emk_ra.hpp:4-8`), not a VCONN
  supply switch [measured]. The 2026-11-11 runs showed it again (the old "rail that is off" wording in `include/k2/pd/cc_probe.hpp` is
  corrected): 2.87 V appeared on a bare CC1 with PC13 **low** and only the chip's VCONN_CC1 bit (0x10) set, so the chip's own VCONN
  switch reaches the pin whatever PC13 does [measured].
- The alone e-marker scan drives PC13 **high** (`include/k2/pd/emk_attached.hpp:43-52`, `p.pc13` stays true when alone), so CC1 also
  carries that ~1 kohm Ra during the scan: in orientation B (VCONN on CC1) it is a second load beside the cable's, in orientation A
  (BMC on CC1) the cable's reply is loaded by it [inferred]. The silent-chip probe runs with PC13 low, the condition of every
  number below. Whether the scan answers more cables with PC13 low is untested.
- Which side of PC14/PC15 the ADC taps is still not established (C3 above). The VCONN numbers below were taken with
  `cc-probe --pc 0` (PC13, PC14 and PC15 all low) and still reached the net the ADC reads and the cable on it, so the VCONN path and the
  ADC tap are not behind the PC14/PC15 switches the way the C3 text assumes [measured]; why is open. The probe takes the PC14/PC15
  levels of its VCONN phases from one named constant so a run can repeat the measurement with both closed (`--pc`).

**The ADC**
- ADC1 channel 4 = PA4 = CC1, channel 5 = PA5 = CC2 (`include/k2/drivers/adc_calc.hpp:23`), 12 bit, 239.5-cycle sample time
  (`src/drivers/adc.cpp:104`), no divider: millivolts = raw * 3300 / 4096 (`src/drivers/fusb302.cpp:1819-1824`). The range ends at
  3.3 V: an open Rp reads 3294 mV [code, measured]. The comment at `fusb302.cpp:1819` expects a 5 V VCONN to read "at the rail";
  it reads 2.87 V instead [measured], so the VCONN pin is not the 5 V board rail straight [inferred].
- `adc::latest_cc()` returns the newest finished sweep of the DMA ring, available 15 ms after the ADC started
  (`src/drivers/adc.cpp:173`): a sample 2 ms after a switch change can be the sweep that finished before the change. The
  probe's 2 ms sample is therefore a transient and the 10 and 100 ms ones are the settled values [code].

**Where the CC2 idle level (1.67-1.71 V) comes from**
- The PLUS key (PA13) is hard-wired to the CC2 net. The ~1.7 V on an unplugged CC2 is that net's own bias, not the K2's measure, pull-up
  or Rd (`docs/features/CHARGER_QUIRKS.md`, "PLUS key is coupled to CC2", the 2026-11-10 bullet) [measured]. CC1 has no such net and idles at
  6-9 mV [measured]. A chipless C-to-C cable moves it only to 1.67-1.675 V [measured].
- Holding PLUS pulls an unplugged CC2 hard low (~2 mV) [measured], which fakes the CC2 idle collapse a cable chip's pull-down also
  causes. The classifier therefore also needs the VCONN sign: a ~5 kohm-class PLUS coupling barely loads the source (~45 mV), a cable's ~1 kohm
  Ra pulls the driven line to ~2.64 V (225 mV on CC1, ~630 mV on CC2) [the PLUS load inferred, the cable loads measured].
- The firmware leaves the level alone on purpose: by level it cannot be told from a 3 A Rp over a sink's Rd
  (`include/k2/pd/pd_ccscan.hpp:82-98`: the 0.2-2.0 V Rd window holds both) [code].

**Is `active_cc = 2` on an empty port a defect?**
- No: it is the known "dark attach". `detect_cc_orientation()` (`src/drivers/fusb302.cpp:604`) compares each line with the 210 mV MDAC
  threshold; the CC2 bias is above it and below the 2.6 V VCONN level the scan excludes (`:633-641`), so CC2 is chosen (`:651`) and
  `apply_cc_choice` latches it [code]. With VBUS dark the idle wake releases it after `kDarkAttachMs` = 3 s
  (`pd_rdseek.hpp:31`, `:247`) [code].
- It is not a small safe fix. Filtering the level would also drop a real 3 A Rp over a sink's Rd (the same level), and the "waiting
  charger" logic and the idle wake read the same latch. `cc-probe` refuses on it only because `Refusal::Attached` is
  `g_active_cc != 0` (`include/k2/pd/cc_probe.hpp:82`). The silent-chip probe has its own guards (no contract, no inline sink, no Rd,
  no line at an Rp level, VBUS < 1 V) and does not look at `g_active_cc`. Reported, not changed.

**What the VCONN source looks like from the pin**
- Measured 2026-11-11 (build 1.0.0-509, `emarker probe --json`, each cable alone in the bottom port; raw counts in
  `tests/test_ra_class.cpp`), in mV at 10 and 100 ms:

  | Line under VCONN | no pull-down (empty port, chipless cable) | cable pull-down on that line |
  |---|---|---|
  | CC1 | 2868-2871 | 2640-2644 (Baseus), 2644 rising to 2683 over 100 ms (CUKTECH) |
  | CC2 | 3268-3283 | 2641-2643 (Baseus) |

  So a bare CC1 and a bare CC2 read different levels (the CC2 net has its own bias network); a cable's Ra pulls either to ~2.64 V.
  The idle levels: CC1 0-11 mV, CC2 1635-1712 mV, or 0 mV with a chip's pull-down on CC2.
- The line that is not driven moves too: with VCONN on CC1 the undriven CC2 read 3278 (Baseus, chip on CC1), 0 (Baseus, chip on CC2),
  3268-3283 (no chip) and 1255-1264 mV (CUKTECH, chip on CC1). That is a property of the cable's chip, not a level to judge by; the
  classifier never reads the undriven line (`include/k2/pd/ra_class.hpp`).
- With a source resistance Rs and an Ra of ~1 kohm: a CC1 that drops from 2.87 V to 2.645 V gives Rs ~ 85 ohm; a CC2 that drops from
  3.27 V to 2.64 V gives ~ 240 ohm, so the two lines are not the same source behind one resistance [inferred]. The fitted thresholds
  (CC1 2775 mV, CC2 2960 mV, idle CC2 collapse 400 mV) and their margins are in `ra_class.hpp`.

## Per-port capability table (identical for top and bottom)

| Capability | Top port | Bottom port | Notes |
| :--- | :--- | :--- | :--- |
| PD sink (Rd presented, trigger/requests) | yes | yes | Boot modes: PLUS held = Rd on CC2, OK held = Rd on CC1; run START presents Rd on the Rp line |
| PD passive sniffing | yes | yes | FUSB302 on the active line |
| E-marker read (SOP'/SOP'' interrogation) | yes | yes | VCONN on the inactive CC (PC13). SOP'' is received (CONTROL1 0x67 for the whole read) but never answered. |
| Cable sniff (charger's own SOP' exchange, no VCONN) | untested | untested | S7 built the counters-free measurement: `pd_trace.py live` shows every Rx with its SOP kind. To measure: charger -> e-marked EPR cable -> K2 passive inline -> laptop, `pd_trace.py live` from before plug-in to 10 s after VBUS; count (a) SOP' Discover Identity REQs, (b) SOP' ACKs with the cable's ID header, (c) SOP'' frames; replace "untested" with the answers |
| E-marker spoof | yes | yes | Only in response to a charger SOP'; on the top plug none seen (see above) |
| QC2/QC3/AFC/FCP/SCP/VOOC on D+/D- | yes | yes | `dpdm` switch network |
| VBUS/current measure | yes | yes | INA226 (36 V ceiling) / INA228/237 (48 V) |
| Test load | yes | yes | PA8 PWM, device-wide |
| Present Ra to a charger (provoke SOP', act as e-marker uninvited) | yes (PC13 = Ra on CC1, Rd on CC2) | untested; **inline (charger on this port, a device on the other): no**, the Ra would sit across the live CC wire or on a VCONN net a chipless cable does not carry (the interrogation spoof only answers a query, it cannot provoke one) | Superseded: the old "no firmware path" is disproven by the working Ra mode and the top-plug spoof (2026-11-06); see `CONNECTION_MATRIX.md` rows H3, H4, H21 and exception X7 |
| Present Rp | no | no | FUSB302 pull-up path not used |

## Known port-specific quirk

- The **PLUS button (PA13) is galvanically coupled to the CC2 net**, presses pull CC2 toward 0 V
  (hard low unplugged, ~480-660 mV sag with a charger attached). Runtime firmware has no PLUS-to-CC
  logic; CC2 readings glitch on every PLUS press (details + measurements: `docs/features/CHARGER_QUIRKS.md`,
  "PLUS key is coupled to CC2"). CC1 is unaffected.

## Hardware findings: PB13, PB15, PC14/PC15, VCONN, and Baseus 140W CC detach (2026-12-06/07)

- **`PB13` must stay low (`OutPp50`)**: driving `PB13` high at boot biases `D+`, `D-`, `CC1`, and `CC2` up to ~1.71–1.99 V (`dp`/`dm`/`cc1`/`cc2`), triggering false `active_cc=1`, false `wake-sniff`, and probe refusals (`emarker probe`, `cc-probe`, pull-down probe) with no e-marker read benefit.
- **`PB15` high + `PC14`/`PC15` `Mode::Analog` standalone VCONN boost**: during standalone (`!attached`) VCONN e-marker scans, the firmware
  drives `PB15` high (`OutPp50`) and floats `PC14`/`PC15` (`Mode::Analog`). The 3.3 V push-pull drivers then stop clamping the CC switch
  gates, and the measured VCONN rises by `+405 mV` (`VCONN_CC2` `2.64 V -> 3.04 V` (`cc2_raw=3775`), `VCONN_CC1` `2.87 V -> 3.28 V`
  (`cc1_raw=4067`)). Driving `PC14`/`PC15` push-pull low disconnects the FUSB302 from CC and causes `SOP' RETRYFAIL`.
- **The `PB15` boost has no effect on an attached read** (2026-12-07, build `92f711a9` with the boost forced on for `plan.attached`, Baseus 140W + `CONVPOWER` 240W cable, K2 on HID, `pd attach 5000`): `sw0=0x1A` (VCONN on CC1, Rd on CC2) still got `SOP' RETRYFAIL` on all 3 variants, the same as without it. The CC cycle then read the cable as before. The boost stays standalone only.
- **`systick::delay_ms()` cause**: `delay_us()` (0x08054584, wait-state flash) is a 60-iterations-per-us nop loop, and `delay_ms()` runs `usb::service()` and two hooks after every 1000 us. The earlier measurement was `delay_ms(1)` ~2.7 ms (2026-11-13, `fusb302.cpp` inline TX wait). This is no regression, because `delay_us` was never in the zero-wait block.
- **Standalone `Ra`-on-`CC2` `SOP' RETRYFAIL` checks**: on `CONVPOWER` (`315C:0000`) 240W, `ra-probe` (`0x44`/`0x88`) measured `cc1_st0=0x23 cc2_st0=0x01` (`Ra` on `CC2`) with the cable plugged in and `0x23/0x23` unplugged, which confirms `Ra` is the cable and no board load. On hardware, `SWITCHES0=0x65` (`PU_EN1|PDWN1`, `180 uA`), `PC14`/`PC15` push-pull low, `PB13` high, and `POWER=0x07` / `CONTROL3=0x06` / `CONTROL1=0x03` / `RESET=0x03` all still returned `SOP' RETRYFAIL` standalone. A scope or logic-analyzer capture on `CC1`/`CC2` is required to go further.
- **`systick::delay_ms()` vs `systick::millis()` timing**: blocking `systick::delay_ms()` runs ~5.25x longer than nominal (`delay_ms(300)` held CC open for ~1.58 s real time). `fusb302::cc_open()` now times the open window with `systick::millis()` on target builds.
- **Baseus 140W (`Rp = 3.0 A`, `vOPEN = 2.60 V`) detach thresholds (`131cff7b`)**:
  - `rd_glitch` (`SWITCHES0 = 0`, `PC14`/`PC15` closed) at `30 ms`, `60 ms`, and `150 ms`: VBUS remained `4996..5003 mV` (`0 ms` below 4 V), no detach.
  - `cc_open(50)` (`PC14`/`PC15` open for 50 real ms): `CC2` rose to `3143 mV`, but VBUS remained `4996..5004 mV`, no detach.
  - `cc_open(300)` (`PC14`/`PC15` open for 300 real ms): cleanly dropped VBUS `5000 -> 0 mV` (`63590 -> 63909 ms`), re-attached (`64213 ms`), and decoded `SOP'` (`64336 ms`: `CONVPOWER` `315C:0000` `50 V 5 A 240 W`).
- **Closing `PC14`/`PC15` on a live contract does not disturb it**, with `SWITCHES0` 0 and `PC13` low: every plain boot of an inline K2 does it.
  Two reboots of a 48 V K2 with a charger and a device on it (2026-12-22, 20.0 V 2.86 A and 20.07 V 0.75 A): the path opens at the start of the boot and closes at
  365 ms, the scan then measures. VBUS samples every 50 ms stayed within 20.005 to 20.02 V and 20.065 to 20.07 V, the load did not change, and no Hard Reset
  and no new offer came in the next 5 s. CC1/CC2 on the connector are the charger's and the device's own; the switches only join the FUSB302 to them.
- **Self-powered comeback & `+`-key port-side `Rd` constraint**:
  - The `+` button connects a 5.1 kΩ `Rd` pull-down directly on the USB-C port side of `PC14`/`PC15`, so opening `PC14`/`PC15` cannot detach a charger while `+` is held down.
  - The K2 has no unpowered hardware `Rd`. Once Baseus 140W drops VBUS to `0 V` and enters `Unattached.SRC`, the K2 stays off until `+` is pressed. Cold `Mode::Plus` boots consume any saved `IntentKind::EmarkerRead` marker, arm `attach_sniff`, and land on **Connection → Cable** with the decoded cable (`131cff7b`).
