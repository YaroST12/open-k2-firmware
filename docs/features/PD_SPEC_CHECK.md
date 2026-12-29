# PD Spec Check

**Build: `K2_PDSPEC=1`** (the default since 2026-11-19). `make docker-build K2_PDSPEC=0` leaves it out (`include/k2/core/build_config.h`). The host tests always build it.

**Opt-in: `K2_SPECROWS=1`** (needs `K2_PDSPEC=1`; off by default since 2026-11-17) adds the engine's per-transition rows and the remote `0x0B [8]` form. The Tools > PD Spec page does not read the rows (its Results are the summary table), so the form now answers total 0. The host tests run both ways (`make test`, `make test-specrows`).

Updated 2026-12-13: prose pass
Updated 2026-12-19: PD Spec runs alone (no "Then PD Spec" chain); the PPS and AVS sweeps live only here; page name Validate PD Spec
Updated 2026-12-28: INA237 K2s capture single conversions, as the INA226
Updated 2026-12-29: a missing PS_RDY counts on setup moves too; the settle is judged on a longer mean; a caution when the charger never asks the cable

PD Spec Check runs a no-load pass of spec checks over the attached PD charger.
- It steps the charger through every pair of its fixed levels, up and down.
- It sweeps the PPS and SPR AVS outputs: PPS 20 / 100 / 500 mV steps, AVS 100 / 500 / 1000 mV, then the slams from the window's minimum to its maximum and back.
- It asks Get_PPS_Status and lets the PPS and EPR keep-alives lapse.
- It sends a Hard Reset and takes its Rd away.
- It judges what VBUS and the charger's messages did against the USB PD timing and voltage limits.

Each check ends as pass, fail or skip (with the reason). The run gets a penalty score, **0 = ideal**. The tool grew out of PD Stress (appendix below), which renegotiated hard and counted events. PD Spec Check is polite and judges every measurement against a named limit.

Source of truth: `include/k2/pdspec/` (`plan.hpp` the levels and the walk, `analyze.hpp` the capture analysis, `engine.hpp` the
state machine over an `Env` seam, `result.hpp` the checks, limits, weights and the result blob), the limits in
`include/k2/pd/pd_spec_timing.hpp`, the session glue `include/k2/ui/pd_spec_session.hpp` + `src/ui/ui_pdspec.cpp`, the tool's check list and card section
`include/k2/chargertest/spec_tool.hpp` + `spec_section.hpp`, the page `include/k2/ui/ui_pdspec_page.hpp` + `src/ui/ui_pdspec_page.cpp`, the host side
`tools/pd_spec.py`, `tools/pdspec_blob.py` and `k2_remote pd-spec`. On the K2 the checks are **Tools > PD Spec** (its own page since
2026-11-28; "Use" below). The charger test's Deep level no longer runs them.

## What it is and is not

- In-protocol only.
  - Every Request goes through the sink's own guards (TX-OK gate, one Request at a time, the monitor ceiling). It asks only for advertised levels, with no more current than advertised.
  - The keep-alive checks stop sending a keep-alive the source asked for. The spec allows a sink to do that, and the source answers with a Hard Reset. The sink bounds that silence itself.
- No load. The run draws nothing from the output. A current above 100 mA for 5 polls stops the run ("load on the output").
- Not a certification tool.
  - The figures are the K2's own measurements from its power monitor and the transition capture. Live readings come from a
    16-sample average (4.5 ms on an INA226, 4.8 ms on an INA237). A capture takes single conversions (a value every 0.28 /
    0.30 ms) and reads one about every 1 ms.
  - Every timed value carries the uncertainty of its sample spacing. A measurement fails only when the whole bracket lies outside the limit.
- One run owns the link. The tool refuses to start while another tool holds the ports.

## Families and checks

A run goes through the families in this order. The operator picks any subset (Setup on the K2, `--families` on the host). A family left out reads "not selected". Every family ends back at a 5 V contract.

| Family | What the K2 does | Checks |
|---|---|---|
| Transitions | One walk over every ordered pair of fixed levels, starting and ending at 5 V (an Euler circuit: 4 levels give 12 steps, 7 give 42, at most 8 levels and 56 steps). EPR fixed levels at or below the monitor ceiling join with the cable proof | `accept_time` `ps_rdy_time` `src_start` `ps_rdy_early` `ps_rdy_low` `rise_time` `fall_time` `overshoot` `accuracy` |
| PPS/AVS | Per SPR PPS and SPR AVS APDO (at most 4 windows): one pass per step size and one of slams. Each pass runs from the window's minimum up to its maximum and back down (see "Programmable sweep" below). A PPS pass asks Get_PPS_Status at its top and at its end. Then the probes run (see "Probes") | `pps_monotonic` `pps_accuracy` `pps_settle` `pps_band` `pps_ps_rdy` `pps_rdy_spec` `pps_overshoot` `pps_transient` `pps_track` `pps_status` `pps_status_time` `pps_stable` `pps_gain` `pps_step` `pps_range` `pps_rdy_early` `pps_toggle` `pps_backlash`; the `avs_*` set (no status); `apdo_entry` `apdo_handoff` |
| PPS timeout | a PPS contract with the sink's re-Request held back: when does the source Hard Reset | `pps_keepalive` |
| EPR timeout | EPR mode with the sink's EPR_KeepAlive held back (needs EPR, the cable proof and an EPR fixed level at or below the ceiling, from the live list or the EPR list the run asks for; "no EPR proof" = no EPR cable, "no EPR" = no list or no level under the ceiling) | `epr_keepalive` |
| Hard Reset | the K2 sends a Hard Reset from the top fixed level and follows VBUS down, dark, back up and the first capabilities | `hr_safe0v` `hr_recover` `hr_turn_on` `hr_caps` |
| Detach | the K2 takes its Rd away at the top fixed level, follows VBUS to 0 V, puts Rd back and waits for a 5 V contract | `detach_safe0v` `reattach` `reattach_caps` |

