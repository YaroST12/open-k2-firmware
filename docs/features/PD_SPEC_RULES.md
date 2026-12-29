# PD Spec rules by revision

The caps rules PD Spec judges (`include/k2/pdspec/result.hpp` kCapsWords, kOrdWords; `src/pdspec/caps_rules.cpp`; `plan.hpp` pdo_order), with
the section that states each one in every revision we have. Sources: R2.0 V1.3, R3.0 V2.0 (V1.1 where it differs), R3.1 V1.6,
R3.2 V1.2, R3.3 V1.0 (with its ECNs). Our wording; the spec text stays out of the tree.

Updated 2026-12-13: prose pass
Updated 2026-12-29: the "cable never asked" caution (pdp_fixed / pdp_epr 512); EPR offers over the cable fail in EPR mode only (pdp_epr 64)

## The claim

The check asks whether a charger meets the revision it says it speaks.

- **Claim** = the source's Revision answer (Get_Revision, R3.1 6.3.24), kept in the PDO order cell's b.
  - With no answer, the message header claims it: 2.0 claims R2.0, 3.x claims R3.0 (the header cannot say 3.1 or later). The order cell's lo keeps it (`header_claim`).
  - Records from before the claim keep no lo. Their revision byte (ToolMeta rev, the blob's revision) is the header's.
- **EPR** raises the claim to R3.1 at least ("(EPR; header says R3.0)"). Two things count: an EPR list heard whole (kept as 0x100 in the order cell's lo), or, on any record, an EPR check measured (EPR caps rule, EPR keep-alive, the EPR AVS walk; `result.hpp epr_check`).
- A finding **fails** when claim >= its first revision (and <= its last one, for a rule a later revision replaced). Above the claim it is a **note**. Rules of R3.1 and later stay notes until a Revision answer or EPR raises the claim.
- **R3.0**: where V1.1 and V2.0 differ, whatever either allows passes (the PPS current: V2.0's table or V1.1's "3 A or PDP / V").
- **Header and Revision disagree** (a 2.0 header with a Revision answer): the answer is the claim, and the claim line says so.
- **No claim known**: no caps heard (nothing judged), or a Deep section of a run from before the claim (no header kept). A caps finding is then a note, and a PDO order finding up to R3.1 fails (as before the claim).
- **Runs from before the claim** judged at a header claim: their caps bits came from the strictest rules (R3.2's Max PDP basis, its PPS currents and rows). So fixed bit 1 and PPS bits 2, 128 and 256 stay notes there (`claim_loose`). The web judges such a run again over its kept list when it can (then they count).
- **Hard** (the cable limit) fails at every revision. **Note** words are notes at every revision.
- **Claim line**: "Claims R3.2 (Revision): 2 of R3.2's rules missed, first: <rule>" or "Claims R3.0 (header): meets R3.0". A run whose PDP rules were skipped says so ("PDP rules not judged (no SCE)").
  - The K2 shows "Claims R3.2 (Revision): 2 missed" between the Results counters and the grid, and a Claim row first in CAPS (OK: the first rule missed).
  - It fails when a rule the claim requires is missed. It counts the failed finding bits of the word checks. It is not a check of its own and is not in the tally or the score.
- The K2, the web (`tools/web/k2proto.js` pdSpecRejudge, pdSpecClaimSum) and `tools/pdspec_blob.py` (rejudge, claim_sum) judge from the bits and the claim with these tables at display. Stored runs and published files follow a re-tag without a re-run. `tests/fixtures/pdspec/word_verdicts.tsv` locks the three together.
- The web also judges a stored run's fixed and PPS cells again over the list kept beside it (`k2proto.js` pdSpecCapsRules, locked to `caps_rules` by `tests/fixtures/pdspec/caps_lists.tsv`). It does so only when the list gives back the bits the run kept.

## PDO order (Check pdo_order)

| bit | finding | R2.0 | R3.0 | R3.1 | R3.2 | R3.3 | first | between revisions |
|---|---|---|---|---|---|---|---|---|
| 2 | 5 V not first | 6.4.1 (1) | 6.4.1 (1) | 6.4.1 (1) | 6.4.1.1 (1) | 6.4.1.1 (1) | R2.0 | same |
| 4 | type order: fixed, battery, variable, then PPS | 6.4.1 (2-4) | 6.4.1 (2-5) | 6.4.1 (2-5) | 6.4.1.1 (2-6) | 6.4.1.1 (2-6) | R2.0 | PPS last from R3.0 |
| 8 | voltage order (fixed, PPS by max; battery, variable by min) | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | 6.4.1.1 | R2.0 | PPS from R3.0 |
| 16 | two PDOs of one type and voltage | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | 6.4.1.1 | R2.0 | a second SPR AVS: R3.2 |
| 32 | EPR list: SPR part zero-filled to 7, fixed above 20 V ascending from 8, one EPR AVS | - | - | 6.5.15.1 | 6.5.18 | 6.5.18 | R3.1 | R3.3: an EPR source may offer no EPR object |
| 1 | SPR AVS after a PPS APDO | - | - | - | 6.4.1.1 (5) | 6.4.1.1 (5) | R3.2 | |

## Fixed per PDP (Check pdp_fixed)

| bit | finding | R2.0 | R3.0 | R3.1 | R3.2 | R3.3 | first | between revisions |
|---|---|---|---|---|---|---|---|---|
| 1 | no #V fixed: 9 V above 15 W, 15 V above 27 W, 20 V above 45 W | 10.2.2 T10-2 | 10.2.2 T10-2 | 10.2.2 T10-2 | 3.2.4 T3.1, T3.2 | 3.2.4 T3.1, T3.2 | R2.0 | R3.2 T3.2: a throttled port (Present < Max PDP) keeps the Max PDP's set; before, the present PDP's (R3.1 10.2.4). R3.3 T3.2 note 4: 15 / 20 V at Present <= 27 W only on an EPS (not judged) |
| 2 | needs #A: min(3 A, PDP / V); 20 V min(cable, PDP / 20) | T10-2..6 | T10-2..6 | T10-2..6 | 3.2.4 | 3.2.4 | R2.0 | same minimum; R3.0 V2.0 on: at least 3 A, up to RoundUp(PDP / V) |
| 64 | #A over PDP: current above RoundUp(PDP / V) to 10 mA | 10.2.3 | 10.2 | 10.2 | 3.2.1 (1), 3.2.5.1 (4a) | 3.2.1 (1), 3.2.5.1 (4a) | R2.0 | same (R2.0: V x I over the PDP) |
| 4 | #V not allowed: a required voltage the PDP has no row for | - | - | - | 3.2.4 (3) | T3.1 note 4, T3.2 note 6 | R3.2 | before R3.2 an optional voltage within the PDP is allowed |
| 128 | #V W > higher: more power than a higher-voltage fixed PDO | - | - | - | 3.2.1 (2), 3.2.5.1 (4b) | 3.2.1 (2), 3.2.5.1 (4b) | R3.2 | |
| 8 | #V out of spec: optional voltage above 9 V, above the top required one, or on an EPR source | - | - | 10.2.3.1 | 3.2.5.1 (1, 3, 5) | 3.2.5.1 (1, 3, 5) | note | a note at every revision (user, 2026-11-29) |
| 32 | #A over cable | 6.4.1 | 6.4.1 | 6.4.1 | 6.4.1.1 | 3.2.2 (2), 3.2.3 (4) | hard | the cable cannot carry it |
| 256 | cable not read: over 3 A with Cable Off (or refused) and no cable read on this attach | | | | | | note | the source saw a cable the K2 did not read |
| 512 | cable never asked: no SOP' request for the presented cable after the re-attach and the one Hard Reset, on a source that is EPR capable, over 60 W (its SCEDB, else its PDOs) or offers over 3 A | | | | | | note | a caution at every revision (user, 2026-12-29); a simpler source needs no cable rating: nothing is said |

## SPR AVS per PDP (Check pdp_avs)

All R3.2 (the SPR AVS APDO is new in R3.2): 3.2.4 T3.1 / T3.2 and note 1 (bits 1, 2, 4, 8); R3.3 the same sections (T3.2 note 1;
the AVS currents in the generalization after T3.2). R3.3 T3.2: a throttled source at Present <= 27 W may stop at 15 V. Bit 32 #A over
cable: hard. Bit 64 cable not read (no cable read, as pdp_fixed's 256): a note.

## PPS per PDP (Check pdp_pps)

| bit | finding | R3.0 | R3.1 | R3.2 | R3.3 | first | between revisions |
|---|---|---|---|---|---|---|---|
| 2 | needs #A: the table's current for the Prog | 10.2.3.2 T10-7 | 10.2.3.2 T10-7 | 3.2.5.2 T3.4 | 3.2.1 (4b), T3.4, T3.5 | R3.0 | same rows for 9 / 15 / 20 V; a claim of R3.0 passes V2.0's table or V1.1's "3 A or PDP / V"; R3.3 also passes the Reported PDP basis (T3.4 note 1, T3.5 note 6) |
| 256 | no #V Prog: a Prog the PDP row lists is missing | 10.2.3.2 (1) | 10.2.3.2 (1) | 3.2.5.2 | 3.2.5.2 (1), T3.4, T3.5 | R3.0 | R3.3: the Progs T3.4 and T3.5 both list (9 V to 45 W, 15 V 27-60 W, 20 V above 45 W), none T3.5 note 1 bars (Reported PDP / V under 1 A); the 5 V Prog column of R3.0 / R3.1 is not judged |
| 128 | Prog want #A: a Prog outside the table carries RoundDown(PDP / V), at most the cable's | 10.2 (3) | 10.2 (4) | - | - | R3.0, to R3.1 | R3.2 bars it instead (bit 1) |
| 1 | #V Prog barred: a Prog the PDP row has no place for | - | - | T3.4 note 5 | T3.4, T3.5 ("-") | R3.2 | R3.3 moved the 9 V row to 27 < x <= 45 W; T3.5 (Guaranteed < Max PDP, not known here) allows the lower Progs: not judged at R3.3 |
| 32 | 9V out of spec: the 9 V Prog at 45 W and up (R3.3: above 45 W, where T3.5 may allow it) | - | - | T3.4 | T3.4, T3.5 | note | |
| 4 | no SPR AVS beside PPS | - | - | - | 3.2.5.2 (2) | R3.3 | 3.2.5.2 (2); a fail once the list came after the K2's Sink_Capabilities_Extended |
| 8 | no AVS yet | | | | 3.2.4 (3a) | note | the source may still add it (R3.3 3.2.4 (3a)) |
| 64 | #A over cable | 10.2.3.2 | 10.2.3.2 | 6.4.1.1 | 3.2.2 (2) | hard | |
| 512 | cable not read (no cable read, as pdp_fixed's 256) | | | | | note | |

## EPR per PDP (Check pdp_epr)

| bit | finding | R3.1 | R3.2 | R3.3 | first | between revisions |
|---|---|---|---|---|---|---|
| 1 | no 20V fixed in the EPR caps | 10.2.3.3 T10-9 | 3.2.5.3 (6), T3.5 | 3.2.5.3 (6) | R3.1 | |
| 2 | 20V fixed want 5A in EPR mode | T10-9 | 3.2.5.3 (4) | 3.2.5.3 (4) | R3.1 | |
| 8 | AVS PDP want #W: the EPR AVS PDP against the top EPR fixed PDO | T10-9 | T3.5, T3.6 | T3.6, T3.7 | R3.1 | |
| 128 | #V EPR barred: 36 V at a Max PDP up to 140 W, 48 V up to 180 W (SCE EPR PDP) | T10-9 note 4 | T3.5 | T3.6 | R3.1 | |
| 4 | no 20V Prog in the EPR caps of a PPS source | - | 3.2.5.3 (6) | 3.2.5.3 (6) | R3.2 | |
| 32 | EPR, 3A cable | | | 3.2.5.3 (5) | note | |
| 64 | #A over cable: an EPR offer over the cable's current, on the live EPR list only | 10.2.3.3 | 3.2.5.3 | 3.2.5.3 | hard | |
| 256 | cable not read (no cable read, as pdp_fixed's 256; bit 32 is not set then) | | | | note | |
| 512 | cable never asked, as pdp_fixed's 512: here only when that row holds a fail, so that it still shows | | | | note | |

Bit 64 judges the live EPR list, that is, a source that entered EPR mode over the cable. The list a source sends to an EPR_Get_Source_Cap in
SPR mode only informs: nothing in it can be requested, and the source reads the cable's EPR bits at the entry (R3.3 7.30.1.2, steps 5-12) and refuses
there (Enter Failed 1). Such a list gets bit 32 at most. This is inferred: our spec references do not say whether that answer must follow
the cable. A run stored before 2026-12-29 keeps its bit 64.

## A cable under 5 A (Check cable_limit, C60)

| value bit | finding | source |
|---|---|---|
| 1 | an SPR offer (fixed, PPS, SPR AVS) over the cable's current | 3.2.2, as pdp_fixed's 32 |
| 2 | EPR mode entered over the cable | R3.3 7.30.1.2 steps 5-12: the source checks EPR capable, 50 V and 5 A first |

Either is a fail at every revision, penalty 20. A refusal of any kind passes; b keeps the reason (Enter Failed's data byte, 0xFF = no answer, 0 = PDO 1
flags no EPR). The stage: PD_SPEC_CHECK.md, "The 3 A cable".

## Not judged

New rules and what they judge:
- Variable and battery PDOs against the PDP (R2.0 10.2.3, R3.2 3.2.5.1 (2, 4c, 4d)).
- The 5 V current against Rp in the first caps (R3.2 3.2.1 (5)).
- The EPR fixed levels a Max PDP requires and their minimum currents (R3.1 T10-9, R3.2 T3.5 / T3.6).
- The EPR AVS maximum voltage against the top EPR fixed PDO (R3.2 3.2.5.3).
- The 5 V Prog column (R3.0 / R3.1 T10-7).

On stored runs, the web adds the fixed and PPS ones from the kept list. The EPR one (no EPR PDP kept) and the K2 (no list beside the run) judge new runs only.

R3.3 and its ECNs, not observable from the caps or not asked by the K2:
- T3.5's rows by Port Guaranteed PDP (Source_Info, not read). The rules above take what T3.4 and T3.5 share.
- The EPS-only fixed and AVS rows (T3.1 note 3, T3.2 note 4). The source category is not known.
- The APDO deferral (3.2.4 (3), 3.2.5.2 (3)).
- No APDOs to a PD 2.0 partner.
- A 0 W offer after a contract above 0 W (7.9.1.5).
- Source_Capabilities_Extended from a source with batteries.
- The periodic Source_Capabilities resend.
- The responder rows of Table 7.4 (Get_Revision, Get_Source_Info). A claim above R3.0 exists only when the Revision was answered.
