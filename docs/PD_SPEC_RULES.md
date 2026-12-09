# PD Spec rules by revision

The caps rules PD Spec judges (`include/k2/pdspec/result.hpp` kCapsWords, kOrdWords; `src/pdspec/caps_rules.cpp`; `plan.hpp` pdo_order), with
the section that states each one in every revision we have. Sources: R2.0 V1.3, R3.0 V2.0 (V1.1 where it differs), R3.1 V1.6,
R3.2 V1.2; R3.3 from the notes the code already carries (no copy here). Our wording; the spec text stays out of the tree.

## How a finding is judged

- **Heard** = the source's Revision answer (Get_Revision, R3.1 6.3.24), kept in the PDO order cell's b. The message header's
  revision does not count.
- A finding **fails** when heard >= its first revision (and <= its last one, for a rule a later revision replaced). Below it, or above
  its last one, it is a **note**.
- **None heard**: a caps finding is a note; a PDO order finding up to R3.1 fails (as before the tables; an EPR layout is an R3.1
  source's at least), AVS after PPS (R3.2) is a note. No PDO order cell measured: the revision is unknown and the cells stay as kept.
- **Hard** (the cable limit) fails at every revision, heard or not. **Note** words are notes at every revision.
- The K2, the web (`tools/web/k2proto.js` pdSpecRejudge) and `tools/pdspec_blob.py` judge from the bits and heard with these
  tables at display, so stored runs and published files follow a re-tag without a re-run. `tests/fixtures/pdspec/word_verdicts.tsv`
  locks the three together.
- The web also judges a stored run's fixed and PPS cells again over the list kept beside it (`k2proto.js` pdSpecCapsRules, locked
  to `caps_rules` by `tests/fixtures/pdspec/caps_lists.tsv`), only when the list gives back the bits the run kept.

## PDO order (Check pdo_order)

| bit | finding | R2.0 | R3.0 | R3.1 | R3.2 | first | between revisions |
|---|---|---|---|---|---|---|---|
| 2 | 5 V not first | 6.4.1 (1) | 6.4.1 (1) | 6.4.1 (1) | 6.4.1.1 (1) | R2.0 | same |
| 4 | type order: fixed, battery, variable, then PPS | 6.4.1 (2-4) | 6.4.1 (2-5) | 6.4.1 (2-5) | 6.4.1.1 (2-6) | R2.0 | PPS last from R3.0 |
| 8 | voltage order (fixed, PPS by max; battery, variable by min) | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | R2.0 | PPS from R3.0 |
| 16 | two PDOs of one type and voltage | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | R2.0 | a second SPR AVS: R3.2 |
| 32 | EPR list: SPR part zero-filled to 7, fixed above 20 V ascending from 8, one EPR AVS | - | - | 6.5.15.1 | 6.5.18 | R3.1 | R3.3: an EPR source may offer no EPR object |
| 1 | SPR AVS after a PPS APDO | - | - | - | 6.4.1.1 (5) | R3.2 | |

## Fixed per PDP (Check pdp_fixed)

| bit | finding | R2.0 | R3.0 | R3.1 | R3.2 | first | between revisions |
|---|---|---|---|---|---|---|---|
| 1 | no #V fixed: 9 V above 15 W, 15 V above 27 W, 20 V above 45 W | 10.2.2 T10-2 | 10.2.2 T10-2 | 10.2.2 T10-2 | 3.2.4 T3.1, T3.2 | R2.0 | R3.2 T3.2: a throttled port (Present < Max PDP) keeps the Max PDP's set; before, the present PDP's (R3.1 10.2.4). R3.3 T3.2 note 4: 15 / 20 V at Present <= 27 W only on an EPS (not judged) |
| 2 | needs #A: min(3 A, PDP / V); 20 V min(cable, PDP / 20) | T10-2..6 | T10-2..6 | T10-2..6 | 3.2.4 | R2.0 | same minimum; R3.0 V2.0 on: at least 3 A, up to RoundUp(PDP / V) |
| 64 | #A over PDP: current above RoundUp(PDP / V) to 10 mA | 10.2.3 | 10.2 | 10.2 | 3.2.1 (1), 3.2.5.1 (4a) | R2.0 | same (R2.0: V x I over the PDP) |
| 4 | #V not allowed: a required voltage the PDP has no row for | - | - | - | 3.2.4 (3) | R3.2 | before R3.2 an optional voltage within the PDP is allowed |
| 128 | #V W > higher: more power than a higher-voltage fixed PDO | - | - | - | 3.2.1 (2), 3.2.5.1 (4b) | R3.2 | |
| 8 | #V out of spec: optional voltage above 9 V, above the top required one, or on an EPR source | - | - | 10.2.3.1 | 3.2.5.1 (1, 3, 5) | note | a note at every revision (user, 2026-11-29) |
| 32 | #A over cable | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | hard | the cable cannot carry it |