`source_reset` runs over the whole run and counts each time the source dropped the link unasked, outside a keep-alive wait:
- a Hard Reset sent by the source where none was due (the K2's own Hard Reset is not counted);
- an accepted contract dropped with no Hard Reset from either side: VBUS goes under vSafe0V and the source comes back by itself
  (`latch-off-low-pps` in [CHARGER_QUIRKS](CHARGER_QUIRKS.md)). A source that stays dark reads as an unplug: the run ends with
  "source did not come back" and nothing is counted.

A fixed or EPR family it hits ends there; the PPS/AVS family resumes first (see "Resume after a reset"). The run goes on once the
source is back at 5 V. The cell says where: `a` bits 0-3 the PDO, bit 4 the level is past 25.5 V, bit 5 VBUS cut without a Hard
Reset (sticky over the run), bit 7 the family or probe stage ended there, so what it had left was not run; `b` the level asked for in
100 mV (a fixed PDO: its voltage). The last loss is named, except that one which ended something stays over later ones that did not.
The reports read `PDO 6 3.3 V, VBUS cut, 3 times, rest not run`, the K2 toast `3x cut 3.3V, rest not run`. A run saved before has
`a` = 0 and shows the count alone.

### Keys and ids

Each check has a key and a wire id (`kDefs` in `result.hpp`, the one table the web and the host tools are generated from:
`make web-sync`, `tools/pdspec_blob.py`). The key is a family letter and a number spaced by 10, so a new check slots in between
(`P35`): C offers and power, T fixed-level timing, F fixed levels, P PPS, A AVS, E EPR AVS, R resets and detach, K keep-alive timeouts, X protocol
answers. P, A and E share their numbers (P10, A10 and E10 are the level's accuracy). A released key is never renamed or reused;
the display order follows the key (families in the order above, then the number). The wire id is the check's place in `kDefs`
(the `Check` enum): appended, never reused or reordered; a record carries its cells by id.

### Result matrix

Besides one verdict per check, the engine keeps a verdict per (check, level): `pdspec::Matrix` in `result.hpp`, 240 B of RAM. Its
rows are the per-level checks (`cols` in `kDefs`: the T, F, P, A, E, K and X families, 58 today); its columns are PDO / APDO 1..11, each
of the kind the list offered there (fixed, PPS, AVS; an AVS APDO from position 8 on is EPR AVS). A fixed step is filed under its target
PDO, a programmable move under its APDO, a keep-alive wait under the level it waits at (K10 the PPS APDO, K20 the EPR fixed PDO); the pass-shape checks under their APDO,
P35 and P65 once per move, P15 and P45 once per pass (see "Pass shape");
`accept_time` takes both fixed and programmable; `apdo_entry` and `apdo_handoff` take the SPR PPS and AVS APDOs (`kColProg`), filed under
the APDO asked for, and the toggle and backlash checks their own kind's APDOs. A cell reads pass, fail, skip (a refused level, a family cut or not selected) or n/a
(nothing measured there). The run checks (C and R) are not tied to a PDO: their column is the check's own verdict. Decided by the user
on 2026-12-10: the target PDO for a fixed step, keep-alives at their level, the K family, and record version 7 for both the QR and the
stored form (the QR numbering skips 4-6; readers keep QR 1-3 and stored 1-6).
The version 7 record (`docs/features/QR_SHARE.md` "PD Spec record") carries the matrix, 2 bits per cell. The results page (`/r/`) and the
dashboard draw it at the top of a run, rows in key order; a cell opens its check with the run's worst value, limit and fails, and a
compare of two runs marks the cells that differ.

### Limits

Every limit is a named figure of the USB PD R3.2 / R3.3 or USB Type-C specification, or a sum of named figures ("derived"), or a K2
figure where the specification names none ("inferred"). Only rows tagged verified in the two spec references are used:
`docs/protocols/PD_PPS_AVS_SPEC_REFERENCE.md` (PPS and AVS) and `docs/protocols/PD_TYPEC_BC12_SPEC_REFERENCE.md` (Type-C attach and detach). A check
whose whole limit is inferred (`pps_settle`; `inferred` in `kDefs`) is measured and reported but never judged: its verdict
reads **unverified**, with the value and the count over the inferred limit, and it adds nothing to the score. The exceptions are
noise margins around a finding far larger than them, which are judged: the track margins, the stable limits and the pass shape
(`*_track`, `*_stable`, `*_gain`, `*_step`, `*_range`, `*_rdy_early`; their limits are marked inferred below). The numbers live in
`pd_spec_timing.hpp`; the reference point is always one of the K2's own edges: the Request's TX start, the Accept's or the PS_RDY's RX
edge, or the VBUS sample.

The PPS and AVS transition times start, in the specification, at the last bit of the GoodCRC that acknowledged the Accept. The K2 times
them from the Accept's RX edge, which comes before that GoodCRC: its figure is longer than the specification's by under 1 ms, so a pass
is sure and a fail can be over-reported by that much at most (conservative).

| Key | Check | Measured | Limit |
|---|---|---|---|
| C10 | `pdo_order` | The Source_Capabilities PDO order, once at the start (the SPR list, and the EPR list when the sink holds one) | The order of USB PD R3.2 6.4.1.1 / 6.5.18. An SPR AVS listed after a PPS is a fail only when the source reports Revision 3.2 or later, else a note (unverified, see "PDO order"). From a reported R3.3, an EPR list with no EPR object needs no padding and no EPR AVS (R3.3 6.5.18) |
| C20 | `pdp_fixed` | the fixed PDOs against the Port PDP, once at the start | USB PD R3.2 Table 3.1 / 3.2 / 3.3 and 3.2.5.1: every required voltage offered at its minimum current, no fixed voltage the PDP has no place for (see "Caps power rules") |
| C30 | `pdp_avs` | the SPR AVS APDO | Table 3.2 notes, 6.4.1.3.10: only beside a 15 V fixed PDO; maximum 15 V up to 45 W, else 20 V; its 9-15 V current = the 15 V fixed current, its 15-20 V current = the 20 V fixed current |
| C40 | `pdp_pps` | each PPS APDO | Table 3.4 / 4.2: the Prog the PDP allows; its current RoundDown(PDP / V) to 50 mA, at least 3 A, above 3 A only with a 5 A cable; from a reported R3.3 also the SPR AVS APDO beside it (R3.3 3.2.5.2 item 2) and R3.3's Table 3.4 / 3.5 relaxations |
| C50 | `pdp_epr` | the EPR caps (the run asks for them when the source flags EPR) | 3.2.5.3 / Table 3.6: 20 V 5 A at 100 W and up; a PPS source keeps the 20 V fixed and the 20 V Prog; the EPR AVS PDP field matches the top EPR fixed PDO |
| C60 | `cable_limit` | the offers and one EPR entry over a cable under 5 A, last in the run (see "The 3 A cable") | no SPR offer over the cable's current, EPR refused |
| T10 | `accept_time` | Request TX start to the Accept | tReceiverResponse (15 ms) + 2 ms on the wire. The 2 ms derives from the frame lengths at 300 kbit/s: Request 189 bits 0.63 ms, the K2's tTransmit under 0.2 ms, GoodCRC 149 bits 0.50 ms, the Accept 0.50 ms, 1.8 ms rounded up. Conservative (the Anker IQ4 reads 7.3-7.6 ms). The diagnostics' late-Accept flag and PD Stress keep tSenderResponse (50 ms + 2) |
| T20 | `ps_rdy_time` | Accept to PS_RDY. A PS_RDY that never comes reads "never"; so does one on a setup move (nothing measured: a walk back to 5 V, a keep-alive or reset level, a probe) when VBUS stayed up and the source came back after the K2's Hard Reset. A programmable setup move fails its own P60 / A60 / E60 instead. A user stop, a pulled plug, an overvoltage stop, a list change and an output that went off (`pps-off-at-no-load`) are not counted here | tSrcTransReq: 325 ms SPR, 760 ms EPR |
| T30 | `src_start` | Accept to VBUS starting to move | no earlier than tSrcTransition min (25 ms) |
| T40, T50 | `rise_time`, `fall_time` | Accept to VBUS inside vSrcNew | tSrcTransition max + tSrcSettle: 310 ms SPR, 735 ms EPR (derived); a fall that outlasts the capture window is followed live |
| T60 | `apdo_entry` | Run by the PPS/AVS family: from a fixed 5 V contract straight to the APDO's middle and its top. Value = fault bits: 1 Reject or Wait, 2 PS_RDY late or missing, 4 level outside +-5 %, 8 the contract lost, 16 the level more than two programming steps off the one the same Request gives again. Filed under the APDO | A PDO change: Accept as `accept_time`, PS_RDY within tSrcTransReq (325 ms SPR), the level inside vPpsNew / vAvsNew, no reset |
| T70 | `apdo_handoff` | APDO to APDO with no 5 V between (PPS to PPS, PPS to AVS and back), middle to middle; the same fault bits, filed under the APDO asked for | as `apdo_entry` |
| F10 | `accuracy` | the settled fixed level | inside vSrcNew (+-5 %) |
| F20 | `overshoot` | the peak (up) or the dip (down) after the Accept | inside vSrcNew widened by vSrcValid (0.5 V) |
| F30 | `ps_rdy_low` | up-step: VBUS when PS_RDY arrives (the first capture sample at or after its edge: VBUS only rises, so a gap in the K2's samples never fails a source) | at or over the new level's vSrcNew bottom (nominal - 5 %) |
| F40 | `ps_rdy_early` | down-step: VBUS when PS_RDY arrives (the first sample at or after its edge, as F30) | at or under the new level's vSrcNew top (nominal + 5 %) |
| P10, A10, E10 | `pps_accuracy`, `avs_accuracy`, `eavs_accuracy` | each settled level | inside vPpsNew (requested +-5 %) / vAvsNew (requested +-5 %) |
| P20, A20, E20 | `pps_stable`, `avs_stable`, `eavs_stable` | Each measured level: max - min of the mean of four samples. The span runs from the step's transition limit and the ramp's end to the window's end, plus the hold when the K2 watched it longer. The ramp's end is the mean's first arrival at the final level or the request, a 20 mV turn against the step, or 20 ms flat within 150 mV of the request | 50 mV PPS, 250 mV AVS and EPR AVS: 2.5 programming steps (20 / 100 mV). Inferred, no specification figure. A clean step spreads 9-20 mV with the monitor's scatter (measured on an INA226) |
| P25, A25, E25 | `pps_toggle`, `avs_toggle`, `eavs_toggle` | Each measured level of a pass: its residual (mean - request) against the median residual of its 7 neighbours each side within 700 mV (fewer than 4: not judged), and its spread (`include/k2/pdspec/toggle.hpp`). A hit is looked at again (see "Toggle map") | Inferred (K2 figures, judged like `*_stable`, weight 3). A steady offset over 60 mV either way (PPS and AVS) fails. A steady 30-40 mV offset is inside accuracy. A spread over 30 mV PPS / 60 mV AVS fails (a held level's from its hold). A level in doubt that the pass's holds no longer reach is not judged on spread, because it may still be settling. The cell keeps whichever is nearer its limit. Meter drift moves the neighbours too and stays quiet |
| P30, A30, E30 | `pps_monotonic`, `avs_monotonic`, `eavs_monotonic` | Each measured move whose level held still: the new settled level against the last one | Same or higher on a move up, same or lower on a move down. 8 mV the wrong way is allowed (monitor noise, inferred). A level that failed `*_stable` is not judged, and neither is the move after it: the stable check owns that finding (see "Stable levels") |
| P15, A15, E15 | `pps_gain`, `avs_gain`, `eavs_gain` | Per pass of classes 0-2: a least-squares line of the settled level on the request over the pass's steady levels (at least 4 over 1 V). The cell shows the gain error (0.01 %) and the line's offset at 0 V | Gain within +-2 % and offset within +-150 mV, inferred (an INA226 gain error is about 0.1 %, its slow drift over a window about 20 mV). An AVS line at -20 % or +25 % (+-3 %) is named "units bug" (20 mV and 25 mV units mixed up) |
| P35, A35, E35 | `pps_step`, `avs_step`, `eavs_step` | Each compared move of a pass (classes 0-2; not the slams, not a pass's first landing): the settled level's change in the step's direction, in mV (the cell keeps whole mV: unit `mv1`). After an unsteady level the move is judged from the last steady level of the pass, against the request between the two. Example: 8.1 -> 8.0 V toggles and 7.9 V lands high, so 8.1 -> 7.9 V asked 200 mV fails, and the correct 7.8 V does not. The bridge holds along one run of requests in one direction. The step after a failed one is not judged, because its base level was off | Fine steps: PPS 20 mV -8..40 mV (-8: monitor noise as `*_monotonic`; 40: one LSB of programming error past the step), AVS 100 mV 50..150 mV. Coarse steps: PPS 100 / 500 mV the request +-50 mV (about 10x the meter noise; a 2 % gain error on 500 mV is 10 mV), AVS 500 / 1000 mV the request +-100 mV (coarser regulation). Inferred. A step cut at the window's end takes its own size. The check catches a source that lands a crossing high (a move down across 8.0 V landing +100 mV until the next request). The log records the fine pass's effective resolution and flat runs (see "Pass shape") |
| P40, A40, E40 | `pps_track`, `avs_track`, `eavs_track` | Per programmable pass of classes 0-2: the first upward step whose settled level fell behind its request, and how far the offset (request - settled) grew over that step | min(step + 50, 150) mV. A fold (settled falls by more than 50 mV on a move up) and a track break (offset jumps by more than 150 mV between neighbours) both fail. Inferred noise margins, see "Programmable sweep" |
| P45, A45, E45 | `pps_range`, `avs_range`, `eavs_range` | Per upward pass of classes 0-2 that is one sweep (not the three 20 mV windows): the effective top, meaning the last request the output followed. It followed a request when it moved by a quarter of its step or more past the last steady level and any bridged requests, or landed within that of its request | At most one step (the pass's step) under the advertised maximum, inferred. The cell reads `adv 5.0-21.0 V, eff 5.0-20.9 V`. `adv` is the swept window: the APDO's range clipped to the K2's monitor ceiling and the host floor (a 48 V EPR AVS on a 36 V K2 reads `adv 15.0-36.0 V`). A short top is named a plateau (two or more moves under a quarter of the request after it) or a fold (the output fell by more than 50 mV after it; `*_track` fails that too) |
| P50, A50, E50 | `pps_band`, `avs_band`, `eavs_band` | 100 / 500 mV PPS steps, all AVS steps, the slams: Accept to VBUS inside vPpsNew / vAvsNew | tPpsSrcTransSmall 25 ms for a step up to vPpsSmallStep (500 mV), tPpsSrcTransLarge 275 ms above; tAvsSrcTransSmall 50 ms up to vAvsSmallStep (1000 mV), tAvsSrcTransLarge 325 ms (SPR) above |
| P55, A55, E55 | `pps_backlash`, `avs_backlash`, `eavs_backlash` | Every request both legs of a pass reach (100 mV grid): the level on the way down against the level on the way up. At two levels, a third and two thirds into the window, the request reached from one programming step above and one below, five times each: max - min of the levels it gave (see "Probes") | 40 mV PPS, 200 mV AVS (two programming steps), inferred (judged, weight 3) |
| P60, A60, E60 | `pps_ps_rdy`, `avs_ps_rdy`, `eavs_ps_rdy` | Accept to PS_RDY on every measured move | A PPS step up to vPpsSmallStep (500 mV, the 20 mV steps too): tSrcTransReq 325 ms + 2 ms on the wire (327 ms), the USB-IF source test's limit (CTS TEST.PD.PS.SRC.2 #2; #9 checks only VBUS on a small step). The spec figure, tPpsSrcTransSmall, is P61's note. A larger PPS step: tPpsSrcTransLarge 275 + 2 ms (277 ms; #10 checks VBUS and PS_RDY). AVS and EPR AVS: the band's small / large limit + 2 ms. The 2 ms is derived (`kPsRdyWireOverheadMs`): the K2 stamps PS_RDY once it is received, so the reading carries the PS_RDY frame (149 bits, 0.50 ms), the K2's turnaround (under 0.2 ms) and its GoodCRC (0.50 ms), 1.2 ms rounded up as for `accept_time`. The band check keeps the bare limit (a meter sample, not a message). Records written before 2026-12-12 judged a small PPS step at 27 ms |
| P61 | `pps_rdy_spec` | Accept to PS_RDY on a PPS step up to vPpsSmallStep, the moves P60 judged (a main-loop read over the limit is left out, because it may be the K2's own delay) | tPpsSrcTransSmall 25 ms + 2 ms (27 ms), the spec figure (PD R3.3 4.5.2.1; SPT 7.1.4.2.1 #11). A note: weight 0, never a fail, no penalty. Fails = the moves over it, worst = the latest. The results page names the figure on the P60 row |
| P65, A65, E65 | `pps_rdy_early`, `avs_rdy_early`, `eavs_rdy_early` | Every measured move with a level: VBUS when PS_RDY arrives (the first capture sample at or after its edge, the bracket's favourable end, so a gap before PS_RDY never fails a source), against the settled level: how far it still had to go in the move's direction. Evidence (UGREEN 65W 2026-12-11): APDO 6 slams send PS_RDY 56-96 ms into 5 -> 21 V with VBUS at 13.3-19.3 V, and 74 ms into 21 -> 5 V at 9.9 V. The band comes at 100-107 ms, with samples 1-3 ms apart around PS_RDY. So the early PS_RDY is real, not a capture artefact | The request's vPpsNew / vAvsNew half width (5 %): the source sends PS_RDY once the output is in range. The programmable counterpart of F40, judged both ways and against the level the output took (its offset is `*_accuracy`'s finding), inferred |
| P70 | `pps_settle` | 20 mV steps: Accept to the settled level, the time from which the mean of 16 samples stays within 10 mV of the final level (stamped without the mean's lag) | tPpsSrcTransSmall (25 ms): unverified (a 20 mV step is under the meter's resolution, see Measurement) |
| P80, A80, E80 | `pps_overshoot`, `avs_overshoot`, `eavs_overshoot` | the peak (up) or the dip (down) after the Accept | inside vPpsNew widened by vPpsValid (100 mV) / vAvsNew widened by vAvsValid (500 mV), on the side the move goes to |
| P90, A90, E90 | `pps_transient`, `avs_transient`, `eavs_transient` | after VBUS first entered the band: the longest stretch it left it again | tPpsTransient 150 ms (load under 60 mA, which no load is) / tAvsTransient 5 ms |
| R10 | `source_reset` | Hard Resets from the source that were not due, and accepted contracts it dropped without one (VBUS dark, then back) | 0 |
| R20 | `hr_safe0v` | the K2's Hard Reset to VBUS under vSafe0V (0.8 V) | tPSHardReset + tSafe0V: 685 ms (derived) |
| R30 | `hr_recover` | VBUS off time | tSrcRecover, 660 to 1000 ms (1085 to 1425 ms when the reset leaves EPR mode) |
| R40 | `hr_turn_on` | VBUS back to vSafe5V (4.75 V) | tSrcTurnOn, 275 ms |
| R50 | `hr_caps` | vSafe5V to the first Source_Capabilities | tFirstSourceCap, 250 ms |
| R60 | `detach_safe0v` | Rd away to VBUS under vSafe0V | tSRCDisconnect (20 ms) + tVBUSOFF (650 ms) = 670 ms (Type-C, derived) |
| R70 | `reattach` | Rd back to VBUS at vSafe5V | tCCDebounce max (200 ms) + tBulkDischarge (275 ms from a contract at or under 21 V, 700 ms above) + tVBUSON (275 ms) (Type-C, derived) |
| R80 | `reattach_caps` | vSafe5V after the re-attach to the first Source_Capabilities | tFirstSourceCap, 250 ms |
| K10 | `pps_keepalive` | the last PPS Request's TX start (the Accept's time less the Request-to-Accept span; the specification starts at that Request's GoodCRC, under 1 ms later) to the source's Hard Reset | tPPSTimeout, 12 to 15 s; no Hard Reset by 20 s fails ("not seen") |
| K20 | `epr_keepalive` | the last EPR_KeepAlive to the source's Hard Reset | tSourceEPRKeepAlive, 750 to 1000 ms; no Hard Reset by 3 s fails |
| X10 | `pps_status` | Each Get_PPS_Status answer (PPS passes only, never during the PPS timeout check): fault bits | 0. Output Voltage within +-3 % of the requested level (rounded to 20 mV) or 0xFFFF. Output Current 0..3 (no load, 50 mA units) or 0xFF. Real Time Flags bit 0 = 0, OMF = 0, bits 7..4 = 0 (PTF may read 0 or 1). Not_Supported and no answer are faults (Get_PPS_Status is required of a PPS source) |
| X20 | `pps_status_time` | Get_PPS_Status TX start to the PPS_Status | tReceiverResponse (15 ms) + 2 ms on the wire, as `accept_time` |

A check is judged per measurement and aggregated: count, fails, and the worst value with the limit it was judged against and where it
came from (the PDO pair; for a programmable check the APDO, the step size, the direction and the level asked for, "APDO 5 500 mV down
to 5.0 V"). Verdict: skip when nothing was measured (with the reason: not offered, one fixed level, no PPS, no EPR, no EPR proof,
capture busy, level refused, run stopped, not reached, K2 on the charger, no data, not selected, no AVS),
fail when any
measurement failed, else pass; a measured check with an inferred limit is unverified (neither pass nor fail).

### Score

Penalty points, **0 = ideal**. A failing check adds its weight x1, x5 or x10 by the share of its own measurements that failed (user
decision 2026-12-28):

| Share of the check's measurements that failed | Factor |
|---|---|
| under 4 % | x1 |
| 4 % up to 33 % | x5 |
| 33 % and more | x10 |

A check with fewer than 20 measurements is always x1 (the Hard Reset and detach checks, the caps rules, the source reset). Passed,
skipped and unverified checks and notes add nothing, apart from a marginal time (below); a check of weight 0 (P61) is a note: over its limit it reads unverified, never a
fail. The number of failed measurements stays beside each failing check. `share_factor` / `penalty` in `result.hpp` are the rule, in
integers; `tools/pdspec_blob.py` and `k2proto.js` hold the twins, locked by `tests/fixtures/pdspec/score_vectors.tsv`.

Why: until 2026-12-28 a check cost weight x fails, so the count of one long sweep set the score, and that count moves with the tester
as much as with the charger. An Anker Nano Neo 65W on one port scored 1094 on one K2 and 2249 on another (`pps_stable` 213 and 413
fails of 1776, `pps_toggle` 147 and 335 of 1692). By the share it reads 36 and 35.

**Old runs.** A record, a blob and a charger file keep each check's fails and measurement count, so every reader computes the points
itself and never shows a stored old figure: the blob header's score (old firmware wrote weight x fails there) is ignored, and
`tools/pdspec_rescore.py` rewrites the published charger files. One case cannot be recomputed: a QR record before version 3 stores
fails as a u8, so a count that reads 255 on a check of more than 772 measurements reads "not known", as does that run's score. The
status reply of older firmware (`pd-spec status`) carries its own score by the old rule.

**Marginal** (user decision 2026-12-19): on a time whose limit carries the 2 ms wire allowance (T10 `accept_time`, P60 `pps_ps_rdy`,
A60 `avs_ps_rdy`, E60 `eavs_ps_rdy`, X20 `pps_status_time`), a reading over the limit by no more than that allowance reads
**marginal**: the row shows "marginal 278.0ms", the check counts as a note, and it weighs 1 (`kMarginalWeight`) instead of its
own weight, so it adds 1, 5 or 10 by the same shares (user decision 2026-12-28; before, 1 point per measurement). A P60 limit of
277.0 ms passes at 277.0, is marginal up to 279.0 and fails past it.
The edge is judged on the stored 0.1 ms value. One reading past the band makes the whole check a fail at its weight and share,
counting every measurement over the limit. The cell is stored as unverified, so the record and blob formats are unchanged; the host and web
readers name it marginal from the check. Records written before this rule keep the fail they stored. A run with only marginal
findings reads PASS with notes. P61 (`pps_rdy_spec`) also carries the allowance but is a note already.

The weights are **provisional** (`kDefs` in
`result.hpp`), to be settled after runs on several chargers; the result keeps every count, so a run can be rescored later.

| Weight | Checks |
|---|---|
| 0 | `pps_rdy_spec` (a note) |
| 1 | `accept_time` `src_start` `pps_status_time` `pps_settle` (unverified for now: 0) `pps_step` `avs_step` `eavs_step` (counted per step) |
| 2 | `ps_rdy_time` `rise_time` `fall_time` `pps_accuracy` `pps_band` `pps_ps_rdy` `pps_transient` `avs_accuracy` `avs_band` `avs_ps_rdy` `avs_transient` `hr_caps` `reattach_caps` `pps_track` `avs_track` `pps_gain` `avs_gain` `eavs_gain` |
| 3 | `ps_rdy_early` `ps_rdy_low` `overshoot` `accuracy` `pps_monotonic` `pps_overshoot` `pps_status` `avs_monotonic` `avs_overshoot` `hr_recover` `hr_turn_on` `pdo_order` `pdp_fixed` `pdp_avs` `pdp_pps` `pdp_epr` `pps_stable` `avs_stable` `eavs_stable` `pps_range` `avs_range` `eavs_range` `pps_rdy_early` `avs_rdy_early` `eavs_rdy_early` |
| 5 | `pps_keepalive` `epr_keepalive` `hr_safe0v` `detach_safe0v` |
| 10 | `reattach` |
| 20 | `source_reset` `cable_limit` |

## 1.4.0: families, cable, notes, result versions

- **Families** (`kFam*` in `result.hpp`, a u16 mask, all on by default).
  - Bit 15 marks the new form. A mask without it is the old 6-bit unit mask and runs every caps family.
  - Bits: Fixed 1, PPS 2, PPS timeout 4, EPR timeout 8, Hard Reset 16, Detach 32, AVS 64, EPR AVS 128, and one caps family per PD revision R2.0 / R3.0 / R3.1 / R3.2 / R3.3 (0x100 to 0x1000).
  - A caps rule runs for the revisions selected. The PDO order is judged when any caps family is.
  - A family left out reads "not selected".
- **Caps by revision** (`k2/pdspec-caps`). The caps findings read as one family per PD revision, "Caps R2.0" to "Caps R3.3", plus "Caps order" (the PDO order).
  - A finding counts under the first revision of its rule (`CapsWord::rev` through `caps_rev_index`; a rev-0 note word goes with R3.2).
  - A finding that names two revisions counts under the newest. A check counts once per family (up to 4 PDP checks, not per word).
  - The engine splits a cell with `caps_judge` / `caps_split(check, bits, heard)` (`result.hpp`). The record carries no new field, because the cells' value bits, the heard revision and the families mask are enough. So the decoders derive the split (`caps_families` in `pdspec_blob.py` and `k2proto.js`), locked to the engine by `tests/fixtures/pdspec/caps_families.tsv` (`K2_WRITE_CAPS_FIXTURE=1 ./host-build/test_pdspec_plan` rewrites it).
  - A fail the words do not explain goes to the revision of the first set bit's word (R3.2 with no word).
  - Shown in `pd_spec.py` and `k2_remote` summaries, the Markdown (`Caps family` table), the results page ("Caps by PD revision", one tile per family) and the dashboard Results.
  - The device keeps its Results layout. A caps row's toast shows the value and limit, not the revision.
  - The card's section carries no heard revision, so the card decoders show no split.
- **SCE is final.** A PD 3 source that does not answer Get_Source_Cap_Extended (Not_Supported or silence) has no SCE. Its PDP rules read SKIP "no SCE", and PD 2.0 is judged on the PDOs.
- **Notes.** An offer out of spec but good to have is a note, never a fail: "<what> out of spec (R3.x)". Notes are counted apart (the group summary's `note`, the result's `notes`).
- **Cable presented** (the engine's input, stored in the result): off, 3 A, 5 A, EPR 50V 5A (default) or a vendor identity, from the charger test's spoof list.
  - Off or 3 A: an offer above the cable's current is a fail (`# over cable`). An EPR flag behind a 3 A cable is a note. The cable caps the PDP "wanted" currents.
  - Off and refused judge the physical cable when the K2 read its e-marker on this attach (a cold START's scan, the settle read, a reading kept across the K2's own re-attach; `fusb302::physical_cable`). The run's cable line gives its current and voltage, and the log says `[PDSPEC] cable: e-marker read on this attach`.
  - With none read (a warm START on a line the K2 never scanned, a captive cable with no e-marker), the K2 does not guess: a cable it cannot read is a warning, not a fail (user decision 2026-12-13).
    - The result stores the cable as 0 A / 0 V (`Cable::unread`, cable line `off (no cable read: cable rules are notes)`, log `cable: none read on this attach, cable rules are notes`).
    - An offer above 3 A reads the note `cable not read` (`pdp_fixed` 256, `pdp_avs` 64, `pdp_pps` 512, `pdp_epr` 256; no penalty, never a fail).
    - The EPR flag note is not set, and the PPS upper bound takes the 5 A row (the source saw the real cable).
    - 3 A keeps assuming 3 A / 20 V when nothing was read.
    - Results stored before 2026-12-12 carry 3 A / 20 V for an unread Off cable and keep their verdicts.
  - A tool START on a charger that is already attached, with a spoof picked (not Off / 3 A), re-attaches through the Ra mode (the Rd and wait of a cold START). The charger then reads the presented cable fresh. A K2 powered by the charger starts as before, with the cable rules off.
  - A charger that never asks the presented cable (no SOP' request after the re-attach gap and the one Hard Reset) runs as Off with the toast `Cable not asked. Run as Off`. When it needs the cable's rating (EPR capable, over 60 W, or an offer above 3 A) the caps row `pdp_fixed` carries the caution `cable never asked` (bit 512; `pdp_epr` when the fixed set fails). It is a note at every revision with no penalty, stored in the record as any finding, and `pd_spec.py` / `k2_remote pd-spec` add the line `CAUTION: The charger did not read the cable`. A simple charger (60 W at most, 3 A at most, no EPR) gets the toast only. It belongs to the Caps R3.2 family. A K2 powered by the charger does not re-attach and never sets it (user decision 2026-12-29).
  - A Ra mode that refuses (a live contract, no source), or a START that cannot present the spoof, runs with the cable rules off and records cable id 6 "refused". It stores the physical cable's e-marker with its current and voltage when the K2 read one, else 3 A / 20 V. The log says why (`[PDSPEC] cable not presented`).
  - The remote START is the device START: it goes through `start_waiting` (Ra re-attach, caps wait). While it waits, the status block reads Idle with flags bit 1 (a late refusal is in `start`), which `k2_remote`, `pd_spec.py` and the web page show as "waiting".
  - A run's end, an unplug included, frees the forced attach line (`set_force_line(0)`) and its Ra claim. A spoof armed from Tools stays armed.
  - An overvoltage stop logs `[PDSPEC] overV site= ph= vbus= limit=`. Site 1 is the monitor ceiling, 2 the step's limit for several polls, 3 a level that never settled.
- **Source list settle window and list-change stop** (`k2/pdspec-capsguard`, `k2/pdspec-relist`). A source may send its list again after the first one. The UGREEN Nexode Air sends 6 PDOs, then 7 (AVS added) about 390 ms after START, and again around the Detach re-attach. So the run plans on a *settled* list.
  - **Settle window** (`Ph::CapsWait`): the engine waits until the list has been unchanged for 1000 ms (`kCapsSettleMs`; the cap is `kCapsSettleMaxMs` = 5 s).
    - The window runs after START (after the cable, SCEDB and EPR list stages) and after every Hard Reset or re-attach (keep-alive Hard Reset, Detach, the Hard Reset run unit, a lost contract that recovers).
    - The quiet timer restarts when the list's content changes. A list sent again unchanged does not restart it.
    - Lists inside the window are normal and never a finding. The plan, the findings and every limit come from the settled list.
    - A window that sees the line drop goes back to the recovery wait (its own time bound still applies).
    - **The K2's own traffic holds it open** (`Env::settle_busy`: the sink's vendor auth chain from its first VDM to the source's re-announce, and a survey read). The quiet time counts from the last busy poll, and a window that waited may run `kCapsBusyExtraMs` (4 s) past the 5 s cap. A source that lists one thing before the chain and another after it (the Anker Nano Neo 65W) is judged on the list after it. Log `[PDSPEC] settled list: N PDOs, sig=..., waited M ms` (the signature is `pd::caps_sig` of the list the window closed on).
    - A list that never settles ends the run, "source list changed", why "never settled".
  - **After the window**: the run's list is the settled one. A later valid list is compared slot by slot.
    - The same voltages with the same or more current continue silently (Xiaomi 5 -> 6 A).
    - Less current, a voltage or type change, or a PDO added or removed is a **list event**, not a stop (see "List events" below). The only stops are the broken cases: a corrupt list, a list that never settles, and a change of the EPR list.
    - After a Hard Reset or re-attach, the new settled list is compared with the run's list the same way.
  - **List events** (`k2/caps-epochs`). A source may change its list mid-run with no authentication change: after the K2's own vendor chain (Anker Nano Neo 65W: AVS 9-20 V first, two PPS windows after the chain), after a K2 Request (a splitter re-splitting its power for the level asked), or by itself.
    - The run ends at once as a *finished segment* (`Stop::Done`; its change trailer has the `cont` byte set and its tag says what the K2 did last: a Request and its PDO, a Hard Reset, a detach, or nothing = the source did it by itself). The session saves it as the run of its own list's card, keeps the Rd, the cable and the run ownership, and starts the next segment on the new list after the save (a flash write never lands inside a measurement).
    - The next segment settles and plans from the new list and leaves out what the START has judged (`pdspec::Judged`, keyed by the PDO's own word, so a PDO that moved position is still the one judged): fixed pairs, programmable windows, and the single-item families (the timeouts only while their level is the same one). The caps rules (`pdo_order`, `pdp_*`) are judged on every list.
    - The start list is known; a list never seen before counts toward a cap of 2 per START, a return to a known list is free, and 6 changes in all end the run with the stop "source list changed", why "list keeps changing" (`ChgWhy::Churn`, no new `Stop` value). A list that ran before is judged whole again on its return: its card's run is replaced by the new one.
    - Each list is its own card (the card key is the list's fingerprint, the charger's lists are siblings). The card's headline for a later list holds what that segment measured; the merged view reads the siblings: the worst cell per check across the lists, counts added, with the lists it was measured and failed on. `tools/pd_spec.py report a.json b.json` and the web report ("Source lists") build it; the K2's own Results show one list's record.
    - The status reads "running" between two segments. The result blob read after the START is the last segment's; the others are read from their cards.
    - **On the K2** (`k2/caps-epochs-ui`): a START of several runs (a list change or the unlock passes) ends on a **Lists** page, one row per run: a verdict marker (pass, fail, stopped, or none for a skipped pass), the list's best fixed offer and its PPS / AVS kinds, and the fail count as a red tail. The focused row's note names the cable of an unlock pass, the fails and the score (or the stop, or "Same list. Nothing measured"). OK on the last row opens the run in RAM on Results (BACK returns to Lists); OK on an earlier row opens its card's PD SPEC section; BACK closes the result. A START with one run still ends on Results. Review has an **Unlocks** row (On / Off, OK toggles, kept until reboot) between START and "Last result"; START carries it as the `--unlocks` flag. The K2 has no merged grid: the web report and `pd_spec.py report` merge the records.
  - **Unlock passes** (`k2/caps-epochs`, opt `kOptUnlocks`, remote start flag bit 4, `pd_spec.py run --unlocks`). A source may hand out more on a cable it likes: the START presents three identities in turn: (1) plain (the physical cable, 3 A when none was read), (2) the EPR e-marker spoof (built-in 1), (3) the Xiaomi 6 A cable (built-in 2). OnePlus is not one: its identity excludes Xiaomi's and unlocks nothing over PD beyond what EPR does (user, 2026-12-19). VOOC stays detect-only.
    - Each presentation is a real re-attach: the next pass starts after the last run's save through the warm START path (the Ra mode detaches the source for the shared gap, the Rd back is its next look). Never a Hard Reset alone (`preauth-list-after-reset`). A cable the K2 cannot show (inline, self-powered, a refusing Ra mode) runs as plain, which is the same list as pass 1 and skipped.
    - The list a presentation brings is an epoch of its pass (mid-run changes inside a pass are segments as above, the caps are per pass: a presentation's own list is no mid-run change). The first pass is full; later passes judge only PDO words not yet judged plus the caps rules. A list an earlier pass judged ends the run at once as "same as list N" (nothing measured, nothing saved, `SegTag` flag bit2, `next_id` = that list's id).
    - A stopped run (corrupt list, never settled, overvoltage, a user cancel) ends the sequence; what the earlier passes saved stays. A refused presentation (no attach) ends it the same way (`[PDSPEC] presentation refused`). The status reads "running" between passes; a user cancel between two passes stops the sequence.
    - **The save between runs** (fixed 2026-12-19): the main loop's flash step writes only while the ports are free (`Ui::flash_ports_busy()`). A START between two runs is "active" (no other tool may start) but only waits for the finished run's card save, so the flash gate counts that gap (`PdSpecSession::save_gap()`: between runs, nothing on the wire, no charger wait, no hold) as free, and the line stays quiet for the 1 s the flash step wants. Before the fix the gap read as busy, no save ever wrote and each run's save gave up after 60 s (the contract had released and the source detached meanwhile). `[PDSPEC] save end` now logs the milliseconds from the first try. Test: `test_ui_pdspec_session` runs both a list change and the unlock passes through the main loop's own gate.
    - `pd_spec.py run --unlocks` prints one line per saved run (card, presentation, run, list signature, score, fails, stop, cable) then the merged report, and writes `run-card<N>-p<presentation>.json` per run next to `result.json` (the RAM run); `report` merges those files. A pass that found a list already judged saves nothing and has no line. `k2_remote pd-spec saved` lists the saved runs the same way, one line per card; `pd-spec result --card N` reads one in full.
    - Tag flags: bit0 the next segment follows, bit1 a presentation follows, bit2 same list. The tag's `pass` is the presentation, `seg` the run number in the START; `pd_spec.py report a.json b.json` and the web report merge the passes' records like the lists of one pass (the lists table names the cable of each).
  - **A corrupt list** (`pd/caps_sane.hpp`: PDO 1 not 5 V, a fixed object outside 5-20 V in the SPR slots or 28-48 V in the EPR slots, a bad PPS / AVS / variable range, 0 A, over 9 A) is never planned from or judged against.
    - START refuses it (`bad source list`, retry).
    - A list that stays corrupt after the window, or arrives later, stops with the same wording (why "corrupt", the fault named).
    - The EPR list (its own store) gets the same checks.
  - **The record** (blob "PSC3", header byte 23 = 1, a 68-byte trailer after the pass records, only for a stop or a segment end): why, fault, PDO position, EPR flag, family and item, when (ms into the run), the run's list (7 raw PDOs) and the new list (7 raw PDOs; an EPR list: its positions 8-11); byte 7 = 1 when the run went on in the next segment.
    - A segment carries a 17-byte tag at the very end (`result.hpp SegTag`): flags (bit0 continues), segment number, presentation pass, changes and new lists so far, the K2's last action (none / Request / Hard Reset / detach) with its PDO and mV, the list id it ran on and the one it ended on. The probe-lists section before it is then always present (4 bytes when empty), so a reader of the earlier layout parses the lists and stops there; readers locate the tag from the lists' end.
    - `pd-spec result` (`k2_remote.py`, `tools/pdspec_blob.py`) prints it as three lines. The web viewer shows "List changed", "Run list", "New list" rows.
    - Every other blob is byte for byte what it was. The card / QR record saves finished runs only, so it is unaffected (no wire bump).
  - **Logs**:
    - `[PDSPEC] caps settle: N lists, M ms`. N = lists that arrived inside the window, so a clean charger logs `0 lists, 0 ms`. M = ms from the window's start to the last change of the list.
    - `[PDSPEC] caps refused: <why> pdo=N` (START).
    - `[PDSPEC] caps changed: <why> pdo=N fault=<f> at_ms=T`. `<why>`: corrupt, voltage, less current, PDO added, PDO removed, never settled. Fault: empty, pdo1, fixed-v, zero-a, over-a, range.
  - The guard was first built for corrupt lists. Their cause was a Source_Capabilities read out of the RX FIFO before its last byte arrived. The driver now waits for CRC_CHK and checks every frame's CRC (ROADMAP), so a cut frame never reaches the engine.
- **EPR list.** At stage start, a source that flags EPR gets EPR_Get_Source_Cap when no list was heard on this attach: always for the caps rules (any cable), for the EPR AVS walk and the EPR timeout only behind an EPR cable. `pdp_epr` is judged on the real list, so an earlier command that heard it (a `pd rescan`) no longer changes the verdict. An unanswered list reads "no EPR".
- **EPR AVS** is its own family (the `eavs_*` checks, group "EPR AVS walk"). It runs when the source offers EPR AVS and an EPR cable is presented.
- **Self-powered K2**: the Hard Reset, Detach and keep-alive checks that cut VBUS read SKIP "self-powered", and the run goes on with the rest. Surviving the reset and resuming them is specified work (ROADMAP).
- **Results.** The tool's grid has 51 checks in 8 groups: Caps 5, Fixed 9, PPS 10, AVS 7, Timeout 2, Reset 8, EPR AVS 7, Stable 3.
  - The K2's Results page uses those short labels. The host summaries, `k2_remote pd-spec`, `pd_spec.py` and the web page use the family names: Caps, Fixed steps, PPS walk, AVS walk, Timeouts, Hard Reset, EPR AVS walk, Stable levels.
  - The K2's own Results view lists each stable check after its kind's tracking check.
  - The blob is `PSC3` (24-byte header with the families, cable, revision heard and notes; `PSC1` / `PSC2` still decode).
  - The on-device wire is v3 (590 B, plus 2 B for each fail count past 255 and a store sequence number; v2 = 587 B and v1 = 495 B still read). 1.4.3 writes v5: the 48 cells and the trailer where v3 had them, then the three stable cells after the trailer (626 B). v6 adds the provenance.
  - A v3 / v4 record reads with its stable cells pending, and its QR record keeps 48 cells (the record carries its cell count). The card keeps the true fail counts (`k2/pdspec-caps`), and old cards show unchanged.
  - The remote result blob ends with the charger fingerprint (FNV-1a u32, the cards' one; length-gated, decoders accept blobs without it), then the provenance and the probe lists (each length-gated). The QR record is unchanged.
  - Per group the decoders give the counts, penalty (the Score rule), notes and the worst finding.
  - The single-QR share (type PDS, `docs/features/QR_SHARE.md`) carries the same per check, as the K2 data frame and as a one-code link (kind `s` / `S`) that opens the results page `docs/site/r/`.
  - The results page and the dashboard draw it with one renderer (`tools/web/k2report.js`): a row per check with the verdict, what was measured, the pass window, where, the fail count and a one-line why, grouped by family. It adds the caps change when the source changed its list. Two runs of one charger compare check by check.
- **Host**: `pd_spec.py run --families fixed,pps,caps --cable off|3a|5a|epr|vendor:N|saved:N`, `k2_remote pd-spec start --families ... --cable ...`. `k2_remote pd-spec start` without them runs every family on the EPR cable. The status block still answers total 0 when there are no rows.

## Measurement

Each fixed step and each measured programmable move arms the transition capture (`k2::transcap`, the 1 kHz VBUS ring with the PD edge markers) and triggers it at the Request with a post window. The window is 1.5 s for a fixed step, 300 ms for a small programmable step, and 700 ms for a large one (over vPpsSmallStep / vAvsSmallStep, the slams). The analysis runs in place on the frozen ring.

When someone else holds the capture, the run goes on without it. The times then come from the sink's edge stamps and live VBUS polling, each widened by the monitor's sample age (5 ms) and the poll spacing. The checks that need the waveform read "capture busy". A run overwrites the last transition capture (`pd_trace.py transition`).

The PPS settle time is a measurement-floor case. A 20 mV step is two of the monitor's noise widths: single INA226 samples at 1 kHz scatter by about 3.5 mV (sd) around a steady level, and single ones by up to 13 mV. Judged sample by sample against +-10 mV, a step "settled" at the last noise spike of its 300 ms window. The Anker IQ4 read 183-268 ms for a level that arrived 5 ms after the Accept (`tests/fixtures/pdspec/iq4_pps_7000_7020.csv`). So the settle is judged on a mean of the last 16 samples, stamped 6 samples back so that a step reads as it did on the earlier mean of four (about 2 ms of lag). The mean of four was enough for a quiet reading only: one mean outside the 10 mV anywhere in the window restarts the settle. In a host model of both monitors (360 clean steps, noise swept) it read 0 steps late at 3.5 mV sd, 4-10 at 5 mV, about a third at 6.5 mV and most at 8 mV, the INA226 and the INA237 alike; the same INA237 with 16 averages read 0 throughout. The mean of 16 reads 0 up to 8 mV on both, and a settle that really is late still fails. An excursion of a few milliseconds no longer restarts the settle; `pps_stable` and `pps_transient` watch those. The check stays unverified while its limit is inferred.

An INA237 K2 captures single 150 us conversions since 2026-12-28; before, it captured a 4.8 ms average, hid most of the source's ripple and counted about half as many `pps_stable` and `pps_toggle` fails as an INA226 K2. Its own noise there is inferred from the datasheet, not measured: 13.4 noise-free bits at 150 us, tabulated for the shunt input only, which on VBUS would be about 19 mV peak to peak (3 mV sd), much as the INA226's above.

Two figures the specification gives are not measured.
- The PPS slew rate is not measurable. With no load and a monitor whose noise is a large part of a 20 mV step, the 1 kHz samples do not resolve a rate.
- The band time of a small step is trivially 0 on most levels. A step smaller than 5 % of its target (100 mV at 5 V, 500 mV above 10 V) starts inside vPpsNew, so `pps_band` reads 0 ms for it. Only the steps that start outside the band (the larger steps at low levels, the slams) measure a real entry time. `pps_ps_rdy` is measured on every move.

### Programmable sweep

The windows come from the source's SPR PPS and SPR AVS APDOs (`plan.hpp` `Prog`, at most 4; the standalone run sweeps no EPR AVS,
the Deep spec stage that added the EPR AVS one is gone). Each window
runs four passes, each from the window's minimum up to its maximum and back down to the minimum (`Sweep`):

| Pass (class) | PPS | AVS |
|---|---|---|
| 0 | 20 mV over fine zones (below), setup moves between them unmeasured; the whole window with `--pps-full` | 100 mV (the AVS resolution) |
| 1 | 100 mV | 500 mV |
| 2 | 500 mV (vPpsSmallStep) | 1000 mV (vAvsSmallStep) |
| 3 | the slams: minimum to maximum and back (large steps) | the slams |

The 20 mV zones of a default run (`plan.hpp` `fine_zones`, joined where they touch): 10 steps at the window's start, middle and top;
the APDO's top 2 V; +-200 mV around 9, 12, 15 and 20 V. The Phone preset (`--phone`, the web start form; remote start flag bit 3) adds 20 mV
over 6.6-11 V and 13.6-21 V, where phones park, to those zones (the top 2 V is where folds start). It has no control on the K2 itself: the remote and the web start it. A 3.3-11 V APDO measures 508 moves by default (248 before the zones), 958 with
`--pps-full`. An APDO whose minimum is under 5 V runs its passes from 5 V up first, then the same passes under 5 V, then the slams over
the whole window: a source that misbehaves at the low end cannot cut the rest of the APDO short.

A step that does not fit whole at the top is cut to the maximum (and likewise at the bottom), so every pass touches both ends.
- The floor is the APDO's own minimum (3.3 V on the Anker IQ4). A run never powers the K2 from the charger (refused at the start), so a level under 5 V cannot brown it out.
- A source that latches its output off at the low end of its own window shows as a level refused or a stuck step, and the run stops there. The floor is therefore the APDO's, not a K2 margin.
- Each measured move is a fresh Request. The sink's own PPS re-Request (every 5 s, under the 10 s the specification allows) keeps the contract alive through the waits.
- A move whose VBUS is neither in the band nor still on a level at the end of its window (an unloaded fall slower than the window) waits in place until it settles. Its level is not used for accuracy or as the reference for the next monotonic check.
- The same holds for a point reached by a move that is not one of the pass's own steps: the start of a pass at the window's minimum and the setup moves between the 20 mV windows (a large jump). They are only places to start from.
- The first in-window step's result is the first reference of the `*_monotonic` and `*_track` comparison. That first step itself is not compared.
- Reason: a source may land a large jump up to vPpsValid off and hold the landing until the next request. UGREEN Nexode Air: 10.80 V requested after a jump, 10.895 V held, and the next 20 mV request 10.82 V settles at 10.815 V. That is a landing, not a fold. Comparing the first step with it failed both checks on a clean source.
- A fold between two in-window points (FH22, 19.98 V to 20.00 V) and the 100 / 500 / 1000 mV passes are still judged.

Get_PPS_Status is asked twice per PPS pass, at the top (before the first move down) and at the end, never during the PPS timeout check.
The sink queues it like any other message; the answer is timed from the Get_PPS_Status TX start to the PPS_Status RX edge.

**Stable levels** (`pps_stable`, `avs_stable`, `eavs_stable`; `analyze_step` and `HoldTrack` in `include/k2/pdspec/analyze.hpp`, the hold in `Engine::judge_prog` / `hold_poll`).

One tail mean per step cannot tell a held level from one that toggles. The UGREEN 65W's PPS output at 7.92-8.02 V, reached from above, toggles between the request and +100 mV with a period of about 0.3-1 s. `pps_monotonic`, judging the 50 ms tail, passed 2 runs in 7 on the same charger.

Each measured level now has a spread: the max - min of the four-sample mean over its settled part. The part starts at the later of the step's transition limit (25 / 275 ms PPS, 50 / 325 ms AVS) and the ramp's end. The ramp's end is the mean's first arrival within 10 mV of the final level or of the request, its first turn back against the step by 20 mV, or 20 ms flat within 150 mV of the request.

A ramp still on its way is the band check's finding, not this one. A level that toggles once in its window, from either phase, still shows the edge.

A level the window leaves in doubt is watched longer at poll pace (the monitor's last sample, about every 20 ms), without lengthening the other steps:
- a spread over half the limit (25 mV PPS): 1 s more;
- a level that moved the wrong way (the monotonic check would fail on it): 3 s more (the toggle can sit on one phase for about 2 s);
- either hold ends as soon as the spread passes the limit; at most 8 holds per pass (a source unsteady everywhere fails anyway).

The judged value is the level's worst spread (window and hold), with its place ("APDO 5 20 mV down to 8.0 V"). An unsteady level has no single value.
- Its monotonic and track steps are not judged, and the next level is not compared with it.
- `*_step` judges the next level from the last steady one instead. The step after a failed `*_step` is not judged, because its base was off and its move is off by as much.
- So the toggle fails `pps_stable` in every run where the output moves while the K2 is on a level (step window or hold), and `pps_monotonic` stays a fixed verdict.

Host model (`test_pdspec_engine`; the monitor's scatter, VBUS polled every 20 ms; a clean PPS-only run takes 65.7 s there):
- a free-running toggle of 300-1000 ms, 30-70 % high, every phase: all 120 runs fail `pps_stable` and pass `pps_monotonic` (the same
  model on 1.4.2: 10 pass, 110 fail), 0-1 holds, at most 0.4 s added;
- the measured reads replayed (4 per level, 2 passes on each APDO, as 250 / 500 ms slots, 75 phases): every run in which the output
  moved while the K2 held a level fails `pps_stable`; the 6 that met only steady stretches pass; `pps_monotonic` passes all 75; 0-3
  holds, at most 1.9 s added;
- slower toggles (1.5-6 s): the same, every run with an edge on a held level fails; `pps_monotonic` fails 2 of 36 runs at 6 s;
- a clean source and the known quirks (landing high, an overshoot, a slow fall, a fold, an offset) pass `pps_stable` with no hold
  (a fold holds its wrong-way step and fails `pps_monotonic`, as before).

What it cannot catch: a level whose output never moves while the K2 is on it (the toggle changed between two windows) and that moved
the right way; and a phase held longer than the 3 s hold, after a change between windows, still fails `pps_monotonic` (the 2 runs at
6 s). Fixed levels have no stable check: an unloaded fall inside the band would read as a spread.

**Pass shape** (`pps_gain`, `pps_step`, `pps_range`, `pps_rdy_early` and their `avs_` / `eavs_` counterparts; `include/k2/pdspec/prog_shape.hpp`,
`Engine::judge_level` / `judge_pass`, host-tested in `tests/test_pdspec_shape.cpp` and `tests/test_pdspec_engine.cpp` `shape_*`). Judged from
the levels a pass already measured: no extra request, no extra time. The engine keeps running sums per pass, not the levels (about 90 B):
- Gain: the steady levels of a pass (a level that failed `*_stable` is left out) feed a least-squares fit of the residual (settled - request) on the request (10 mV units from the window's minimum). The slope is the gain error itself.
  - The sums are 64-bit. The numerator and the divisor shift down together until the divisor fits 31 bits, then one 64-by-32 division (`math::div_i64_to_i32`) runs. A whole 20 mV sweep (about 1800 levels) keeps 0.01 %.
  - The offset is the line at 0 V.
  - One measurement per pass of classes 0-2. A slam makes no line.
  - The cell keeps the gain error as its value and the offset in `b` (10 mV, signed, +-1.27 V), and fails on either.
- Step: every compared move of a pass (the slams and a pass's first landing aside) is judged against its class's limits.
  - The step after a failed one is not judged (`shape_step_crossing_lands_high`: the crossing fails, the steps after it pass).
  - A move after an unsteady level is judged from the last steady level, against the request between the two. This holds while the levels since it follow one run of requests in one direction (no turn, unmeasured jump or move with no level). Otherwise it is a fresh start (`StepBase`, `shape_step_unsteady_base_bridged`). Example: the UGREEN crossing with its 8.0 V toggle fails on the high landing (7980 / 7900 / 7500 mV), not on the correct level after it.
  - `*_monotonic` and `*_track` keep skipping the level after an unsteady one. They compare output with output, so the next level's verdict is the same with or without the skip. The skip can hide a finding on the skipped level (a wrong-way landing) but moves none.
  - The fine pass's (20 mV PPS, 100 mV AVS) effective resolution is the median of the moves of at least half a step.
    - It comes from a 16-bin histogram a quarter step wide over 0..4 steps. A DAC moves by a few fixed sizes, so the median is exact to the bin (5 mV PPS, 25 mV AVS) in 32 B whatever the pass's length.
    - A move under half a step is flat. The longest run of flat moves that a jump (over the step's upper limit) ended is the coarse DAC's signature: two flat steps, then 60 mV. A run does not span an unmeasured jump or the pass's turn.
    - The log shows the resolution, the run and its jump per pass (`[PDSPEC] shape APDO 5 c0: res 22 mV, flat 0 then 0 mV, gain 0 e-4, offset 0 mV`). The record keeps the worst step.
- Range: the upward moves of a pass that is one sweep (the 100 / 500 mV passes, the 20 mV pass with `--pps-full`, every AVS pass).
  - The effective range runs from the first request the output followed to the last. A floor shows as the moves under it that did not follow.
  - Each steady level is compared with the pass's last steady level. So an unsteady level (or one with no level) is bridged and does not end the range. The requests bridged count in full, and only the level's own step gets the quarter (a plateau right behind an unsteady level stays a plateau).
  - A level within a quarter of its own step of its request follows too (after a high landing the next request lands on itself).
  - Example, UGREEN 65W APDO 5: 10.0 -> 10.5 V lands at 10.49 V and steps to 10.59 V ~35 ms later (unsteady). 11.0 V is judged from 10.0 V (`shape_range_unsteady_level_bridged`; it read `eff 5.0-10.0 V (plateau)` before).
  - The cell's value is the effective top. `lo` is the advertised top less one step (the limit), `hi` the advertised bottom, `b` the effective bottom (100 mV). `a` bits 4-5 are the class, bit 6 the window cut at the K2's monitor ceiling (readers add "K2 max"; the K2 toast reads `K2 max 36.0V, eff 15.0-35.0V`, its 30 cells hold no more), bit 7 a fold.
  - A window split at 5 V has its passes from 5 V up first, so `b` claims no bottom under 5.0 V until the part below runs and
    lowers it. A source cut before that reads `adv 3.3-21.0 V, eff 5.0-21.0 V`.
- PS_RDY early: the capture's first sample at or after the PS_RDY edge (as F30 / F40), on every move with a level, slams included.
- An AVS source that reads 25 mV units as 20 mV runs at 1.25 x its request: the step guard (the level + 10 % + 1 V) stops the run on its
  first AVS move (11.25 V for 9 V), so only the 0.80 case reaches the gain check (`shape_avs_units_bug`). The guard stays as it is.

**Toggle map** (`pps_toggle`, `avs_toggle`, `eavs_toggle`; `include/k2/pdspec/toggle.hpp`, `Engine::toggle_drain`). Every judged level
of a pass feeds a streaming detector: its residual (settled level - request) against the median residual of up to 7 neighbours each
side no further than 700 mV from it (fewer than 4: the level is not judged, so the 500 mV and 1 V passes give no P25 cells), and its
spread. A hit (inferred) is a residual over 60 mV off the neighbours, or a spread over 30 mV PPS / 60 mV AVS. The spread is the hold's
own when the level was held (the 1 s / 3 s hold of a level in doubt, its step window over half the stable limit); a level in doubt that
the pass's holds no longer reach is not judged on spread (it may still be settling), any other level on its step window's. The UGREEN
65W near 20 V settles in two stages, its step windows spreading 31-41 mV, then reads steady (2-6 mV) over the hold: not a toggle. Its
AVS 14.0 V toggle spreads about 100 mV, under AVS's doubt (125 mV): no hold is asked, the window's spread is judged. The unjudged ones
are counted, `[PDSPEC] toggle APDO <n>: <k> levels in doubt not held, spread not judged` at its APDO's end. The 700 mV span
keeps a coarse level from being judged against levels volts away: the UGREEN's AVS output reads about 100 mV high over 9-10 V and
14.5-16 V on its 500 mV and 1 V passes, seen there and not judged by P25 (P55 shows it when it depends on the direction). The
neighbours' median follows the K2 meter's gain drift (-40
mV at 5 V to -20 mV at 21 V), which a line fit does not; on the UGREEN 65W 20 mV map (`tests/fixtures/pdspec/pps_map_down.txt`) it
finds exactly the 4 levels of the offline prototype: 7.98-8.02 V toggling, 16.04 V stuck 90 mV high. A run of levels is cut at a setup
move, at the turn of a pass and at a resume, so a level is compared only with levels reached the same way. Hits within 100 mV (AVS
200 mV) of each other join one window per APDO (at most 4 windows an APDO and 8 a run; the rest are counted). After the window's passes:
- a hit from a 100 mV PPS pass with no 20 mV level near it gets a zoom: 20 mV levels from 100 mV over it to 100 mV under it,
  from above, through the same detector (at most 2 per APDO; not with `--pps-full`);
- Every window is looked at again from above: five programming steps over it, then the level, read 3 s (at most 4 per APDO).
  - A spread over 30 mV (AVS 60) is `toggling`. A level held more than 60 mV off its neighbours' trend is `stuck high` / `stuck low`. Anything else is `quiet`.
  - Each window is reported once, at its APDO's end, as a `[PDSPEC] toggle APDO <n> <lo>-<hi> mV at <level>: <size> mV, trend <t>, <phase>, <off> of <looks> looks` log line (`Engine::toggles()`, `toggles_dropped()`).
  - Every hit is logged as it comes (`[PDSPEC] toggle hit APDO <n> <mV>: <size> mV`, `, list full` past the caps). The up/down levels over P55's limit are logged alike.
  - A default run reports what its zones and coarse passes land on. `--pps-full` is the complete map.

**Probe lists** (`pdspec::ProbeLists`, `toggle.hpp`): the toggle windows and P55's up/down spans, with the counts past the caps, ride
in the version 7 record (flags bit 2, between the cells and the matrix: `docs/features/QR_SHARE.md`) and as the result blob's last tail, after
the provenance (length-gated: older readers stop at the provenance). 4 B, then 11 B a window and 7 B a span (148 B at most). The web
report lists them after the matrix with `+N more`; `tools/pdspec_blob.py` (`k2_remote pd-spec`, `pd_spec.py`) prints them under the
checks. A record too long for its buffer drops the lists first (the blob keeps them). The detector, the map, the spans and the up/down
levels, the probe stage's variables and the result matrix (`ProbeState`, 788 B) are lent from the charger test's deep-sweep store
(`ctsweep::Store`: its point record and rows, 2128 B) past the record pool, so they cost no `.bss`; without it (a charger test holds it)
a run is refused as busy. The store is lent only while the charger test is not running, after its card and block are saved; a run's
start or resume takes it back and drops PD Spec's finished result first.

**Probes** (`Engine` "probes"; one Request each, read at poll pace from the PS_RDY, never part of a pass record or the monotonic chain).
- **Entry** (`apdo_entry`, T60): before the passes, from the fixed 5 V contract straight to each SPR window's middle (of its part from
  5 V up) and its top. **Handoff** (`apdo_handoff`, T70): window to window, middle to middle and back, PPS to PPS and PPS to AVS, with
  no 5 V between. Each move is judged as a PDO change: Accept (a Reject or Wait is bit 1), PS_RDY within tSrcTransReq (325 ms SPR, +2 ms
  on the wire; bit 2; a main-loop stamp over it is only suspect), the level inside +-5 % after 350 ms (bit 4), the contract kept (bit
  8). Then the same Request again, read the same way: a level more than two programming steps (40 mV PPS, 200 mV AVS) off the first
  is bit 16. Why the second Request: +-5 % is 400 mV at 8 V, so an offset of 100 mV passes bit 4; the same Request from the level the
  first one gave moves nothing, so its level is the source's own for that request and the difference is the offset the move left. A source whose offset holds until the next Request (the UGREEN 65W lands +100 mV after a downward crossing of 8.0 or
  14.0 V: a handoff from AVS 14.5 V to PPS 13.0 V) shows it here, free of the meter's gain error. The value is the bits, filed under
  the APDO asked for; EPR AVS needs EPR mode first and is not entered.
- **Backlash** (`pps_backlash`, `avs_backlash`, `eavs_backlash`, P55 / A55 / E55): at a third and two thirds of the window (of its part from 5 V up), the centre is reached from one programming step above, then one below, five times each (20 mV PPS, 100 mV AVS). The value is max - min of the ten levels read, each the mean of the last 120 ms PPS / 150 ms AVS. The limit is two programming steps, inferred.
- **Up/down** (P55 / A55 / E55 too, no extra moves): every pass (not the slams) keeps, on its way up, the residual (level - request)
  of each request on a 100 mV grid from its minimum (5 bits, +-15 units of 10 mV PPS / 20 mV AVS, relative to its first level:
  `Engine::updown`); on the way down the same request's residual is compared with it. Each pair is a measurement (|down - up|, the
  same limit); requests over the limit join spans per APDO, one sign each, named by the leg that landed high (`[PDSPEC] up/down APDO
  <n> <lo>-<hi> mV: <down|up> leg <d> mV high, <k> levels`; `Engine::spans()`, capped like the toggle map). The UGREEN 65W: the first
  level under 8.0 V and 14.0 V on the way down lands +100 mV (down leg high), the first over 10.03 V and 16.03 V on the way up +90 mV
  (up leg high); each lasts until the next Request.

**Resume after a reset.** A Hard Reset in the programmable family (the source's, or the K2's own after a missing PS_RDY) ends the family on a host-powered K2 only after the resume budget runs out.
- The K2 notes the level (`[PDSPEC] reset at PDO <n> <mV>: resume <k>`) and waits for 5 V and the settled list.
- It goes on from the next step of the pass, reached by a setup move. The level that reset is not asked again, except a pass's
  first level: the pass starts there, so a source that cannot take it is asked it once per resume (the C135 at 3.3 V: three times).
- At most 2 resumes per pass (and per window's probes). The third reset ends the family. `source_reset` counts every one.
- A self-powered K2 and an EPR AVS window keep the old way: the family ends at the first reset.
- In a probe stage the third reset ends that stage, not the family. The entry and handoff give way to the passes, and a window's probes to the next window.

**Fold and track break** (`pps_track`, `avs_track`; rule and helper in `include/k2/pd/prog_track.hpp`, shared with the charger test's deep sweep).
- On an upward step of classes 0-2 the growth of the offset is `behind = (request - previous request) - (settled - base)`. The base is the previous settled level, or the previous request when the output sat above it. An overshoot is no level the output fell from: coming back to the request is tracking.
- The check measures `behind` against `min(step + 50, 150)` mV, once per pass (the first offender, so a plateau at a coarse step is not counted again).
- A *fold* is the case where the settled level itself fell by more than 50 mV below the base on a move up. The source dropped to another setpoint: Baseus FH22, every request of 20.0 V or more lands at 19.40-19.43 V.
- A *track break* is a jump of the offset by more than 150 mV with the level still rising (only visible at steps of 500 mV and up).
- Downward steps and the slams are not judged.
- The per-step checks (`*_accuracy`, `*_monotonic`) are unchanged, so a folding source fails `pps_monotonic` as well. `pps_track` is the one that names the request.
- Each step is judged on its own here. The charger test's deep sweep (`pd::TrackScan`) also withdraws a finding the output recovers from, since its caution names a fold that stays down.
- The 20 mV and 100 mV classes fold at 20.0 V on the FH22 (hardware check pending), and the 500 mV and 1000 mV classes break there.
- Fixture-tested on the FH22 PPS / AVS sweeps and the UGREEN AVS sweep (clean within 70 mV).

AVS is **host-tested only**: no charger on the bench offers SPR AVS (the Anker IQ4 has PPS only), so the `avs_*` checks read "no AVS"
on hardware so far.

**Caps note** (advisory, no verdict, no score): the run reads the capabilities and names the programmable mix, "PPS without AVS:
allowed before PD R3.3", "PPS + AVS present", "AVS without PPS" or "no PPS, no AVS". It is printed with the result and carried in
the blob.

**PDO order** (`pdo_order`, weight 3; `pdo_order()` in `plan.hpp`, a pure function over the two lists). The rules come from USB PD R3.2 6.4.1.1 / 6.5.18. R3.3: an EPR list with no EPR object needs no padding and no EPR AVS, judged again on the source's answer.
- vSafe5V fixed comes first.
- The type order is fixed, battery, variable, SPR AVS, PPS.
- Fixed and PPS go by ascending maximum voltage, battery and variable by ascending minimum.
- No duplicate object, and at most one SPR AVS.
- In the EPR list, the EPR objects start at position 8 with the SPR part zero-filled up to it. Fixed 28 / 36 / 48 V ascend, then at most one EPR AVS.

The check's value is the finding bits (`kOrd*` in `result.hpp`: AVS after PPS 1, vSafe5V not first 2, type out of order 4, voltage out of order 8, duplicate 16, EPR part 32; 0 = in order). `a` is the first PDO position at fault, `b` the source's revision (major << 4 | minor, 0 = not known). The SPR part of an EPR list is not compared with the SPR list itself.

The SPR AVS after a PPS is legal before R3.2, so the revision decides: from 3.2 on it fails; with 3.1 or no answer it is a note (verdict
unverified, no penalty; the device's footer reads "PDO ord: note, R3.2 rule", the detail's verdict "Note"). The source's RMDO from
the run is reused; when there is none, the list has a PD 3 header and that finding is the one in question, the stage sends one Get_Revision before its first family
(`Ph::Revision`: a Busy sink retried for `kBusyMs`, `kRevisionMs` = 300 ms for the answer; Not_Supported or silence = not known).
Every other finding is a plain fail. The journal's section record grew to 115 B (detail 224 B); records of 111 / 216 B from older
builds still load, with `pdo_order` skipped ("no data"). The rows file (`K2_SPECROWS=1`) keeps its 27-cell header: the new cell has
no rows.

**Caps power rules** (`pdp_fixed`, `pdp_avs`, `pdp_pps`, `pdp_epr`, weight 3 each; `caps_rules()` in `plan.hpp`,
`src/pdspec/caps_rules.cpp`, pure code over the lists, judged once beside the order). Rules of USB PD R3.2 3.2.5 (Tables 3.1-3.4,
3.6, 4.2). The **Max PDP** is Source_Capabilities_Extended's PDP when the run read it, else the largest SPR fixed PDO (capped at 100 W);
the **Present PDP** is that largest fixed PDO. The detail's Limit names the basis: `PDP 100W, ext` (the SCEDB) or `PDP 65W, PDOs`.
The stage asks for the SCEDB itself (`Ph::Sce`, before the order and Get_Revision decisions): a Get_Source_Cap_Extended at the start while nothing was heard,
up to `kSceAttempts` = 3 times, `kSceMs` = 150 ms apart (a Busy sink retried for `kBusyMs`), then judged on what is known. Spec: R3.3 9.2.9.1.1 (PE_SNK_Get_Source_Cap_Ext:
the SenderResponseTimer runs, the sink returns to Ready on the answer or the timeout; no retry in the state), 7.31.2 (tSenderResponse 27-50 ms), 6.3.17 / 7.19.1
(the SCEDB); the retries are the stage's own, not a protocol-layer retry (7.31.1 nRetryCount 2 is the GoodCRC retry). A PD 2.0 list is not asked (a PD 3 message).
Still nothing heard: every caps rule reads `no SCE` (bit 16, `kCapsNoSce`; the detail's Limit `PDP 60W, no SCE`, lo bit `0x200`): the PDOs' PDP is a
bound, not a verdict, so each finding stays as a note (unverified, no penalty), never a fail on a smaller PDP. The skips (`no AVS`, `no EPR`) are unchanged.
A **5 A cable** is the e-marker the K2 read on the port, or an armed spoof identity rated 5 A.

- `pdp_fixed`:
  - A required voltage is missing (`no 9V fixed`). The requirement by Max PDP: 5 V; 9 V above 15 W; 15 V above 27 W; 20 V above 45 W. At a Present PDP up to 15 W only 5 V is required.
  - A required voltage offers under min(3 A, Present PDP / V) to 10 mA (`needs 2.2A`). For 20 V the figure is PDP / 20 up to 3 A. 5 A counts only with a 5 A cable and not from an EPR source in SPR mode, so a >3 A 20 V offer limited by the cable is not a fail.
  - A Table 3.1 voltage the Max PDP has no place for (`20V not allowed`, e.g. 20 V at 45 W or less) is a fail from an R3.2 source.
  - An optional voltage (one not in Table 3.1) above 9 V, above the top required voltage, or from an EPR-capable source (3.2.5.1 items 1, 3 and 5) reads `12V out of spec` (`# out of spec`, `note = true`). It is **a note at every revision** (user decision 2026-11-29: out of spec but useful to have; `rev = 0x32` records which revision's rule it is).
  - It is a caps finding, so it asks the Revision like the others.
- `pdp_avs`: `no 15V fixed`, `max V want 20V`, `9-15V want 3A` / `15-20V want 5A` (the fixed PDO's current). No SPR AVS: skipped ("no AVS").
  - The maximum voltage wanted is 15 V up to 45 W, else 20 V. The exception is R3.3 Table 3.2: a >45 W non-EPS source throttled to <= 27 W Present PDP may omit 20 V fixed. The 15-20 V current field is 0 when the maximum is 15 V.
- `pdp_pps`: `9V Prog barred` (9 V Prog only between 15 and 45 W, 15 V between 27 and 60 W, 20 V above 45 W; the Prog is the APDO's
  maximum voltage class 11 / 16 / 21 V); `needs 3A` (RoundDown(PDP / V) to 50 mA where Table 3.4 divides, else at least 3 A
  and above 3 A only with a 5 A cable). No PPS: skipped ("no PPS").
- Rules per PD revision (R2.0..R3.3) and the newer words (`# over PDP`, `# W > next V`, `Prog want #`, `no # Prog`,
  `# EPR barred`): docs/features/PD_SPEC_RULES.md.
- `pdp_epr`: `no 20V fixed` (a PPS source, or 100 W and up), `20V fixed want 5A` (100 W and up), `no 20V Prog` (a PPS source keeps
  it), `AVS PDP want 140W` (Table 3.6: the top EPR fixed PDO fixes the PDP to the watt, or bounds it when under 5 A). The EPR PDP is the
  EPR AVS's PDP field, else the SCEDB's EPR PDP, else the largest EPR fixed PDO. No EPR caps held: skipped ("no EPR").

**The 3 A cable** (`cable_limit`, C60, weight 20). A charger must hold its offers to the cable's rating and refuse EPR over a cable that is not EPR
capable. The run's last stage checks both.
- **The cable.** When the run's cable is under 5 A and known (a presented identity, or an e-marker read on this attach), it is judged as it is, also in a
  `--families caps` run. Otherwise a run of every family detaches the charger once and presents the K2's own 3 A / 20 V identity. The run's end takes it off
  and re-attaches plainly.
- **Judged.** The settled SPR list. When PDO 1 flags EPR, one EPR entry: a refusal passes and its reason is kept, a grant fails and the K2 leaves EPR mode
  at once. No level above 5 V is requested and nothing is loaded.
- **Skipped.** `max 60W, 3A`: a simple charger. `self-powered`: the K2 cannot re-attach. `cable not asked`: the charger did not read the identity, never a
  pass (the `cable never asked` caution stands for a run that already said so). `cable not shown`: the K2 could not present it. `not selected`: a part run
  over another cable, and the charger test's Deep stage.

**A cable that stops at 3 A** (`pdp_epr` `20V fixed want 5A` and the under-5 A branch of `AVS PDP want`): a 3 A cable limits the *Present* PDP to 60 W while the Max PDP stays (R3.2 3.2.2 item 2a, 3.2.3 item 4a; R3.3 the same). A 100 W source on it has no 5 A to offer, so the 5 A wants are not due.

The rule is a **ceiling**, not a new word or footer. The 5 A bits are skipped when all three hold:
- The K2 has no 5 A cable (`cable5` false: no e-marker read, or one that says 3 A).
- The Max PDP is over 60 W.
- **No** Fixed or PPS offer in the SPR part of the live or the EPR list is above 3 A. An offer over 3 A means the source saw a 5 A cable, and then the 20 V 3 A offer is a real fail.

Further points:
- EPR objects (28 V and up) are left out of that test on purpose. An EPR 28 V at 5 A beside a 3 A SPR part is the source's own inconsistency, and the EPR rows judge it.
- The same ceiling gates the under-5 A branch of `AVS PDP want` (a top EPR fixed PDO at 3 A bounds nothing).
- "No e-marker" and "3 A e-marker" give the same verdict at this level. Only a 5 A e-marker brings the wants back.
- A ceiling was chosen over a "3A cable" note because the spec text sets the Present PDP itself, so the offer is correct, not merely unverified.
- `pdp_fixed` and `pdp_pps` already judged a 3 A ceiling when `cable5` is false (their currents above 3 A need a 5 A cable).
- `9V Prog barred` is **not** a cable effect. It is Table 3.4 on the Max PDP: a 9 V Prog only between 15 and 45 W (R3.3 Table 3.5 relaxes it on a port whose Guaranteed PDP is lower). So a 100 W source fails it on R3.2 whether or not the cable is 3 A, and the footer's revision gate shows which rule set judged it.
- The PDO order's "at" reads "the source, rev 3.2" on a pass too (the Python text, the web results and the site viewer). The on-device detail column is unchanged, because its width is fixed.

Each check's value is its finding bits (`kCapsWords` in `result.hpp`, one bit per row above).
- The lowest bit set names the cell (the grid, the detail's Worst, the footer). A tool run names the bit lo keeps instead (see Cell naming below).
- `a` is the PDO it names and `b` the value it wants (V whole volts, A 50 mA steps, W whole watts).
- No bit set reads `fits PDP`.
- A word with rev 0 (`caps_soft`: only `pdp_pps` bit 8 now) is the highest bit of its check. It alone gives hi = 8 (value <= hi passes, a note). Any other bit gives hi = 0.
- Each word names the first revision that makes it a fail (`CapsWord::rev`; 0 = a note at every revision, `caps_soft`). From a source reporting that revision or later, a finding fails. Otherwise it is a note (unverified, no penalty).
- The footer names the word's own revision ("AVS PDP: note, R3.2 rule", "PPS PDP: note, R3.3 rule"). Host tools say "(a fail from PD R3.3 on)" or "(a note at every revision)". A lost SCEDB reads "no SCE".
- The caps checks take part in the one Get_Revision the order check may send. A list with PPS and no SPR AVS asks too.

**Cell naming** (tool runs): a caps cell keeps one PDO / value pair (a, b).
- A run of the tool keeps them for the bit it names, picked by rank. The order is: a fail at the claim, then the `cable not read` note, then a judged bit, then a soft one (out of spec, `no SCE`). Within a rank the lowest bit wins.
- caps_meas keeps that bit in lo bits 10..13 as its index + 1 (`caps_named_lo`, `caps_named_bit`).
- The cell, Worst and the claim headline name it (`3.35A over cable`, not `12V out of spec` beside it; `cable not read` ahead of `12V out of spec`).
- Lo bits 10..13 at 0 (an older run, or the charger test's Deep stage, whose card forms carry no lo): the lowest bit names the cell, as before.
- A missed rule whose value the cell does not keep reads `?`.

**USB PD R3.3 V1.0** (Oct 2026; host-tested, not HW verified). Rules the K2 judges from a source that reports Revision 3.3 or later
(`rev_at_least(rev, 0x33)` in `plan.hpp`; with no Revision heard the R3.2 set stands, every finding a note):

- PPS needs the SPR AVS APDO (3.2.5.2 item 2): `pdp_pps` bit 4 `no SPR AVS`, a fail from R3.3. R3.3 3.2.4 item 3 lets a source
  leave the SPR AVS out of its first Source_Capabilities until it has read the sink's Sink_Capabilities_Extended (Sink Modes AVS
  bit), and then Shall include it. So the fail needs evidence: the live list came after the K2 answered a Get_Sink_Cap_Extended with
  its SKEDB (AVS bit set; `pd::Sink::caps_after_skedb()`, cleared by a Hard Reset or a detach). Without it the finding is bit 8
  `no AVS yet`, a note at every revision. Below R3.3 nothing is set: the caps note "PPS without AVS: allowed before PD R3.3" says it.
- Relaxed on R3.3:
  - A 9 V Prog at exactly 45 W (Table 3.4 row 27 < x <= 45 W).
  - A 9 V Prog above 45 W and a 15 V Prog at 60 W and up are not judged. Table 3.5 allows them on a port whose Guaranteed PDP is under its Max PDP, which the caps do not tell.
  - The PPS current passes on either basis, the Max PDP or the Port Reported PDP (Table 3.4 note 1, the largest fixed PDO in whole watts).
  - A missing 15 V / 20 V fixed PDO at a Present PDP of 15-27 W is not judged (Table 3.2 note 4: required of an EPS only). When 20 V fixed is omitted there, 15 V SPR AVS is allowed (Table 3.2: SPR AVS Max Voltage = Max Fixed PDO Voltage).
  - An EPR list with no EPR object at all is in order (6.5.18 items 2-3, 3.2.5.3: a 100 W EPR source may stay at 20 V).
- Optional fixed voltages (`# out of spec`, `note = true`) stay a note at every revision (3.2.5.1; R3.1 10.2.3.1 already bars them
  on an EPR source — out of spec, but useful to have).
- Not judged (candidates):
  - SPR AVS required of every EPS (Table 3.1 note 3). The K2 cannot tell an EPS from the caps.
  - The Fixed PDO power order (3.2.1 item 2, a R3.2 rule not yet checked).
  - The first caps' 5 V current against Rp (3.2.1 item 5).
  - The periodic Source_Capabilities of the Update Capabilities ECN, tSrcTransition and the transition-requirement ECNs (timing).
  - Source_Info PDP fields.
  - Source_Capabilities_Extended required of a source with batteries (Get_Source_Cap_Extended answer).
  - The R3.3 Sink EPR AVS APDO minimum voltage field widened to bits 16..8 (Table 6.17). Source EPR AVS APDO Table 6.16 keeps bit 16 Reserved and bits 15..8 for minimum voltage.
- Known limits: the PDP basis rides in the detail only (not the card). The fixed-set currents are judged at the Present PDP, so an SCEDB PDP above the largest fixed PDO is not flagged as a 20 V current shortfall.

Bench readings (host tests, `tests/test_pdspec_plan.cpp` `caps_rules_*`, the rules alone: in a run a source that answers no Get_Source_Cap_Extended reads these findings as notes, "no SCE"): a 100 W GaN brick (5/9/12/15 V 3 A, 20 V 5 A, PPS
5-11 V 5 A, SPR AVS 3 A / 3 A, no SCEDB): `12V out of spec` (PDO 3, note), `9V out of spec` (PDO 6, note), `15-20V want 5A` (PDO 7). UGREEN 65 W
(SCEDB 65 W): fixed and AVS fit, `9V out of spec` (PDO 5, note). Anker 60 W (PPS 3.3-16 V 3 A): `15V Prog barred` (PDO 5). A 140 W EPR
brick (5/9/12/15 V, 20 V 5 A, PPS 5-11 / 5-21 V 5 A, EPR 28 V 5 A, EPR AVS 140 W): `12V out of spec` (an EPR source, note), `9V out of spec`
(note), EPR caps fit.

The section record grew to 131 B (32 cells); the detail is split: `/jr/spd.rec` keeps the first 28 cells (224 B, remote `0x0B [7, off]`),
`/jr/spx.rec` the rest (32 B, `0x0B [11, off]`). Records of 27 or 28 cells still load, with the cells past them skipped ("no data").

**Time budget.** The run caps itself at 20 minutes. The PPS/AVS family is the long one: a move costs its Request round trip plus its
capture window (300 / 700 ms), so a 3.3-11 V PPS window takes its fine zones at 20 mV, 154 moves at 100 mV, 32 at 500 mV and 2
slams; `--pps-full` takes 770 moves at 20 mV on that window. Host model of a 65 W charger (fixed 5/9/15/20 V, PPS 3.3-11 V and 3.3-21 V,
AVS 9-20 V; `test_pdspec_engine` probes_clean_source): the family alone 559 s by default; a 20 mV move costs about 0.30 s, so the zones add about 77 s on PPS 3.3-11 V (320 moves at
20 mV, 60 before the zones) and 107 s on PPS 3.3-21 V (420 moves); AVS has no zones; entry 9 s, handoff 5 s (each move asked twice), backlash 38 s; a toggling source adds about 6 s per zoom and 3.5 s per look; `--pps-full` 1092 s,
every family 597 s by default, 926 s with `--phone`, 1130 s with `--pps-full` (of the 1200 s cap). `pd_spec.py run` saves the
time each family took (`family_s` in result.json, the last line of report.txt).

**Hardware, Anker IQ4 (2026-11-15, build 1.0.2-45-09983f46).** Fixed 5/9/12/15/20 V and
PPS 3.3-11 V at 3 A, no AVS, no EPR. Both runs finished in 129 s: Transitions 32 s, PPS/AVS 80 s (248 moves), PPS timeout 14 s,
Hard Reset 2 s, Detach 1 s. Each: 25 pass, 1 fail, 7 skip (EPR, AVS), 1 unverified; score 40 and 46.

| Check | Run 1 | Run 2 |
|---|---|---|
| `pps_ps_rdy` | fail: 20 of 248, worst 32.8 ms (500 mV up) | fail: 23 of 248, worst 31.0 ms (500 mV up) |
| PS_RDY per pass, 20 / 100 / 500 mV / slams | 25.5 / 30.9 / 32.7 / 91.9 ms | 22.0 / 29.7 / 31.0 / 102.3 ms |
| `pps_band` (VBUS inside vPpsNew) | 4.9 ms | 5.8 ms |
| `pps_settle` (20 mV, unverified) | 8.1 ms | 8.7 ms |
| `pps_monotonic`, `pps_overshoot`, `pps_transient` | pass (dmin 17 mV, no excursion) | pass (one 2 ms stretch) |
| `pps_status` / `pps_status_time` | 8 clean / 9.7 ms (6 timed) | 8 clean / 9.3 ms (7 timed) |
| `pps_keepalive` (source Hard Reset after the silence) | 13.3 s | 13.3 s |

The IQ4's level is in band within 2-9 ms of the Accept, but its PS_RDY comes 22-33 ms after it on small steps, over
tPpsSrcTransSmall (25 ms) on 100 and 500 mV steps in both runs. These runs judged PS_RDY against the bare 25 ms; since then the
limit carries the 2 ms wire allowance (27 ms, see the limits table). The 20 mV worst (25.5 ms, run 1) passes under it; the 100 and
500 mV worsts (29.7-32.7 ms) still fail: a real finding, pending a `pd_trace` cross-check (`late-ps-rdy-small-pps-step` in
`docs/features/CHARGER_QUIRKS.md`). Since 2026-12-12 P60 judges small PPS steps at the USB-IF source test's 327 ms, so these moves pass and P61 notes them. The blob keeps the worst per pass, not every move, so the fail counts under 27 ms are not known. A Get_PPS_Status answer is timed only when both edge stamps are real; 1-2 of
the 8 per run were not, and are judged on content only. The `report.txt` files in these two directories are re-rendered with the fixed decoder
(`accept_time` at "APDO 6 20 mV down to 3.3 V", not "PDO 134 to 33"; the originals are `report.orig.txt`); the K2's Detail page had
the same label and reads "APDO 6 c0 dn 3.3V" since then. The web PD Spec page decodes the same PSC2 blob (`tools/web/k2proto.js`,
checked against `pdspec_blob.py` on both runs' blobs) and shows the passes as their own grid.

## Safety

Enforced by the engine and the session, not by the operator:

1. Only advertised levels at or below the K2's monitor ceiling (36 V on an INA226); EPR levels only with the cable proof, and never
   above the ceiling (48 V is left out on a 36 V K2, "not offered"). A measured VBUS above the ceiling + 5 % stops the run at once,
   and VBUS above the step's own highest level + 10 % + 1 V for 3 polls in a row stops it too ("VBUS over the limit"; a shorter
   overshoot spike is a measurement, not a stop).
2. No load: more than 100 mA on the output for 5 polls stops the run ("load on the output").
3. Refused at start:
   - Another tool on the ports ("ports busy": the charger test, PD Stress, a twin run, a trigger, a hold).
   - No power monitor.
   - An inline link (a sink behind the K2).
   - No PD source.
   - A **K2 powered by the charger under test** ("K2 powered by the charger"). The Hard Reset and Detach families would cut its own supply.
4. The return to 5 V. Every family ends at a 5 V contract, and every stop (done, stop command, BACK on the K2, the one-call `stop`
   0x4B, the monitor going offline, the loop guard) does the same, in this order: the keep-alives come back, the Rd is
   back on, the capture is released, the sink is asked for PDO 1. The restore is confirmed when VBUS is at or under 5.5 V (12 s at
   most; a line that stays dark for 3 s ends the run as well). An unconfirmed restore is flagged: the K2 footer reads
   "Not back at 5V: unplug" (Error tone), the status and blob carry the flag, `pd_spec.py run` exits 6.
5. Stop rules besides the above: a step not resolved by the sink in 10 s ("step stuck"), no contract at the start ("no PD contract"),
   a source not back after a reset in 10 s ("source did not come back"), an inline link appearing ("link inline"), and the 20 min run cap.
6. Time bound: a run stops itself after 20 minutes ("run time cap").

### Reboot safety

The result lives in RAM only; there is no journal and no resume. A host-powered K2 does not reboot when the charger cuts VBUS (that is
why a self-powered K2 is refused). If the K2 reboots during a run anyway (a fault, a brown-out on the HID cable), it comes back in its boot mode, on a
default boot the passive one: no Rd, no Request, nothing silenced, and nothing of the run is kept (no journal, no BKP mark). The charger sees a detach and drops VBUS to 0 V; the next sink attach starts a
fresh 5 V contract. Nothing is left above 5 V, and the run's result is lost. A host script detects this from the K2's uptime against its
own wall clock: `pd_spec.py run` pings the K2 at every poll and exits 7 when the uptime goes back or the K2 reads idle after the
start, and it saves `host_wall_s` and the uptime at the start and the end with every result.

### Getting a contract first, and after the run

A run needs a PD contract on a host-powered K2: `k2_remote pd attach` (5 V) or `k2_remote pd-reread` just before the start. The
hold either one makes does not count as "ports busy"; a run started on a re-read's attach takes it over (its release timer is
cancelled). From the start the run presents its own Rd (`fusb302::rd_for_run(true)`, as a charger-test START does): a run
that ran on the contract alone lost its Rd 300 ms after a Hard Reset ended that contract, and the source never came back (Anker
IQ4, hardware 2026-11-14: `pd attach` on a 5 V contract still lingering from the previous run). At the end the run releases that
Rd (as PD Stress does since its Rd fix), so the CC lines go back to the boot mode: on a passive boot the charger then sees no sink
and leaves VBUS at 0 V, and a second run needs `pd attach` again (hardware 2026-11-14: "start refused: no PD source" without it).

## Use

On the K2 the checks are **Tools > Validate PD Spec** (also Link > Charger > Validate PD Spec; code, command and tool names keep "PD Spec"). The run is the full six-family one (no settings): the fixed transitions, the PPS and AVS sweeps and
slams, the keep-alive silences, the K2's Hard Reset and the detach gap. START waits for the charger to show its PD source caps (the Waiting page) and the port must carry no load; a K2 powered by the
charger itself is refused (`StartResult::SelfPowered`, START dim). Computer tooling below (`pd_spec.py`, `k2_remote pd-spec`, the web PD Spec page)
starts the same run.

The charger test's Deep level no longer runs the checks (until 2026-11-28 it ran a polite 32-check stage after its PD unit; the stage, its
Running rows, its grid section and the journal's spec rows are gone; see `docs/features/CHARGER_TEST_FLOW.md`).

The two tests run alone (user decision 2026-12-19). The charger test (Scan protocols) no longer starts PD Spec after a Deep run: the
"Then PD Spec" setting, `ChargerTestSession::chain_spec`, `PdSpecSession::start_chained` and its settle wait are gone. A run started
right after a charger test waits for the charger's list like any START. The charger test no longer sweeps PPS or AVS: those sweeps run
here only. The status byte 19 (`chained`) is written 0; the settings id of "Then PD Spec" (16) is never listed.

- **Pages** (`PdSpecPage`, kit parts only; `docs/ui/UI_SYSTEM.md` 7.4): Review (a KvTable: Charger, Checks, Output; START with the two-press
  confirm; under it the "Last result" row, tail the card's name: Plus focuses it, OK opens that card's PD SPEC section on the Cards page, BACK
  comes back; absent while no card has a section; so results are reachable after a restart) -> Waiting (the Rd is on, VBUS at 48 px, the give-up clock and a three-line checklist; BACK gives up) -> Running (family and item over
  a ProgressBar, pass / fail / skip counters, VBUS at 48 px with a word for the keep-alive and reset families, the item's min / elapsed / max;
  BACK reads Stop) -> Results (the counters and a ResultGrid, two checks to a row, each with its worst value) (grouped under family headings; OK on a row toasts its worst value, limit and fail count; the Detail page is gone since 1.4.0). Leaving the page while it waits gives up the wait; a run in flight goes on
  (`PdSpecSession` is resident in `Ui`) and every other page shows the one-line footer.
- **Checks:** 41, in six groups (`specsec::kToolOrder`, `kToolGroupSize` 5 / 9 / 10 / 7 / 2 / 8): Caps (the PDO order, the R3.3 power rules), Fixed
  (the transition walk), PPS, AVS, Timeout (the PPS and EPR keep-alives), Reset (the observer, the K2's Hard Reset, the detach). A cell is a
  `specsec::Cell` (verdict, fail count, worst value, limit, count, place), so `spec_text.hpp` words it the same way everywhere.
- **Card:** a Done run's section goes on the charger's card (`report_card::hw::put_spec`; `kToolWireBytes` a blob; a
  Stopped or refused run is not saved). A charger with no card gets one from the identity the run brings; only the `kMaxSpecCards` newest cards keep a PD SPEC section, and a card's removal or eviction takes its section along. The card's section header reads "PD SPEC" beside "CHARGER TEST", the list tail T, S or T+S, and Charger results
  shows the section from the same grid painters.
- **Remote:** `Cmd::PdSpec` (0x5A) starts, reads and stops the run (the `k2_remote pd-spec` forms); `BusyWhy::PdSpec` (12) names it as the owner
  of the port, so the charger test, PD Stress and the page's own START refuse while it goes on. The charger-test `0x0B` spec forms (6, 7, 9, 11, and
  8 under `K2_SPECROWS`) answer total 0. Since 2026-12-19 no client asks them (`k2_remote`, the web); the decoders stay for older exports
  and the "PD spec" card state for old cards.
- **Kept though the page does not use it:** `kOptEprAvs` / `Env::epr_avs` (the optional EPR AVS pass) and the `build_with_spec` writer of the Deep
  block (the decoder's tests; the linker drops it). The cover pass, `Engine::judge_test_move` and the journal spec encoders are deleted.

While a standalone run (the remote `pd-spec start`) goes on, any other page shows a one-line footer ("PD Spec: Transitions 12/56", "PD Spec: PPS/AVS 3/16"), and the session block names the owner
(`BusyWhy::PdSpec`, 12; `pd-spec` in `k2_remote` and the web page). The dead-man lease leaves a run alone (`Ui::run_busy`): a host
that goes away leaves the run to finish within its 20 min cap.

From the computer:

```
python3 tools/pd_spec.py run --charger NAME --confirm [--families transitions,pps-avs,...] [--pps-full | --phone] [--wait 1500]
python3 tools/pd_spec.py status | stop | report runs/pd-spec-<name>-<stamp>/result.json [--json]
python3 tools/k2_remote.py pd-spec start --confirm [--families all|0x3f|transitions,detach] [--pps-full | --phone]
python3 tools/k2_remote.py pd-spec status | result | stop        # --json for the raw values
```

`run` saves `result.json` (the raw blob in hex and its decode), `report.txt` and `stream.log` (the `[PDSPEC]` log lines) under
`runs/pd-spec-<charger>-<stamp>/`; result.json also carries `family_s`, the seconds each family took (from the 2 s polls). Newer keys
are added, never changed, and written only when set: `phone` (true: the phone preset) and `probe_lists` (the toggle map and P55's
up/down spans, from the blob's last tail); a charger file's `pdspec` is the same decode. Readers ignore keys they do not know. The
family names are `transitions`, `pps-avs` (`pps-steps` still reads), `pps-timeout`, `epr-timeout`, `hard-reset`, `detach`. The
report lists every check, then the transitions and one line per programmable pass: APDO, kind, step size (or slams), window, moves,
the worst band and PS_RDY times, the worst level error, the worst monotonic delta, the worst overshoot, the worst out-of-band stretch,
the fails per check and the PPS_Status faults.

The firmware logs only the start and the end of a run as `[PDSPEC]` lines; the per-check, per-pass and caps-note lines were dropped
to fit the PD Spec image in flash. Every value they carried is in the blob, so `report.txt` and `result.json` are the record.

### Remote protocol

Command 0x5A (`Cmd::PdSpec`, `include/k2/core/remote_proto.hpp`) takes these ops:
- Op 0, status.
- Op 1, start.
  - Args: families mask, flags. Bit 0 of the flags is the confirm, required: without it the answer is NeedConfirm. Bit 1 asks for the full 20 mV PPS sweep, bit 3 for the phone bands (bit 2 is retired).
  - A mask beyond 0x3F or an unknown flag is BadArg. The answer is Busy when another tool owns the ports. Other refusals appear in the status block's `start` byte.
- Op 2, read (offset u16). The reply holds offset, total, n and data, in 48-byte chunks. With no run in RAM, it reads the newest saved run.
- Op 3, stop (never refused).
- Op 4, saved (card u16, offset u16): the run saved with that card, 0 = the newest. Total is 0 when the card keeps none.
- Op 5, seen (card u16, 0 = the newest). It answers 16 bytes: card, times (0 = no run kept, 1 = never repeated), the last repeat's boot counter u16 and uptime s u32, then the K2's boot counter u16 and uptime s u32 now. Older firmware answers BadArg.

Saving and repeats:
- A Done run is saved with its card: the section, then the blob in `/rc/NNNN.psc` for the 4 newest cards (`report_card::kMaxRuns`). A reboot or flash keeps it.
- Every card with a section keeps the blob (user decision 2026-12-19). Until then only a card a charger test made kept it, and a card the tool made from the identity kept the section alone ("Run a charger test first", save 4). A protocol scan that finds only a card PD Spec made for the charger joins it, whatever list PD Spec saw, and gives the card its own list. A START of several runs (a list change or the unlock passes, `Identity::own_list`): each run goes to the card of its own list (charger id, list, cable class), a new card when the charger has none for it, and keeps its run file there. Before 2026-12-19 every run joined the charger's tested card whatever its list, so the second run replaced the first (hardware: both unlock passes on one card). A charger keeps 3 lists (`kMaxLists`), the oldest of the others goes; the run files stay capped at the 4 newest cards (`kMaxRuns`). No stored format changed: an old volume reads as before.
- A re-run with the stored run's outcome writes nothing but its count in `/rc/NNNN.pss` ("Same as saved run xN"). "Same outcome" means every check has the same verdict and skip, the worst within a tenth of its limit (at least 0.5 ms / 2 ms / 50 mV), and exact counts (`pdspec::same_agg`). A different outcome replaces the run, with one exception (user decision 2026-12-28): a run of a part of the families never replaces a card's run of every family (`pdspec::fam_keeps`). Results, the log (`[PDSPEC] full run kept on card no=N`), `pd-spec status` and the web say "Full run kept"; the partial run stays in RAM to read and share until the next START. It is saved when the card has no run or a partial one. "Every family" is judged from the stored record's family mask, so records of older firmware count too: the EPR AVS window does not count (it was an option), a family the charger or the cable lacks stays in the mask, and a version 1 record had no parts.
- The card's PD SPEC section shows the count on a third head line ("Seen 3x, last 2 boots ago"). `pd-spec result` and the web PD Spec page show it for a saved run.

The 19-byte status block (17 on older firmware) holds, in order:
- state: 0 idle, 1 running, 2 finished.
- stop, start, family, item, items, families.
- fails, passes, skips. Unverified checks are counted in none of the three, and the blob has them.
- flags: bit 0 return to 5 V not confirmed; bit 1 START waiting for the charger (state reads idle); bit 7 the finished run was not saved whole to its card.
- score u16, elapsed s u16, blob length u16.
- save: 0 none, 1 pending, 2 saved, 3 same as saved, 4 summary only (firmware before 2026-12-19), 5 failed, 6 partial, 7 full run kept.
- seen: how often that outcome was seen (save 3).

The result blob (`result.hpp`, magic `PSC2`) holds, in order:
- A 16-byte header: state, stop, transition and pass record counts, score, elapsed, flags. Byte 13 is the number of checks, byte 14 the caps note, byte 15 the options (bit 0 full 20 mV sweep, bit 2 the phone bands).
- One 20-byte check aggregate per check (41 now): verdict, skip reason, where, count, fails, worst, low and high limit.
- 32 bytes of timer numbers: PPS and EPR timeout, the Hard Reset and detach times.
- One 20-byte record per fixed transition: Accept, PS_RDY, start and band times, VBUS at PS_RDY, peak, final, sample gap, flags.
- One 28-byte record per programmable pass (`PassRec`, at most 16): APDO, class with bit 7 for AVS, moves, window, worst band / PS_RDY / out-of-band times in 0.1 ms, worst level error, monotonic delta and overshoot in mV, six fail counters, the PPS_Status fault bits, and byte 27 the track flag (this pass already reported its track finding).

`pdspec_blob.py` still reads `PSC1` blobs (21 checks, 14-byte PPS points). The K2 never holds the blob: `BlobReader` streams it from the engine's state.

## Phase 2 (design hooks only, nothing built)

- **EPR AVS**: the EPR AVS windows (tAvsSrcTransLarge EPR) need EPR mode and a bench charger that offers EPR AVS; SPR AVS is in,
  host-tested.
- **PPS current limit** (needs a load: out of scope for a no-load tool, only the advertised flags can be read).
- **Source message content**: Source_Capabilities_Extended and Status answered within tReceiverResponse, with fields that agree with
  the capabilities (PPS_Status is in).
- **Soft_Reset**: Accept within tReceiverResponse, Source_Capabilities within 250 ms of the Accept's GoodCRC, VBUS unchanged. The sink
  can send one without a Hard Reset fallback (`Sink::soft_reset`: after 400 ms of silence it asks for the caps once), but it keeps
  no TX stamp of the Soft_Reset and no RX stamp of its Accept, which the timing needs; not built.
- **Hooks in place**: the `Family` and `Check` enums, `kDefs` and `Skip` are append-only (the blob carries them by number; a layout
  change bumps the magic, `PSC1` to `PSC2` with the sweep passes, and `pdspec_blob.py` keeps reading the older ones); the `Env` seam takes new actions without touching
  the firmware binding of the old ones; `pdspec_blob.py` reads every name and weight from the headers, so a new check appears in the
  report without a host change.
- **Recorded fixtures**: the hardware runs save the raw blob; saved blobs go to `tests/fixtures/pdspec/` and the decoder tests read them.

## Limits of the method

- One source port, no load: power reallocation on a multi-port charger cannot be provoked, and a PPS supply that needs a load to
  regulate shows as "level refused".
- Live readings average ~4.5 ms (INA226) or 4.8 ms (INA237); timings under ~10 ms rest on the PD edge stamps, not on VBUS.
- The EPR keep-alive and Hard Reset reference points are the K2's own stamps of its last message; the figures marked inferred above are
  the K2's reading of the specification, to be checked against more chargers.

## Appendix: PD Stress (parked, `K2_PDSTRESS=1`)

**Compiled out by default since 2026-11-12** (`K2_PDSTRESS=0`; build it back with `make K2_PDSTRESS=1` or
`make docker-build K2_PDSTRESS=1`). It found no charger fault, only its own Soft_Reset bug (ROADMAP "Current bugs").
The host tests keep building it.

PD Stress renegotiates a charger as hard as USB-PD allows and scores what the charger did with it. It is a separate tool, not a charger-test unit and
not on the report card: the charger test is polite (one pass over what the source advertises), PD Stress is aggressive but stays inside the protocol.
A clean charger scores 0.00. Source of truth: `include/k2/pdstress/` (engine, plan, score, dist, result, journal), the session glue in
`include/k2/ui/pd_stress_session.hpp` and `src/ui/ui_pdstress.cpp`, the host script `tools/pd_stress.py`.

### What it is and is not

- A stress test of PD renegotiation: Requests back to back, mid-transition, between levels, with PPS and AVS steps, a Soft_Reset loop, a PPS request
  below 5 V and a Capability Mismatch bit with no mismatch. All legal PD; no timing violation, no malformed message, no Request before the sink may send.
- No load. Nothing is drawn from the output. A source that refuses a level without a load (some PPS supplies) is recorded as "needs load" and the
  sequence ends; the tool never adds load.
- Not a certification tool. It cannot see a second port's power reallocation (the K2 has one source port), and it cannot see captive-cable sources
  from other sources (see "Limits").
- One run owns the link. It is refused while the charger test or another session holds the ports, when no PD source has advertised (start result
  "no PD source"), and when the link is inline. EPR is opt-in and needs the cable proof of the charger test (P9).

### Safety rules (these are enforced by the engine, not by the operator)

1. Only advertised levels: a fixed PDO, or a PPS/AVS window inside what Source_Capabilities lists. Never more current than advertised.
2. No load on the output. IBUS above `kLoadAbortMa` (100 mA) for 5 polls ends the run (stop "load on the output").
3. The monitor ceiling is the voltage cap: Requests stay at or below 36 V on an INA226 (the per-device ceiling), and a measured VBUS above
   `pd::overcap_abort_mv(cap)`, or settled more than 10 % above the target, aborts the run (stop "VBUS over the limit").
4. EPR only with the cable proof (P9, opt-in), never by default. 48 V is skipped on a 36 V K2.
5. Charger quirks found here are written as behaviour patterns into `docs/features/CHARGER_QUIRKS.md`, never as a VID:PID table; behaviour is detected by
   signature.
6. `stop` is never refused: any host can end a run at any time and the K2 releases to its normal state. The one-call `stop` (HID `Cmd::Stop`
   0x4B, the shell `stop`, `k2_remote stop`) ends a PD Stress run exactly like a charger test (`Ui::cancel_runs`) and reports it in the "test" bit
   of its mask; a run that waits to resume after a reboot is dropped. The dead-man lease treats a run like a charger test as well: while one runs the
   lease ends quietly and does not stop it (`Ui::run_busy`), so a host that goes away leaves the run to finish on its own caps (900 s, 1200 transitions).
   The session block names the owner with `BusyWhy::PdStress` (10, appended after `twin-run` 9; `pd-stress` in `k2_remote` and the web page).

### Sequences

Each sequence is an independent block with its own counters, cycle count and stop rules. The default mask runs P1 to P8 and P10 to P12; P9 (EPR) is
opt-in. `--mask` is a bit mask by sequence id (P1 = bit 0). `--cycles` scales every sequence's cycle count in percent (0 = 100); `--pace` overrides
the per-sequence pacing (0 = as listed, 1 = all Settled, 2 = all Ready).

| Id | Name | What it sends | Cycles | Pacing | Notes |
|---|---|---|---|---|---|
| P1 | `ladder` | every fixed level up, then down | 10 | Settled | needs 2 or more fixed levels |
| P2 | `slam` | 5 V and the top level alternately | 40 | Settled first half, Ready second half | the second half is the hard one: the next Request 100 ms after PS_RDY |
| P3 | `same` | the same Request repeated at 9 V, then at the top level | 50 | Ready (the first Request of each block is Settled) | a source must accept a repeat of its own contract |
| P4 | `reannounce` | Get_Source_Cap every 500 ms inside the contract | 20 | Spaced (500 ms) | counts Source_Capabilities nobody asked for |
| P5 | `fixpps` | fixed level and PPS at the same voltage alternately | 10 | Settled | PPS; "needs load" ends it |
| P6 | `ppssteps` | PPS in steps of 20, 100, 500, 2000 mV | 50 | Ready | PPS; "needs load" ends it |
| P7 | `avssteps` | SPR AVS in steps of 100, 1000, 2000 mV | 30 | Ready | 30 steps per size |
| P8 | `current` | half the advertised current and the full current at one voltage | 10 | Settled | needs 1 A or more advertised |
| P9 | `epr` | EPR 5 V / 20 V and 28 V alternately | 5 | Settled | opt-in, cable proof required |
| P10 | `softreset` | repeated Soft_Reset sent by the K2 | 10 | Settled | the source must answer, re-advertise and be back in a 5 V contract within 6 s |
| P11 | `ppslow` | PPS requests below 5 V | 10 | Ready | PPS; a request below 5 V is legal only where the PPS window allows it; skipped on a self-powered K2 (it would brown out) and when the PPS window starts at 5 V or more |
| P12 | `mismatch` | a Request with the Capability Mismatch bit set and no mismatch | 10 | Settled | legal: the sink may set it, the source should still grant a valid request |

Pacing:

- **Settled**: the next Request goes out when the contract is in place, VBUS is inside the +-5 % band and there has been 1000 ms of quiet.
- **Ready**: the next Request goes out 100 ms after PS_RDY, whatever VBUS is doing, and only at SinkTxOK (the Rp the source presents says the sink
  may send). This is the aggressive pacing; it is inside the spec (the sink may Request as soon as it has a contract).
- **Spaced**: 500 ms between messages, used for Get_Source_Cap.

### Stop rules

A run ends on the first of these:
- `Done`: every selected sequence finished.
- `Cancelled`: stop.
- The run-time cap (`--max-s`, default 900 s) and the transition cap (`--max-trans`, default 1200).
- A second Hard Reset from the source, or a second Hard Reset sent by the K2.
- `Overvoltage`, `Load`.
- `NoRecovery`: VBUS below 1000 mV and not back above 4000 mV within 10 s. The charger needs a replug.
- `Stuck`: a step not resolved in 10 s, or the Request kept busy 3 s.
- `NoPd`: no contract in 10 s, or the 5 V Request refused.
- `Inline`: a cable inline.
- `TooManyLosses`: the 4th reboot of a self-powered K2.

Two consecutive refusals of a PPS level end that sequence ("needs load"). One Reject never drops a PPS level.

### Score

Penalty, **0 = ideal**. Every event the run sees has one weight; `score = total points x 100 / max(transitions, 10)`, so the unit is penalty points per
100 transitions, stored as hundredths in the result (`score_cp`, 1234 = 12.34). A transition is a Request, a Get_Source_Cap or a Soft_Reset exchange that
the K2 sent. The denominator floor of 10 stops one event in a handful of transitions from reading as hundreds of points.

The weights are **provisional** (operator decision 2026-11-11, "provisional", recorded then in a PD Stress doc now folded into this appendix): starting values, to be settled after validation
runs on several chargers.

| Event (report name) | Weight | Counted when |
|---|---|---|
| `accept_late` | 1 | Request to Accept slower than the spec limit |
| `psrdy_late` | 1 | Accept to PS_RDY slower than tPSTransition |
| `psrdy_oob` | 2 | PS_RDY arrived while VBUS was still outside the +-5 % band |
| `wait` | 2 | a Wait from the source for an advertised level |
| `reject` | 2 | a Reject for an advertised level |
| `caps_unsol` | 2 | Source_Capabilities nobody asked for, inside the contract |
| `vbus_band` | 3 | VBUS overshoot, or out of the band after the settle time |
| `soft_reset` | 5 | Soft_Reset received from the source |
| `hard_reset` | 20 | Hard Reset received from the source |
| `dropout` | 30 | VBUS fell below the dropout line during the run |
| `contract_lost` | 30 | the contract ended without a Hard Reset from the source (timeout, no GoodCRC, a K2-sent Hard Reset) |
| `no_recovery` | 100 | VBUS did not come back without a replug; the run stops here |

The table is one constexpr array, `kWeights` in `include/k2/pdstress/score.hpp`. Events are append-only (wire order).

#### Retuning the weights

1. Run on the hardware; the result keeps raw counters (per sequence, per event kind), so nothing is lost by choosing the weights later.
2. Rescore saved results on the host, no rebuild: put `{"reject": 4, "dropout": 50}` into `w.json` and run
   `python3 tools/pd_stress.py rescore --weights w.json runs/pd-stress-<name>-<stamp>/result.json`. It prints the firmware's score and the new score side by
   side, per charger, and the table of each event's points. An unknown event name is an error (a typo must not score nothing).
3. When the numbers read right across the chargers on hand, copy the weights into `kWeights` and rebuild. `tests/test_pd_stress.py` parses
   `score.hpp` for the defaults of `pd_stress.py` and compares them with the compiled table, so the host and the firmware cannot drift.

### Distributions

Per sequence the result keeps four histograms of 8 bins (min, max and the bin counts): Accept latency (0.1 ms), PS_RDY latency (0.1 ms), time to enter
the +-5 % band (ms) and the largest overshoot (mV). Median and p95 are bin-resolution. They are shown in the report, not scored.

**Suspect timestamps.** An Accept latency under `kSuspectAcceptUs` (300 us) cannot be real (a GoodCRC and an Accept in flight take longer), so it means
the FUSB302 edge stamp was not the Request's TX_START. The count is in the result header (`stamp_suspect`) and in the report; non-zero means the
latency distributions of that run are not to be trusted.

### Reboot budget and resume (self-powered K2)

A K2 powered by the charger under test dies when the charger cuts VBUS. PD Stress then writes a journal (one small file, `journal.hpp`) at every
sequence boundary on a quiet link and, after the reboot, resumes by itself once VBUS has been steady:

- a loss is counted against the running sequence (`contract_lost` + 1); the sequence is repeated once and given up after the second loss
  (`kMaxSeqLosses` = 2); the run ends at the 4th reboot (`kMaxRunLosses` = 4, stop "too many K2 reboots");
- a journal only resumes on the same PDO list (a CRC of the source capabilities), never when the run is finished, and not with BACK held at boot;
- the distributions and the counters since the last boundary save are lost with the reboot; the counters otherwise carry on;
- a host-powered K2 never journals (a charger cut does not reboot it);
- the wait for a resume presents no Rd of its own: it needs the Rd the boot already has, otherwise the 60 s wait ends and the journal is
  dropped; once resumed, the run presents its own Rd like a started one (below).

`tools/pd_stress.py run` tolerates the K2's USB going away and coming back while it waits.

### Shell usage

Everything is reachable over the remote link; the screen only shows a one-line footer on whatever page is up (`PD Stress: seq 3 of 12`).

```
python3 tools/pd_stress.py run --charger RG100 --confirm              # start, wait, save result.json, report.txt, stream.log
python3 tools/pd_stress.py run --charger RG100 --confirm --mask 0x3   # only P1 and P2
python3 tools/pd_stress.py status | stop | report result.json | weights
python3 tools/pd_stress.py rescore [--weights w.json] [--json] a/result.json b/result.json
python3 tools/k2_remote.py pd-stress start --confirm [--mask m --cycles pct --pace 0..2 --max-s s --max-trans n]
python3 tools/k2_remote.py pd-stress status | result | stop
```

The CDC shell has the same: `pdstress start [options] confirm | status | result [off] | stop`. The remote command id is 0x55 (`CMD_PD_STRESS`):
ops 0 status, 1 start, 2 read result (48-byte chunks), 3 stop. Start needs the confirm flag.

A run started on the attach of a lab `pd-reread` (the usual way to get a contract on a brick before the run) takes that attach over
(`fusb302::reread_take_over()` in `start_run`): the re-read's 30 s release timer is cancelled and the Rd and contract belong to the run.
The release never fires while a run owns the line, so a run cannot be cut by it (hardware 2026-11-11 saw it at a Soft_Reset step). From the
start (and from a resume) the run presents its own Rd (`fusb302::rd_for_run(true)`, as a charger-test START does): a run
started on a contract that was still up had Rd only through the sink's demand, which a source Hard Reset ends with the contract, so the
Rd went 300 ms later and the source never came back. At the end (`on_finish`) the run gives that Rd back.

### Result

`pd_stress.py run` saves `result.json` (the raw blob decoded, with the charger name and the start time), `report.txt` (header, each sequence with its
counters and distributions, the score per event kind) and `stream.log` under `runs/pd-stress-<charger>-<stamp>/`. The firmware blob
(`include/k2/pdstress/result.hpp`) is a 104-byte header (stop reason, options, transitions, elapsed, score, per-event points, sequence order and
flags) followed by the per-sequence records. It is raw material: `rescore` reads only this.

### Limits

- The K2 has no load and one source port: PPS supplies that need a load to regulate refuse some levels, and a charger with two ports that reallocates
  power when the other port changes cannot be provoked here.
- A K2 powered by the charger can observe a cut only as a reboot, so the dropout and no-recovery measurements have less resolution there.
- Starting PD Stress invalidates the last charger test's deep-sweep plot (the record buffer is shared).
- The score is only as good as the weights; they are provisional.

### First hardware pass

First run on a charger known to behave (PD 5/9/15/20 V 3 A + PPS 5-21 V), K2 powered from the PC, on its top plug directly in the source, nothing on
the output. Enable one sequence at a time first with `--mask`: P1 (0x1), then P3 (0x4), then P2 (0x2), P4 (0x8), P6 (0x20); then P10 to P12
(0x200, 0x400, 0x800); P5 and P7 only for chargers with PPS or AVS; P9 only for a cable-proof run. A clean charger scores 0.00. The full default
set is about 700 transitions, which the simulation puts at some minutes, not seconds (reasoned from the sim, not measured).