## SPR AVS per PDP (Check pdp_avs)

All R3.2 (the SPR AVS APDO is new in R3.2): 3.2.4 T3.1 / T3.2 and note 1 (bits 1, 2, 4, 8). R3.3 T3.2: a throttled source at Present
<= 27 W may stop at 15 V. Bit 32 #A over cable: hard.

## PPS per PDP (Check pdp_pps)

| bit | finding | R3.0 | R3.1 | R3.2 | first | between revisions |
|---|---|---|---|---|---|---|
| 2 | needs #A: the table's current for the Prog | 10.2.3.2 T10-7 | 10.2.3.2 T10-7 | 3.2.5.2 T3.4 | R3.0 | same rows for 9 / 15 / 20 V; R3.0 V1.1 T10-7 is looser (3 A or PDP / V), judged by V2.0; R3.3 also passes the Reported PDP basis |
| 256 | no #V Prog: a Prog the PDP row lists is missing | 10.2.3.2 (1) | 10.2.3.2 (1) | 3.2.5.2 | R3.0, to R3.2 | R3.3 moved the 9 V row: not judged at R3.3; the 5 V Prog column of R3.0 / R3.1 is not judged |
| 128 | Prog want #A: a Prog outside the table carries RoundDown(PDP / V), at most the cable's | 10.2 (3) | 10.2 (4) | - | R3.0, to R3.1 | R3.2 bars it instead (bit 1) |
| 1 | #V Prog barred: a Prog the PDP row has no place for | - | - | T3.4 note 5 | R3.2 | R3.3 moved the 9 V row to 27 < x <= 45 W |
| 32 | 9V out of spec: the 9 V Prog at 45 W and up | - | - | T3.4 | note | |
| 4 | no SPR AVS beside PPS | - | - | - | R3.3 | 3.2.5.2 (2); a fail once the list came after the K2's Sink_Capabilities_Extended |
| 8 | no AVS yet | | | | note | the source may still add it (R3.3 3.2.4 (3a)) |
| 64 | #A over cable | 10.2.3.2 | 10.2.3.2 | 6.4.1.1 | hard | |

## EPR per PDP (Check pdp_epr)

| bit | finding | R3.1 | R3.2 | first | between revisions |
|---|---|---|---|---|---|
| 1 | no 20V fixed in the EPR caps | 10.2.3.3 T10-9 | 3.2.5.3 (6), T3.5 | R3.1 | |
| 2 | 20V fixed want 5A in EPR mode | T10-9 | 3.2.5.3 (4) | R3.1 | |
| 8 | AVS PDP want #W: the EPR AVS PDP against the top EPR fixed PDO | T10-9 | T3.5, T3.6 | R3.1 | |
| 128 | #V EPR barred: 36 V at a Max PDP up to 140 W, 48 V up to 180 W (SCE EPR PDP) | T10-9 note 4 | T3.5 | R3.1 | |
| 4 | no 20V Prog in the EPR caps of a PPS source | - | 3.2.5.3 (6) | R3.2 | |
| 32 | EPR, 3A cable | | | note | |
| 64 | #A over cable | 10.2.3.3 | 3.2.5.3 | hard | |

## Not judged

Variable and battery PDOs against the PDP (R2.0 10.2.3, R3.2 3.2.5.1 (2, 4c, 4d)); the 5 V current against Rp in the first caps
(R3.2 3.2.1 (5)); the EPR fixed levels a Max PDP requires and their minimum currents (R3.1 T10-9, R3.2 T3.5 / T3.6); the EPR AVS
maximum voltage against the top EPR fixed PDO (R3.2 3.2.5.3); the 5 V Prog column (R3.0 / R3.1 T10-7). New rules on stored runs: the web
adds the fixed and PPS ones from the kept list; the EPR one (no EPR PDP kept) and the K2 (no list beside the run) judge new runs only.
