# Charger test flow: units, sessions, order

How the charger test is organised: independent units, each with a session mode (Pd or Legacy, PD-silent), the order they
run in, how the results grid and the flash journal work. Code: `src/chargertest/charger_test.cpp`; `docs/architecture/ARCHITECTURE.md`
also summarises the unit lifecycle. Hardware-verified on a Lenovo C135 (QC2/QC3 pass in the PD-silent session).
Pd mode has exactly one owner of the Request, and all Legacy units share one PD-silent attach.

Updated 2026-12-13: prose pass
Updated 2026-12-19: the PPS / AVS sweeps and the step walk left the test (PD Spec runs them); the two tests run alone

## Why

The old runner kept one sink alive across the whole run and switched its behaviour mid-way: a PD contract for the
PD groups, a 5 V "in contract" state for the legacy groups, a re-attach for the low PPS rows. Chargers that disable
D+/D- protocols while a PD contract exists failed every legacy row (Lenovo C135: QC2/QC3 pass only when no PD contract was ever made).
The PD reflexes (answer re-announced caps, re-request after Hard Reset, rescan nudge) also fought the
legacy phase. The fix splits the run into independent **units**, each declaring the session mode it needs.

## Unit contract

A unit is one protocol group (PD fixed, PPS/AVS safe, PPS/AVS low, QC2, QC3, QC3+, AFC, FCP, SCP, VOOC, SVOOC,
SVOOC65, UFCS, VIVO, EPR, ...). Every unit:

1. **Starts in a session of its own mode**: detached first (Rd off, VBUS below vSafe0V, or the USB-A port idle) and
   freshly attached. The exception: a Legacy unit following another Legacy unit continues that unit's still-open
   PD-silent session (see "Sessions"). A unit inherits only the read-only run facts from the previous unit
   (heard caps, cable, identity).
2. **Declares its session mode** and attaches in it:
   - `Pd`: Rd on, sink active. Caps arrive within ~2 s. The PD engine sends the Request within 24 ms (tSenderResponse),
     answers every caps (re-announce too), and re-requests after Hard Reset.
   - `Legacy`: Rd on, sink **PD-silent** (no GoodCRC, no Request, no re-request, no nudges). Caps may be heard and
     recorded but are never acknowledged. Ready when PD traffic has been quiet for the settle time and VBUS is steady at
     5 V (the source gave up PD). USB-A port: no CC, ready once VBUS is steady at 5 V.
3. **Runs its rows**, with a transition capture armed per row. It judges VBUS on the latest sample, not the 2.5 s display
   average. Two exceptions: a PD fixed row above 5 V is judged on the 250 ms running mean `VbusMean`
   (pattern `burst-mode-ripple-at-20v`), and a Deep legacy sweep records a window mean (see "PD row judging").
4. **Ends with a release**, and with a detach (Rd off, wait for VBUS dark, bounded) at a session boundary: back to 5 V
   (PDO 1 / D+/D- released). The release always runs, including after a failure.
5. **Reports per row** (Pass/Fail/Skip + Reason) and a unit outcome. A unit failure never stops the run. Only a
   source that stays dark past the recover limit (`ShutOff`) skips the remaining units.

Units can be reordered freely: the run order is just a list, and a list run alone attaches in each unit's own mode.
To iterate on one protocol, run a list with one unit.

## Sessions

PD and D+/D- handshakes never share an attach: all legacy probes run in one PD-silent attach, and PD comes in
another. The runner does this:

- A **session boundary** (detach, then a fresh attach) happens only where the session mode changes: Legacy to Pd, and
  Pd to PdLow (the risky low PPS/AVS rows). Consecutive Legacy units share one PD-silent attach, with no detach and no
  re-attach between them.
- Between two Legacy units, the release drives D+/D- to 0 V, then Hi-Z. VBUS must be back at 5 V and the line PD-quiet.
  The next handshake then starts `kLegacyGapMs` (500 ms) after the release at the earliest, and after at least a 300 ms
  Baseline (`kLegacyBaselineMinMs`). A >5 V row's 500 ms settle back at 5 V already spends the gap, and the engine's own
  RedetectHold guards the detection too. AFC has no wait of its own. The Review estimate counts a D+/D- row as its
  hold + 400 ms (600 ms above 5 V), a chained Legacy unit as its gap, not a detach and attach, a unit's handshake as 700 ms, no first
  wait for UFCS (`early_ufcs`), a PD row as 850 ms, a sweep point as 150 ms and each Deep cable read as 2.5 s (`kEst...`, from measured runs).
- Chain level 2 (the `chain_level` knob, default) joins live sessions across units. The SCP unit starts on the FCP unit's
  ACCP session (FCP back to 5 V, 300 ms at vSafe5V, then the SCP reads). The QC3 unit starts on the QC2 unit's session when
  QC2's last row passed, or when its 20 V row ended "Class A" with VBUS still at 12 V: QC2 orders 5 V, D+ stays at 0.6 V, and after 200 ms at vSafe5V the continuous mode starts. A join
  whose output does not come back, or whose first pulses move nothing, gets a full handshake after the 500 ms hold before any
  verdict. After a QC2 row that did not pass (Class A at 20 V) QC3 opens its own session. The QC3+ rows run in the QC3 session right after
  the QC3 unit's last Class A row, before its Class B rows, which take the session back (live, or held after "no QC3+").
  When QC2's 20 V row held 12 V ("Class A"), QC3 asks its 20 V level from its own 12 V row (`Runner::asks_top`): the top shows there, and the
  9 V and 5 V rows follow on the same session. A 20 V ask that is cut is asked again in its old place, behind QC3+; a first row on the way
  down that fails is asked again in a session of its own (`Runner::top_undo`).
  The run order changes there; the Results order does not.
- A Pd unit on an always-on port (a detach never went dark) skips its rows "no PD" without its own attach
  (`Runner::skip_absent_pd`). That applies when no PD message or list was heard in any attach of the run, after a
  PD-silent attach settled.
- A D+/D- row passes once its band has held `kLegacyHoldMs` (500 ms, the HoldMs knob), or sooner on its evidence (`Runner::legacy_proven`): a 5 V row 100 ms after the handshake when VBUS never moved, a raised row, or a QC3, UFCS or SCP row back at 5 V, after 250 ms when its last 100 ms lie within 20 mV. A port that cut its output in this run keeps the 500 ms; the one restart a charger makes within `kAccpRestartMs` (2 s) of the K2's release of an FCP or SCP session that set a level is not counted. PD rows hold 1000 ms from the band's stable start. A row at 5 V or more passes 300 ms in, without a hold, on its evidence (`Runner::pd_proven`): PS_RDY arrived, VBUS stayed within 20 mV for those 300 ms at a mean within 40 mV or 0.3 % of the request, the list is settled and the row was not asked again. It records that mean, and its capture ends there. An output that slews, ripples or sits beside its level takes the whole 1000 ms.
- Behind the run's last QC session VBUS settles at 5 V for 200 ms (`Runner::last_qc_back`), not 500: no unit follows. An attach that set an FCP or
  SCP level, a cut or a dip keeps the 500 ms.
- Between two SPR PD rows VBUS settles at 5 V for 150 ms once the PS_RDY of the 5 V contract arrived (`Runner::back_at_5v`, the sink's `back_at` stamp). After a dip, a reset,
  a list change or without that PS_RDY it is 500 ms. The list settle has its own wait.
- Behind our own EPR exit the source gives its SPR list again and the sink answers it with a second 5 V Request. The next row asks 150 ms behind that Request's PS_RDY; the exit's
  own PS_RDY does not count. A list the attach has not held for 1.5 s, or no second PS_RDY, keeps the longer wait. A row above 5 V that needs the changed plan on flash first still waits for
  the journal, which writes 600 ms behind the last PS_RDY at the earliest (`kAfterContractMs`).
- An EPR row behind an SPR PD row enters after the same 150 ms on the same evidence. If the source refuses an early entry, or an early ask behind an EPR exit, does not answer or resets, the try leaves nothing on the row: it is asked again after 500 ms
  at 5 V (an entry after a reset: the usual 2 s settle), that result counts with its usual retries, and every later entry and ask behind an exit of the run waits 500 ms (`Runner::pd_early_`, log line `[CT] early PD ask`).
  Behind the fixed 5 V row the release asks for no new contract: an EPR entry goes by the row's own PS_RDY (150 ms behind the release), an SPR row keeps the 500 ms.
- The first handshake of a session waits about 1000 ms after the PD-silent attach has settled
  (`kLegacyFirstWaitMs`). When the attach opens with FCP or QC, D+ already goes to 0.6 V inside that wait, after 400 ms of steady
  5 V without a PD frame or a Hard Reset (`kEarlyBiasMs`), so the charger's ~1.25 s HVDCP timer runs under it. D- goes to 0 V
  at the charger's drop. The source's unanswered repeats of its list are no such frame (`fusb302::pd_fresh_ms`): most PD chargers send
  them for 1 to 9 s of a PD-silent attach, and the handshake runs under them. The attach's first list, another list, any other frame
  and a list the K2 GoodCRC'd still count. A dip, a load, a PD frame or a D- that does not follow D+ releases the lines, and the unit opens its
  handshake after the wait. The first QC or FCP unit behind a UFCS unit gets the same bias inside its Baseline (300 ms), once
  the release has seen 400 ms of steady 5 V and both lines have been at 0 V for 500 ms. The wait behind the port restart that ends an FCP or
  SCP session (`[CT] port restart`, 1.5 s from the comeback at least) is a fresh attach's settle: the bias runs in it too, after 400 ms of
  steady 5 V, in front of AFC, FCP and QC. AFC then sends its first ping at the start when the port's D+/D- short is open by then. Not on a
  port that also cut its output by itself in the run. No early bias on a retry attach, after the ceiling's Rd cycle, on a self-powered K2, or on a port that
  went dark and still owes its DCP check. The QC3 return-to-5 V (below 5.8 V for 300 ms) is the release settle. The 200 ms wait after a
  QC3 entry belongs to the fast-charge engine.
- When the attach opens with UFCS, its handshake is sent once as soon as the attach has settled and no new PD frame came for 400 ms
  (`Runner::early_ufcs`). A frame of the source makes it the unit's session, about 1 s sooner. Without one the lines go to 0 V at least
  500 ms before the usual handshake, which keeps its time, its tries and its verdict; nothing of the early try is recorded. Only on a
  source that spoke PD or a port with the DCP short, not on a retry attach or a self-powered K2, and never with less than 850 ms left.
- Whatever starts a D+/D- detection (a unit, the remote trigger, a retry, a scan) finds both lines held at 0 V for at
  least 500 ms after the previous session's release. The engine itself stamps the release and lengthens the discharge
  wait, so this does not depend on the runner's gap.
- QC3 / QC3+ rows run a closed loop (docs/protocols/FASTCHARGE_PROTOCOLS.md section 1): VBUS must be stable after each batch,
  the last QC3 steps use single pulses, QC3 aims at the nearest level its steps reach (QC3+ at target - 100 mV), the pass
  band is -300 / +150 mV, and a level above the expected pulse count is an overvoltage abort. Every batch writes a Black Box `qc3-batch` mark.
- A QC3+ attempt where VBUS never leaves ~5 V (three batches of 10 pulses, still within 150 mV of the entry level) is "no QC3+
  response". The row and the group are `Skip` (`Reason::NoQc3Plus`), not `Fail`, and the group verdict is "skip, no
  response". Every reason table (card, JSON, k2_remote, web) carries the name.
- QC Class B (`Qc2ClassB`: one 20 V row; `Qc3ClassB`: 20 V first, then the 12 V and 5 V down leg, which run only after 20 V
  passed) is part of the default selection. It runs inside the QC2 / QC3 units, after their Class A rows. A Class A charger
  leaves the band `kClassAStuckMs` (1.5 s) after entering 12 V, its QC2 row `kClassAStuckQc2Ms` (0.8 s) after it when VBUS was flat
  within 10 mV for the last 300 ms (every QC2 20 V row on record that passed from 12 V left the band within 82 ms).
  - The K2's own limits stay in front of the 20 V request (the run's voltage cap and the monitor ceiling: a cap below 20 V
    gives `OverCap` before any pulse).
  - A Class A charger that stops at 12 V does not follow the 20 V request. The 20 V row (a request that times out or lands
    outside the band) is `Skip` with `Reason::ClassAOnly` ("Class A only (no 20 V)", reason 35, after `PdGaveUp` = 34,
    schema 1 maps it to "not advertised"). The rows that follow it in the ramp skip with the same reason, and no transition
    capture is stored.
  - Results and the card show the row dim with a neutral "Class A" chip (QC3B: one dim "Class A" word for the whole ramp
    once no level failed, its 5/12 V passes being plain QC3). The group stays Pass on its Class A rows. Every "Class A only"
    step counts as not offered (never a skip), and the host summary never counts it as a failure.
  - **QC3's maximum** (2026-12-28). The 20 V row's climb ends where VBUS stops moving, and that reading is the charger's QC3
    top; its record keeps it (`measured_mv`), Class A skip or pass. When every QC3 level passed, Results, cards, the web and
    the JSON summary (`qc3_max_mv`) read the QC3 line as one word, `max 12.3V`, rounded to 0.1 V. The 12 V row stops within a
    pulse of 12 V, so it is never read as the maximum. A failed or missed level keeps the level chips, and so does a run that
    never climbed (Light, QC3 Class B not selected). The Steps list keeps every step and reading.
  - A Class B charger that reaches 20 V shows a normal pass. Its chips read low to high (5V 12V 20V) on the K2, the cards
    and the web, and the Steps list follows plan order.
- The legacy/QC section of the results and of the report card shows a passive "QC4+" / "QC5" label from the card's facts
  (Qualcomm VID plus a PPS range; QC5 at 100 W or more). The label never changes what the test does.
- The shared session is kept only while the line stays PD-quiet at 5 V. If PD traffic returns, or VBUS leaves 5 V,
  between two Legacy units, the runner falls back to a detach plus a fresh PD-silent attach. A unit never runs in a
  session the charger may have changed.
- A **Pd attach wait** is bounded: after the caps arrive, the 5 V contract (the engine's Request for PDO 1, Accept +
  PS_RDY) has `kAttachContractMs` (3000 ms). When it runs out, the cases are told apart:
  - No caps at all: the unit's rows fail with `Reason::NoReattach` ("no PD after re-attach").
  - A granted PDO 1 contract (PS_RDY seen) with VBUS outside vSafe5V: `Reason::WrongVoltage` ("wrong voltage on 5V
    contract", reason 43, pattern `shared-bus-split` in `docs/features/CHARGER_QUIRKS.md`). The row's measured value is the
    HIGHEST VBUS seen during the wait, not the reading at the timeout.
  - A source-side Rp drop during the wait (caps gone, no active CC) restarts the wait once (`slow-rp-wake`: the standby
    pull-up answers ~1.1-1.7 s after a steady Rd) instead of letting the timer run on.
- **PD fixed rows run from the top voltage down** (2026-11-17). SPR fixed rows, and the EPR fixed rows inside their own
  section, are planned highest PDO first and the 5 V row last. Every row still starts from a 5 V return (the rows are not
  continuous), so each Request is an up-step from 5 V.
  - Reason: a two-port splitter (Anker, pattern `budget-reannounce-mid-run`) re-splits its budget about 4-4.5 s after
    announcing and withdraws the high rows. Asking them first catches them while the offer stands. The withdrawn wait
    (`kWithdrawnWaitMs`) runs from the last row of the unit, and the re-plan matches rows by voltage as before.
  - PPS / AVS sweeps, the Xiaomi unit and the EPR entry keep their order.
  - The result layout is unchanged: `result_layout::fixed_row` draws the chips ascending by voltage whatever the plan order,
    so the Running view still finds its running chip by `Token::mv` and the grid reads 5 V first. The Steps list stays in
    execution order.
  - Host tests: `test_fixed_pd_rows_are_requested_from_the_top_voltage_down` (`test_charger_test`),
    `test_fixed_chips_read_ascending_whatever_the_plan_order` (`test_result_layout`).
- A **programmable row dropped at no load** is a skip, not a failure (pattern `pps-off-at-no-load`, suspected, in
  `docs/features/CHARGER_QUIRKS.md`). The runner latches per Request: the sink was Accepted (it waited in Transition), PS_RDY
  was never seen for the row's own PDO and level, and the highest current the port drew.
  - A PPS / SPR AVS / EPR AVS row whose source is then lost (after the one retry) with VBUS under 85 % of the row's level
    and a current under `kNeedsLoadMaxMa` (50 mA) ends `Verdict::Skip` / `Reason::NeedsLoad` ("needs load", reason 44),
    measured = the collapsed VBUS.
  - It is no chain skip: the other levels run once the source is back (Releasing waits for it, as for Lost).
  - Everything else keeps its reason: a fixed row (Lost), a seen PS_RDY (Lost), a current over `kLoadAbortMa` (Inline), a
    Hard Reset (HardReset), a Reject, a low-edge cut (CutRecovered).
  - On the results tab the PPS chip reads "needs load" in the skip style, and the group summary does not count it as a fail.

## What a legacy 5 V row proves

5 V is what every source delivers with no protocol at all, so a legacy row never passes on VBUS alone. A row passes only
with the charger's own answer. A unit whose first (detection) step gets nothing back, and none of whose rows passed, was never
offered. Every row is a `Skip` (`Reason::Request`, the engine's word in the detail, read as "no reply"), dim and never
counted as a fail. The unit is one "No reply" cell in the Running grid and one "No reply" word in the Results grid and the
card (`ct::no_reply`, `result_layout::is_no_answer` / `is_absent`). A unit that answered its first step and failed a later one
stays a `Fail` with the engine's word, as does a request the guard refused (Inline, over the limit).

| Protocol | The 5 V row passes when | A plain 5 V source (no D+/D- reply) gives: all Skip "no reply" |
|---|---|---|
| QC2, QC3, QC3+ | the HVDCP handshake completed: D+ at 0.6 V, D- released, and D- fell by at least 350 mV (the charger opened the D+/D- short, about 1.25 s later); QC3/QC3+ also entered continuous mode | Skip, no reply (no handshake); QC2 Class B and QC3 Class B follow with the same words, never "Class A only". A handshake that completed and a later level that fails stays a Fail |
| FCP, SCP | the ACCP register exchange was answered (an unanswered read or write aborts the row; SCP at 5 V ends as "detected" once every identifying read answered) | Skip, no reply (nothing answered the first exchange) |
| AFC | the ping byte was answered | Skip, no reply |
| UFCS | the charger acknowledged our frames and sent its output capabilities | Skip, no reply (no handshake / no response) |
| VOOC, SVOOC, SVOOC65 | the adapter clocked its identification command (0xA8, 0x68 or 0x88, or the same byte shifted one bit) after our wake: Pass "detected", the session ends at once and nothing is ever answered (no trigger, no level change). One session decides all three rows (below) | Skip "no answer" (never clocked after either wake, not a fail) or Fail no response (frames, no opener); the other two family rows skip with the same words |
| VIVO | the charger sent a reply frame (cmd 0x08) or its entry notice (cmd 0x55); any other frame, including the K2's own request echoed back through a D+/D- short, is ignored | Skip, no reply |

QC2 detection reads the D+/D- state, not the voltage. A DCP or BC1.2 charger keeps the lines shorted and D- stays at
0.6 V, an Apple divider holds D- at 2.7 V, and a bare pin reads 0 V. None of them is a QC charger, and none of them lets
D- fall from 0.6 V after the 1.25 s wait, so the engine never reaches the QC states (`fc_engine.cpp` HsBias / HsWaitDrop,
`qc::handshake_initial_ok`, `qc::handshake_dropped`). QC3 and QC3+ 5 V prove the HVDCP handshake plus the entry into
continuous mode. The later rows of the same unit prove the pulse response (a QC3+ attempt where VBUS never moves
is `Reason::NoQc3Plus`, a Skip).

Host tests: `test_charger_test` (`test_silent_source_fails_every_handshake_row` runs every legacy unit against a silent
5 V source and expects no pass; `test_answered_handshake_passes_the_5v_row` expects a pass once the handshake is
answered), `test_fc_engine` (`plain_sources_are_not_qc`, `hvdcp_5v_needs_the_handshake_and_passes_with_it`) and
`test_fc_vivo` (`own_echo_is_not_a_charger`).

### VOOC family "detected" and the legacy skip rules (2026-11-11)

The K2 answers no VOOC command (operator rule: never risk a SuperVOOC adapter switching to 11 V at up to 11 A), so a
VOOC row can only prove that the adapter speaks the protocol. Its verdict is **Pass, "detected"** (`fc::Fail::Detected`
in the row's detail, like the SCP 5 V row). The K2 asks for no voltage, and VBUS stays in 5.0-5.5 V (above 5.5 V the session
aborts with `Overvoltage` and releases the lines). The card and Results show the word "detected" instead of a level.
The Trigger page's scan (`fc scan`) says the same: a detected session counts as answered and its row reads "detected",
with no voltage, and it does not enter the scan's maximum.

- **One session for the family** (pattern `vooc-family-same-wake`): VOOC, SVOOC and SVOOC65 open with the same wake and
  the same ident (0xA8 on the 120 W brick), so one ident cannot tell the variants apart. The first family row that runs
  decides the others. "Detected" passes them. "No answer" (never clocked after both wakes) or "no response" (frames, no
  opener) skips them with that reason. They keep their names and run no session.
  - A charger that never clocked is silent only after both wake shapes (the 80-step burst, then the 13-period train).
    Each is listened to for 0.8 s on still lines, 1.6 s once D+ moved or the VID is OPPO / OnePlus / vivo, with a 2.0 s rest
    between: 3.6 s or 5.2 s plus the wake plays and the 500 ms hold, once for the family.
  - "No answer" is a skip, not a fail: the grid folds the family into "No reply", and the card tone and the summary count no fail.
  - The device footer reads "No answer to either wake". The card, web and summary read "no answer to either wake, unloaded"
    (a charger that speaks VOOC only with a load behind it looks the same, so the run cannot tell the two apart).
- **VOOC family ident (every level, `Evidence::vooc_ident`).** The family detection only listens and ends at the first
  opener it hears (0xA8, 0x68, 0x88 or their one-bit-shifted forms; the handshake open is unchanged;
  `fc::Engine::vooc_ident()` -> `fctrig::Status::ident` -> `Input::fc_ident`).
  - The Runner keeps it for a VOOC-family row that passes `detected`. Results shows it as a `VOOC id` row ("0xA8") beside
    the rows' "detected", and the run summary as "VOOC family ident 0xA8". One ident proves the family, not the variant.
    It is not journaled and not on the card.
  - Behind the Link's inline latch (a drawn load or a sink's own Request: the only causes since 2026-11-15)
    the engine refuses the family, so neither the ident nor the Deep stage is reachable there (`test_fc_engine`
    `vooc_never_inline`).
- **OPPO test = detection + SuperVOOC ceiling stage (Medium and Deep, `Options::svooc_cap`, `State::Ceiling`).** It is the Vendor
  modes test of an OPPO / OnePlus charger.
  - Light is detection and the ident reply only (Wake, Listen). `with_level` turns the ceiling stage on for Medium and Deep
    (keeping the mode, usb-a included) and off for Light, and the Runner also checks the level, so a Light run stops at the
    detection and its ident.
  - On screen the detection unit keeps its VOOC chip. During its frozen Wake + Listen window the chip reads "OPPO: listening"
    (one coarse window: nothing paints inside it). The stage's own step reads "OPPO test" with the live phase "Trigger". The
    trigger's top step is a fact, not a verdict (sustained or not at 11 V is the stress tests' business).
  - After a VOOC-family pass a Medium or Deep run may run one more step at 5 V: the guarded SuperVOOC trigger (`svooc_trig`,
    Probe profile, 12 s cap). It answers the adapter's 0x82 polls like a phone and walks a 4-rung 0x86 ladder (100 mA per
    count: 0x00F 1.5 A, 0x028 4.0 A, 0x03F 6.3 A, 0x06D 10.9 A). The first escape comes on the 12th poll (0.52 s) and one every
    6 polls (0.26 s) after it, so all four are asked within about 1.0 s of the ramp end (06D about 2.6 s after the wake, its
    kept polls done by 2.8 s), before a no-load adapter's stop at about 3.3 s (`svooc::kProbeEscGapPolls`).
  - The **measured ceiling** is the highest 0x86 word the adapter kept the session going under. The Results tab shows it as
    `SV cap` ("<=11.1V 10.9A 121W": the highest VBUS the trigger saw, the claimed ask and the claimed power, VBUS x ask in
    whole watts; the watts need both numbers; `svooc_ceiling::format_row`, two grid lines at most). The shell and the web
    read the full words (`format_cap`: "<=11.1V, 10.9A 121W claimed", with the stop time, the full abort phrase and "claimed";
    user 2026-11-30, tiers QR < K2 < web).
  - The ceiling is the K2's own ask that the charger did not abort, read from the protocol. It is **not a drawn current** and
    the watts are not a drawn power. The K2 never loads the charger (the trigger's 50 mA guard and 12 V abort stay).
  - Modes: `off` (Light, Medium), `on` (Deep; the trigger's start guards must pass), `usb-a` (accepted and run as `on`).
    Since the latch policy of 2026-11-15 the charger test waives nothing, so the wire value, the CLI flag and the web mode
    stay for compatibility and do nothing. The run's inline checks see only a load or a sink's Request, and the START hint
    asks for an empty other port.
  - The stage starts only once D+/D- are free (`svooc_trig::lines_free()`): the family session's release holds them at 0 V
    for 500 ms first.
  - An adapter that talked and then sent no edge for `kQuietMs` (500 ms) ended the session (every no-load session so far,
    ~3.3 s after the wake). The stage stops the trigger and reads `stopped` (web "stopped at 3.3s, <=11.0V, 10.9A 120W
    claimed", K2 "<=11.0V 10.9A 120W"), a normal outcome.
  - A refusal, a missing adapter answer or an abort ends the stage with its reason, and the ceiling stays what had been
    accepted before. An abort reads "aborted: <cause>, ..." on the web ("aborted: sink, <=8.0V, none claimed": no ask, no
    watts). The K2 row puts the cause in the watts' place ("<=12.0V 10.9A edge storm", user 2026-11-30), "W aborted" when
    none was recorded and "<=8.0V none aborted" without an accepted ask. When the run's own guard (inline, monitor) stopped
    the trigger, the recorded cause is that guard's, not the trigger's "stopped".
  - While the trigger runs (exit watch included) the Link counts the adapter's VBUS ramp as the K2's own (`own_contract`),
    so the PD-silent session's missing contract is not read as a foreign rise (hardware 2026-11-15: the Rise latch, retired
    since, took the Rd off and the brick dropped VBUS). `V max` is one number, the trigger report's `vbus_max_mv` with the
    exit watch included.
  - If the adapter drops its output after the stage (VBUS under vSafe5V for `kDropMs`, 200 ms, in the release), the run brings
    it back with its unit boundary, Rd off and on (detach, then the next unit's attach), and goes on with the result kept.
  - The stage is not journaled (a resumed run skips it) and does not change the card format. The text appears in the Results
    row, in the `--json` readout (`k2_remote.py charger-svooc-cap`, whose reply also carries the ident byte), in
    `charger-test results` / `summary` (the export's `svooc` key, read when the plan holds a VOOC-family row) and so in the
    `ct_start.py` summary, in the web dashboard's run summary (`K2Remote.chargerSvoocCap`) and in the log.
  - A plain VOOC charger yields "no adapter" because the family detection cannot tell VOOC from SuperVOOC. `quiet()` covers
    the stage: no flash writes while the wire is held.
  - Shell: `k2_remote.py charger-svooc-cap [off|on|usb-a]`, `ct_start.py --level medium|deep [--svooc-cap usb-a]` (a bare
    `--svooc-cap` means medium; a deep run always sends its mode; usb-a is a no-op here; light refuses it).
  - Host tests: `test_svooc_ceiling`, `test_charger_test` (ceiling stage cases), `test_result_layout`
    (`test_svooc_ceiling_note_row`), `test_remote_proto` (`test_charger_svooc_cap`), `tests/test_k2_remote.py`
    (`ChargerSvoocCapCli`).
- **No cable identity.** The VOOC family wears no spoofed e-marker: it attaches PD-silent like every Legacy unit and shares
  the session with the units around it. With an identity on the lines the chip runs Auto-CRC, GoodCRCs the source's
  Source_Capabilities and never sends a Request, and a PD source Hard Resets about once a second (OnePlus 120W USB-C,
  2026-12-29; CHARGER_QUIRKS, OnePlus / OPPO section). The OPPO SOP' AUTH challenge (0x22D9A11F) is not answered. The
  `charger-svooc-cap` reply keeps its `oppo` and `oppo_auth` bytes, now always 0; the host tools still read them from older
  firmware. Not verified on hardware.
- **AFC, FCP, SCP:** an unacknowledged first exchange (`Unsupported`) skips the unit's other rows.
- **SCP, setpoint acked but VBUS flat:** the row fails "acked, no change" (`fc::Fail::NoChange`) `fc::kScpNoChangeMs` (2 s) after the
  script's last write when the step is at least 300 mV and VBUS has moved under 100 mV toward it (either direction; the 5 V detect
  row has no step). A charger that follows does so within about 150 ms of the Vset ack (4.5 V trace: ~500 mV), so 2 s is a 10x margin.
  A charger that starts later keeps the old path (the 12 s band wait). The unit's other pending raise rows (above 5 V) are then skipped
  as `request failed` with the same detail, and the 4.5 V and 5 V rows still run. Host tests: `test_fc_engine`
  (`scp_acked_write_with_flat_vbus_ends_early`), `test_charger_test` (`test_scp_ack_without_voltage_ends_early_and_skips_the_raises`).
- **SCP, output stops above the set:** a down set whose VBUS moved and then stopped above the target ends "set not taken". From 12 V or less
  that is `fc::kScpStoppedMs` (800 ms) within 20 mV after the stop, when the set readback is not the target. From above 12 V, or with the
  target read back, it is 2 s after the last write.
  FCP and AFC need no such rule: FCP's Band phase times out in 3 s, and AFC's phases already tolerate a late rise.
- **A skipped sibling's words:** a unit's skipped rows carry `Reason::Request` and the first row's `Fail` in the detail (the VOOC
  family: "no answer"). Readers say the detail's words, never the bare "request failed" (device detail line, run summary,
  web grid title).
- **UFCS:** no answer to the opening exchange (`NoResponse`) skips the unit's other rows.
- **UFCS, accepted but never ready:** a row whose Request was accepted and got no Power_Ready in 600 ms (`fc::Fail::NoReady`) is asked once more
  (`Runner::ready_hold`): a new handshake and the same level, after 500 ms of steady 5 V, or after the port restart when the K2's reset cut the
  output. The second try decides the row. If it ends the same way, or gets no answer at all, the row fails "no ready answer"; a row whose
  second try could not run (VBUS gone, the run stopped) fails with it too. The log has `[CT] UFCS retry row=` and, on a pass, `passed on the
  second try`. A Deep sweep starts again from its first point. A self-powered K2 does not ask again. Host tests: `test_charger_test`
  (`test_ufcs_no_ready*`), `test_fc_ufcs` (`no_power_ready_replay`). Not verified on hardware.
- **VIVO:** a first VIVO row with no frame in its entry window (`NoResponse`) skips the other VIVO rows.

Host tests: `test_charger_test` (`test_vooc_family_shares_one_session`,
`test_vivo_no_response_skips_the_other_vivo_rows`), `test_fc_engine` (`vooc_ident_is_detected_and_nothing_is_answered`,
`vooc_other_commands_are_never_answered`, `vooc_all_ones_frame_is_nothing_heard`, `vooc_never_inline`,
`vooc_stop_releases`, `vooc_wake_forms_alternate`, the opener set in `test_vooc`).

### OEM power levels by their watts (2026-11-18, host-tested)

OEM protocols are read by the power levels they name, never by a protocol version. The one table is
`include/k2/chargertest/oem_watts.hpp` (`kLevels`, provenance in its header). Its twins are the Python `tools/oem_watts.py` and the web
`tools/web/ctgrid.js` and `docs/site/r/card.js`. All are checked against `tests/fixtures/oem_watts.txt`.

- **VOOC family.** Once a run has ended, Results shows the family as one group: the detection chip (the "detected" row) and then
  one chip per level, `VOOC 20W`, `SVOOC 50W`, `SVOOC 65W`, `SVOOC 100W`, `SVOOC 120W`. The Running grid keeps
  the unit rows. A family that never answered folds into the "No reply" row as the one word `VOOC`.
- **What a level can say.** The K2 draws no current, so a level is claimed, not measured:
  - *claimed*: the Deep ceiling stage kept the session going under an ask of at least the level's watts
    (claim = `vmax_mv x word x 100 mA`, rounded to whole watts). Its chip is green (user 2026-12-23).
  - *not reached*: the ceiling run ran its course (judged, stopped, time cap) below the level. Dim.
  - *not tested*: anything else, including every level of a Light run (detection only, at 5 V) and VOOC 20W
    (the ceiling stage only asks SuperVOOC words). Struck, and listed in Results' `Skipped` lines.
  The Results footer of the level row reads `up to 120W claimed`, `50-120W not reached` or `50-120W not tested`.
- **SCP and UFCS** chips carry the watts the protocol names: SCP from its current write (`10V 22.5W`), UFCS from the
  mode's current (`11V 44W`). Within a family the run summary ranks by those claimed watts (`SCP 22.5W`).
- **AFC and FCP** name no current in the exchange the K2 makes, so they keep volts only. QC keeps its versions.
- The same text appears in `charger_summary.py` (a `VOOC levels` line), the web grid and the report-card page. A saved card keeps
  all three VOOC groups (no card or QR encoding changed). Every view of it folds them into ONE `VOOC` group, its lead
  (`report_card::vooc_lead`: the first pass, else the first fail, else the first held). The device's Report cards page shows one cell
  with the counts. `charger_summary.py` does the same. The card page also lists the levels from the Deep block's ceiling.
  The device page has no level rows: the card record holds no ceiling (the Deep block lives beside it). The card JSON keeps the three group keys.

Host tests: `test_oem_watts` (C++ and Python, one golden), `test_result_layout` (`vooc_family_reads_as_watts_levels`,
`levels_footer_names_the_top_claim`), `test_ui_charger_test`, `test_ui_no_truncation`, `test_charger_summary`,
`test_card_tone` (`test_the_vooc_family_counts_once`), `test_report_card_json`
(`test_summary_folds_the_vooc_family`), `test_ui_capture` (`cards_vooc_rot0..3`), `test_ctgrid.mjs`, `test_cardpage.mjs`.

## A port that cuts its own 5 V rail: retry within a window (2026-11-15, host-tested, hardware check pending)

Pattern `usb-a-no-load-auto-off` (`docs/features/CHARGER_QUIRKS.md`): a USB-A port with no load cuts VBUS every ~7.0 s at 5 V (to ~2 V for about
1 s, then back at 5.1 V). It never cuts above 5 V (CUKTECH 120W A port, A-to-C cable). Without a rule, every
legacy row in flight at a cut reads "source lost" (SCP 5 V, VOOC, SVOOC, QC2 5 V), and the rows that straddle the dip read
"no response" or "timeout". These rows say nothing about the charger, so the Runner treats them as casualties of the cut, not verdicts.

- **A cut** is a fall of VBUS under `kCutMv` (3 V) that starts from at most `kCutNoAboveMv` (5.5 V), ends at the first
  vSafe5V sample, and lasts `kCutMinMs` (200 ms) to `kCutWindowMs` (2 s). The window is about twice the cut seen and far under the
  7.0 s period, so a source that is gone (no comeback inside the window) is told from a cut. The 200 ms minimum leaves out the instant 0.65 V
  dips of the fast VBUS reading. The tracker runs in legacy mode only (`Runner::track_cut`, from every poll).
- **A casualty** is a legacy, non-PD step that would fail (Lost, Timeout, Request or Voltage) while its VBUS never went above 5.5 V
  (a raised level is never a casualty: the port does not cut it). Lost qualifies on its own; the other three need a fall seen in
  that row. The verdict is held, the row goes Pending and Releasing waits for the output to come back (`cut_hold`).
- **The retries**: once VBUS is steady at vSafe5V after a dip of 200 ms to 2 s, the held row is asked again from the start of
  its step (`cut_resolve`, log `[CT] cut retry row=<i> dip=<ms>ms try=<n>`, `Evidence::cut_retries` + 1). Each row gets up to
  `kCutRetries` = 3 retries (decided 2026-11-15: the port cuts every ~7 s and a long row can meet several). A retry that passes is a plain pass.
- **The last retry cut too** is a skip, never a fail: `Reason::PortCuts`, "port cuts without load" (a plain Skip in the
  grid, the card and the summaries; `[CT] cut retry row=<i> cut again after <n>: skip`).
- **A real failure keeps failing**: VBUS not back within the window (a long dip, a gone output), the protocol wrong after a
  clean comeback (the retry's own verdict stands), or a dip shorter than 200 ms (no cut).
- **A retry that gets no reply** (the unit never answered: `never_answered`) is a skip that names both facts: `Reason::CutNoReply`,
  "VBUS lost, no handshake", for the row and the unit's other rows (detail = the retry's engine word; card cell "VBUS lost";
  `[CT] cut retry row=<i> no reply after <n>: skip`). A silent VOOC family keeps its "no answer": its detection fits one clean window.
  The run asks an output that went dark (under 1 V, a restart) again only a fresh attach's settle (1.5 s) after it came back.
- **The period** (`Evidence::cut_period_ds`, the median gap between the last eight cut onsets, `[CT] cut period=<ms>ms n=<n>`) is
  recorded once two cuts were seen. The run does not start a row at a scheduled moment after a cut. Instead it keeps the 5 V-held
  steps of the protocols the port answers, or does not answer (apart from the raised-target rows described below), inside one
  clean window (`kCutStepBudgetMs` = 5500 ms). A retry starts ~0.15 s after the comeback and the next fall comes ~5.86 s after it
  on the CUKTECH USB-A port (period 7.04 s, dark ~1.0 s).
  - Step times on that port (2026-11-15 run, `[FC] start` to the verdict): FCP 2.55 s, SCP 5 V 3.3 s, AFC 0.6 s (a raised level),
    VIVO 2.0 s, QC2 5 V 2.4 s, QC3 and QC3+ 5 V 3.6 s, UFCS 5 V 1.2 s. All fit. `test_fc_engine`, `test_fc_vivo` and `test_fc_ufcs`
    hold the silent worst cases (no handshake, handshake but no answer, no UFCS / VIVO reply, no Power_Ready) to the same budget.
  - The VOOC family (VOOC, SVOOC, SVOOC65) was the only one that did not fit (a silent session ran 10.5 s, 5.8 to 6.4 s per attempt
    before a cut hit it). Its detection is now 2 tries, 2.0 s rest and a listen of 0.8 s on
    still lines (3.6 s) or 1.6 s once D+ moved or the VID is OPPO / OnePlus / vivo (5.2 s, `fc::kVoocDetectMaxMs`, tests
    `tests/test_fc_engine.cpp`, `tests/test_charger_test.cpp`).
  - The exception is a class: any raised-target row the adapter never answers sits at 5 V until the row timeout (12 s, QC2 15 s),
    longer than one clean window. The SCP 10 V row is the one seen (a cut hit it at 46.4 s and the retry waited out the 12 s without
    a cut). A VIVO source that sends its entry notice but acknowledges nothing ends NoBand after 5.7 s (`test_fc_vivo`).
  - An SCP setpoint that is acked while VBUS stays flat now ends after 2 s instead of the 12 s (see the legacy skip rules). The 10 s
    that follows each unanswered raise is the charger's own output reset and PD re-announcement (`output-reset-after-unanswered-scp`),
    waited out on purpose, so the saving is in the rows not asked.
  - The SCP 4.5 V 5 A and 5 V 4.5 A rows were never measured at 5 V on hardware.
  - Open decision: a start schedule (begin a 5 V-held step right after a cut once the period is learned). Waiting for the comeback
    costs the same time as being cut and retried (the span lost is identical), so a schedule would save no time and only spend fewer
    retries. The retry already is a start right after a clean comeback.

Export: the retry count rides in bits 3..7 of the schema-2 page header's PS_RDY timing byte (offset 40; the 42-byte header and its
one row fill the 58-byte frame), saturating at 31. `k2_remote` and the web decoders show it as `evidence.cut_retries`, and
`charger_summary` adds "Port cut at 5 V: N retries of steps lost to a cut". The period, the report card and the on-flash journal do not carry it.

Limits: a protocol the port does not speak, with a timeout longer than the ~6 s clean gap, reads "port cuts" (the retry meets the next
cut). A cut hidden inside a blocked handshake is not seen, so the run never infers casualties from the period alone. A real brownout
at 5 V that comes back within 2 s is asked again (up to three times).

The 5 V gates wait out a cut too (CUKTECH USB-A, hardware 2026-11-15: the run's first Baseline read the first sample of the port's fall,
4.65 V, and ended "5V release failed / UNSAFE: unplug source" on a healthy source).

- `Runner::track_dip` follows VBUS readings from 1 V up to vSafe5V (`dip_reading`, `kDipMinMv`). While such a dip is open for less
  than `kCutWindowMs` and fewer than `kCutRetries` dips came back before, the Baseline (the run-start check included), the Releasing
  window and the legacy row sag adoption wait for the comeback and check again. A source that comes back is adopted (the session the
  port's own restart bumps, up to `kDipTailMs` after the comeback).
- START itself reads a dip as a cut under way (`start()`, `restore()`: the 5 V gate is the same wait). `cut_hold` also holds a row
  whose engine failure lands on the poll of the fall's first sample.
- Still a stop: VBUS above the release level, VBUS under 1 V (no source), a dip that does not come back inside the window, or the
  same dip repeating more than the retry count.
- `Runner::preview` (one reading, used by the confirmation page and `tools/ct_start.py` preflight) refuses a dip like any other
  non-5 V reading. The UI and the script re-read before refusing.
- Host tests: `test_charger_test` (`test_cut_in_the_row_then_a_clean_retry_passes`, `test_several_cuts_in_a_row_then_a_clean_retry_passes`, `test_every_retry_cut_is_a_skip_not_a_fail`, `test_a_loss_that_does_not_come_back_in_the_window_is_a_fail`, `test_the_7s_cut_sequence_over_the_5v_steps_of_the_cuktech_run` `test_a_protocol_failure_after_a_clean_comeback_is_a_fail`, `test_a_silent_vooc_family_on_a_7s_cut_port_ends_no_answer`, `test_the_10_unit_run_over_every_cut_phase_ends_as_without_cuts`, `test_a_cut_in_the_first_baseline_waits_for_the_comeback` (the first cut in every 100 ms of the first 2 s, START inside the dark, the fall's first sample at 4.65 V), `test_a_baseline_dip_that_does_not_come_back_still_stops`; engine step times in `test_fc_engine`, `test_fc_vivo`, `test_fc_ufcs`).

## SCP and UFCS rows follow what the charger reported (2026-11-08)

START plans the fixed rows of both units, because nothing is known of the charger yet (`Runner::build` / `preview` hand the
planner no `Input::fc_caps`). The unit's first row, the 5 V one, is the same either way and reads the limits. The SCP
session reads the adapter's voltage and current registers. The UFCS session receives Output_Capabilities (`fc::Caps`,
kept by the engine after the session ends, `fctrig::caps()`).

When that row passes, `Runner::replan_fc` plans the unit again with the reported limits, once per unit. It replaces the unit's
block of rows in place (the cursor and the rows before and behind it keep their place), records the new Skip rows, and calls
`Env::plan_changed()` only when the rows changed. A failed first row, a frozen plan, or a block that does not fit the plan's
capacity leaves the fixed rows. A first row that was lost to a port cut and passed on its retry (see "Port cuts") replans
exactly as an unretried pass does: the retry's session reads the limits again and the same `replan_fc` runs.

The SCP rows follow the reported maximum voltage and current only (2026-11-15). The reported minimum is no gate, and the
currents are asked at no more than the reported maximum, so a first row that passes never costs a row that a failed first row
would have run (CHARGER_QUIRKS.md, CUKTECH USB-A port SCP limits).

| Unit | Rows with no report (fixed) | Rows with the report |
|---|---|---|
| SCP | 5 V detect, 10 V at 2.25 A, 4.5 V at 5 A, 5 V at 4.5 A | 5 V detect, 10 V at min(2.25 A, reported max), the reported top level when it is above 5 V and not 10 V (within the monitor ceiling and the cable), 4.5 V and 5 V at the adapter's reported maximum when that is below 5 A / 4.5 A (the row names the current it asks). Since 2026-12-17 (user Q3 b) also 10 V and 11 V at the reported maximum current, capped by power: no register is tied to a power limit, so the cap is the highest power the unit's own rows ask, max(10 V, top) x 2.25 A (45 W with a 20 V top); a row only where that ask is 0.5 A or more above 2.25 A and inside the reported range and the ceiling ("10V 45W", "11V 44.6W" on a 20 V 6 A list). An SCP level above 5 V is one Results chip per voltage and current. A row whose voltage is above the reported maximum is a Skip row (`no offer`): it is never requested; the reported minimum is not checked |
| UFCS | 5, 9, 11, 5, 12 V, then 20 V at 3 A | 5 V, then per advertised mode (lowest first) its bottom, middle and top level, each at 1 A (the mode's smallest current when that is higher, never above its maximum), a level shared by two modes once, then 5 V again judged in the mode that reaches 5 V. The top is clipped to the monitor ceiling and the cable; a mode that lies wholly above it is one named Skip row (`over cap` / `cable limit`) |

Each row planned from the report names the mode it samples. `Step::pdo` (unused for UFCS otherwise) packs the mode's
voltage window and current range (`pack_ufcs_mode` / `ufcs_mode_of`, 9 + 9 + 7 + 7 bits in 100 mV and 50 mA units; 0 = no
mode, so the fixed rows and a journal written before this change read as before).

The Results and Running grids word a UFCS chip with the mode's top current, `5V 3A`, `12.5V 3.25A`, exactly like a PD fixed
row, so the grid draws one bracket per run of equal current. A charger with 5-11 V 3 A and 5-20 V 3 A shows `5V 8V 11V` and
`12.5V 20V` under one `3A` each. A mode at 4 A (the 44 W Baseus brick) shows `5V 5.5V 8.2V 11V` under `4A`. The whole mode,
`5-20V 1-3A`, is in the card and the report (the K2 has no step Detail page since 1.4.0). The Steps and Running name lines stay
volts only.

Report card format 6 carries the modes of the latest run (`report_card::UfcsRange`, up to 4, in planner order: deduped, first
appearance; a fifth mode is dropped). Each mode takes three bytes at payload offset 178: bits 0..7 the low voltage and bits 8..16
the high voltage in 100 mV units (the low saturates at 25.5 V), bits 17..23 the current in 50 mA units (saturates at 6.35 A). A
slot with a high voltage of 0 is unused and ends the list. The K2 card detail sheet of the UFCS row lists `Mode 1..4`
(`5-20V 3A`). The web page shows the same per mode, and its UFCS badge names the top mode. Cards of format 1 to 5 carry no modes
(`ufcs_modes()` is 0) and show volts only. A run that updates such a card rewrites it as format 7. A card update does not inherit
modes from the old card.

The charger test stays polite: every row asks only a voltage and a current that the adapter advertised. The SCP current
limit read this way is also kept as `Evidence::scp_ma` and in the card JSON (`scp_ma`, mA). Since 2026-12-10 no screen shows it
(the record and the shell keep it). The card holds it in bits 1..7 of the cable block's
`src_flags` byte in 50 mA units (so it clamps at 6.35 A; bit 0 stays the OPPO SVID note). The voltage in the words is the
highest SCP level that passed, which is the adapter's own top level whenever the planned top row passed. A card whose SCP
group failed names the current alone. Cards written before the bits meant anything (format 4 and older) show no note. The
value is not journaled: a run resumed after a power loss keeps the rows (they are in the journal) but loses the note.

Host tests: `test_charger_test` (`test_scp_rows_follow_the_reported_capabilities`, `test_scp_replan_is_announced_once`,
`test_ufcs_levels_follow_the_reported_modes`), `test_accp` (`test_scp_caps`: the limit decode), `test_fc_engine` (the over-limit refusal),
`test_report_card` (`test_scp_capability_note`), `test_result_layout` (`test_scp_capability_note_row`).
The UFCS current words: `test_charger_test` (`test_ufcs_steps_carry_their_mode`), `test_step_label` (`test_the_ufcs_mode_words`,
`test_every_ufcs_mode_range_fits_the_detail_value`), `test_result_layout` (`test_ufcs_chips_*`), `test_ui_charger_test`
(`test_ufcs_results_and_detail_show_the_mode_current`).

## Repeated runs (report card format 7)

A charger has one card (`/cards/<fp>.card`, the newest run) per PDO list. A charger whose list changed (another device took
power on the other port) keeps up to 3 entries under one stable id (`report_card::ListTag` sidecar `card_no|0xC000`; see ROADMAP
"One charger, several PDO lists"). Each entry is tagged with the clamped list and cable class it saw.

- START warns (stage `ListWarn`) when the live list differs from the card's last one for the same cable lane (plain and 5 A cables
  together, each OEM spoof and the Lenovo slim-tip cable its own; such a lane with no list compares with the plain list, currents clamped at 3 A).
- The charger is known by its stable id only. START reads it first when none is decoded (Discover Identity,
  Source_Capabilities_Extended, 4 s cap). With no id there is no warning (the PD default voltages say nothing about which charger it is).
- The warning names the changed PDO with the most power and `+N` more. OK, or a repeated remote START, goes on (the tools print the
  warning text first).
- The run's list tag is written later, from an idle poll (the card first, the tag after). A power cut between them leaves a card
  without a tag, a group of one that the next run adopts.
- Delete (`cards delete N`, the web, the device) removes that one list. The charger goes with its last list.

When a finished run gives the same results as the stored card, the store writes no second copy. It folds the run into the stored
card (`report_card::same_results`, `fold_repeat`, applied in `Store::put`). The card keeps its rows and the boot / uptime of the run
that was stored first. `runs` goes up (the charger was tested again), and a repeat block records how often and when:

| Field | Payload offset | Meaning |
|---|---|---|
| `times` | 190, u8 | how many runs gave exactly these results (1 = seen once; saturates at 255) |
| `last_boots` | 191, u16 | boot counter of the newest of them (saturates at 65535) |
| `last_uptime_s` | 193, u24 | uptime at the end of the newest of them (saturates at 2^24 - 1 s) |

The K2 has no clock, so "when" is the boot counter plus the uptime in that boot. A card of format 6 or older reads as `times = 1`
(offset 190 held its CRC, and the reader looks at the block only when the format byte is 7 or more). The next update rewrites it
as format 7.

**Identity rule.** Two runs are the same when every stored semantic result is equal:
- each group's verdict, reason, detail and failing target;
- each PPS / AVS range's offer, failing step and reason;
- each EPR level and the UFCS modes;
- the PD offer facts (PDO count, spec revision, evidence flags, highest fixed current, source flags);
- the handover outcome, the final state and reason, and the firmware build;
- the cable's identity (vid, pid, kind, limits).

The measured maxima (group maximum, range maximum, EPR maximum) compare within one stored step, 100 mV. The card keeps nothing
finer, so a level on a rounding boundary that fell into the next step is noise, not a change. The comparison skips: boot counter,
uptime, the repeat block, card number, run count, the name, vid / pid / rated power (a probe that answered once and not the next
time is no change; the card learns what the repeat adds), the handover time, the number of power-loss resumes, the cable's library
number and flag byte.

The comparison is always against the stored card, never against the previous repeat, so a slow drift becomes a new run once it
reaches two steps. A run that differs in any compared field is stored as a new run (the stored card is replaced and the Changes
list shows the difference). A firmware update changes `fw`, so the first run after it is always a new run.

A repeat produces an empty diff (`report_card::delta` of the stored card against the merged one), so the Results screen has no
Changes row for it. The card shows the repeat: the Cards page note reads `x3 boot 9` (count and boot of the newest repeat), the
detail footer `run 4 boot 4 x3 last boot 9`, the web page a "Same result" row and `same result xN` in the header, and
`tools/k2_remote.py cards list|show` and `tools/charger_summary.py` the count with the last boot and uptime. The JSON has
`times`, `last_boots`, `last_uptime_s` right after `uptime_s`, only when `times` is above 1. Host tests: `test_report_card`,
`test_report_card_store` (`test_identical_run_is_counted_not_stored`, `test_different_run_is_stored_and_resets_the_counter`,
`test_noise_within_the_stored_resolution_is_a_repeat`, `test_v6_file_loads_unchanged_and_takes_a_repeat`), `test_report_card_json`,
`test_ui_cards`, `test_report_card_py.py`, `test_k2_remote_cards.py`, `test_cardpage.mjs`.

## Default order (company families, 2026-11-06)

The default order is the order of the wizard's company families (the Custom list and the Results sections use the same
names). Before 2026-11-06 it was legacy-first (FCP, SCP, AFC, QC2, QC3, QC3+, VOOC, SVOOC, SVOOC65, UFCS, VIVO, then Pd,
then PdLow). The unit and wire IDs did not change, only the order.

1. **Vendor fast modes by company**, all Legacy (PD-silent) units sharing one attach: Huawei / Honor (FCP, SCP),
   Samsung (AFC), OPPO / OnePlus / vivo (VOOC, SVOOC, SVOOC65, VIVO). The probe order inside each
   family is fixed.
2. **USB PD**: fixed, EPR, AVS, PPS safe rows and the revision rows, then the **Xiaomi unit** (its chain row is the last row of
   the PD unit, so the modes it finds run in the same attach; see "Xiaomi unit (SVID 0x2717)" below). It has no algorithm of
   its own: it rides the fixed or the PPS selection.

   **Requested current** (user 2026-12-18). Every PD plan row asks its offer's maximum current at the row's level, clamped
   to the cable (`cable_ma`: 3 A when the cable was not read, 5 A read or EPR-proven; a spoofed identity counts when nothing
   physical was read). The K2 draws no load, so the current is a negotiation token and a pass says nothing about delivery.
   - A row follows the list in hand: a re-announce that raises or lowers the offer's current re-reads it, and a lowered
     current withdraws nothing while 1 A still fits.
   - A Reject, a Hard Reset or a lost contract at the maximum is retried once at 1 A (`kFallbackRowMa`). A pass after that is
     a caution, `max current failed` ("3A failed, 1A ok"); a failure after it fails the row as usual, with 1 A as its
     request.
   - A PPS APDO above 5 A gets one more row at its advertised current when the cable is vouched for above 5 A, else a neutral
     `cable limit` skip that names it.
   - A PPS row's label states the advertised current, or the requested one where the cable clamped it ("PPS 11V 3A" on an
     unread cable).
   - Host tools tell a plan row from a Xiaomi mode row by the row flag (bit 6, `mi`). Without the flag (an older firmware)
     they use the request: a plan row asks 5 A at most (`tools/step_label.py` `HUNT_MA`).
3. **Legacy / standard D+/D-**: QC2, QC3, QC3+ (with their Class B 20 V rows) and UFCS, a second PD-silent attach.
4. **Risky units last**: PPS/AVS rows below 5 V (`latch-off-low-pps` / cut-and-recover), after their own detach and Pd
   attach (the `PdLow` unit; it never runs before `Pd`).

**Step walk (retired 2026-12-19).** Deep used to walk each PPS APDO at 20 mV and each AVS APDO at 100 mV, five steps up from the
mid level. PD Spec now judges the step response (its PPS / AVS walk families, `pps_track`). An older journal resumes a pending walk row
as a skip with reason "disabled". An older card keeps its `Reason::StepResolution` caution and shows it. Host test:
`test_a_resumed_old_pd_sweep_or_walk_row_skips`.

**Transition check (Deep only, user decision 2026-11-18).** Each PPS / AVS level row of a Deep run records its own request at 1 kHz
(the transition recorder, triggered as the hold begins) and judges the capture against the PD spec's limits
(`include/k2/chargertest/prog_check.hpp`, `docs/protocols/PD_PPS_AVS_SPEC_REFERENCE.md`):
- overshoot past the new level's valid band;
- a band entry later than the source transition time;
- a transient out of the band again;
- a final level more than 5 % off the request.

A finding is a caution, never a fail. The row stays a Pass with `Reason::ProgCheck` (the 54th reason, "transition check") and
`detail` = the flag bits (1 overshoot, 2 slow rise, 4 transient, 8 level off), amber on the APDO's range chip with the first
finding in the footer ("overshoot +1"). The numbers go to the `[PCHK]` log line. The check does not judge the slew (the spec's
30 mV/us is 30 V per sample at 1 kHz, unprovable) or the creep over the hold (the docs name no limit); both are logged. The hold
is a PD row's usual one. Remote export, summary, web grid and journal carry the reason and its flags. The
report card stores the reason but not the flag bits (its detail byte is zeroed: the fast-charge codes share the values).

**PD sweeps live in PD Spec** (user decision 2026-12-19). The charger test checks each offered fixed level and the PPS / AVS
entry: the range rows at the min, the middle and the max. The PPS, SPR AVS and EPR AVS sweeps run only in PD Spec
(`pd_spec.py`, Tools > Validate PD Spec). The charger test and PD Spec run alone: neither starts, waits for or embeds the other.
- `k2_remote charger-sweep on` and `charger-avs-sweep on` answer BadArg and log `[TEST] pps/avs sweep refused: PD Spec runs the
  sweeps`; `off` answers Ok. `ct_start.py --sweep`, `--no-sweep` and `--avs-sweep` stop with an error naming `tools/pd_spec.py`.
- The selection bits for the PD sweeps read 0, and the journal writes its sweep bits 0.
- An older journal resumes a pending PD sweep row as a skip with reason "disabled". An older card keeps its sweep strips and
  shows them.

The 640-point sweep record stays: the legacy sweeps use it and PD Spec borrows it. Host tests:
`test_no_pd_sweep_or_step_walk_at_any_level`, `test_a_resumed_old_pd_sweep_or_walk_row_skips`.

The SCP deep sweep (Deep only; Tests list "SCP sweep", `charger-scp-sweep on|off`, `ct_start.py --scp-sweep`; "on" below Deep
answers BadArg and logs `[TEST] scp sweep refused: Deep only`) is one row after the SCP fixed rows, before the closing 5 V. It sweeps 4.5 V (or the adapter's listed min when lower) up to the
listed max, capped by the monitor and the cable, at min(listed max, 3 A), no load, up only, with retargets in one kept ACCP
session. A point the adapter holds at its floor is "set not taken" (counted, skipped), never a fail. Its points live in their own
171-cell record (3.0-20.0 V) after the 640 PD points. A point closes after 100 ms of steady VBUS (`kSweepSettleMs`), or sooner (see "Early sweep points"). For the QC3 sweep
these are the 100 ms without a pulse or a move that the engine waits for before it reports the level; a level that swings in them gets
the 100 ms after the report. Host tests: `test_qc3_sweep_point_takes_the_engines_quiet_as_its_settle`, `test_scp_sweep_follows_the_adapter_limits`,
`test_scp_sweep_placeholder_never_sweeps_blind`, `test_scp_sweep_is_trimmed_by_a_ruled_out_raise`.

Sessions: Legacy (1), Pd (2), Legacy (3), PdLow (4). A session boundary is only a mode change, so a custom order that
puts PD first, or drops a family, plans fewer or more attaches. The plan still needs the source caps before the PD
unit. It takes them from caps heard (unacknowledged) during the first Legacy attach, or from the first Pd attach.
Without caps at START the PD rows are planned late: one placeholder row stands in for the PD unit (and the Xiaomi probes) while
the vendor units run, and `Runner::replan_pd` rewrites that tail once the caps are heard (the journal records a `replan`).

QC Class B (the 20 V rows of QC2 / QC3) is part of the default selection and of `All tests` / `Legacy only`; "Sessions" above
describes its Class A handling.

## Xiaomi unit (SVID 0x2717)

One label ("Xiaomi") and one logic path for everything Xiaomi in the charger test (2026-11-18; it replaces the fixed Mi 6 A hunt
rows and their evidence side table). Detection is by the SVID in the source's Discover SVIDs answer, never by vendor.

- **The chain row** (`Step::hunt`, `pos` 0; `ct::is_mi_chain`) is planned last in the PD unit whenever fixed or PPS is selected.
  At its turn the sink's 0x2717 auth chain has run (unchanged wire behaviour, `pd::Sink`). The row records how the chain ended in
  `detail` (`mi_unlock::chain_code`: 1 no SVID, 2 no answer, 4..13 stalled at step 1..10, 20 verified, 21 done via 020A) with
  `Reason::MiChain`. A finished chain is a Pass, anything else a neutral Skip ("no 0x2717 SVID", "chain: no answer", ...).
- **The diff** (`mi_unlock::diff`, pure, `tests/test_mi_unlock.cpp`) compares PDO by PDO the list in force when the chain finished,
  before the source's re-announce (`XiaomiTrace::pre`), against the list in hand after the re-announce. A PDO that is new, or whose
  current, power or voltage range went up, is an unlocked mode. Each mode becomes a row right behind the chain row (`pos` = its PDO
  position; `ct::is_mi_mode`), asked at its new level (`mi_unlock::test_point`: a PPS / AVS mode at its top voltage and new
  current), never above what is advertised.
- **Limits.** A mode row passes the same gates as the full-current rows: the voltage limits, and the cable rule of e3cffbe3
  (`used_cable_ma`, a spoofed identity counts; above 5 A `over5_cable_ma`). A mode the cable cannot carry is a Skip, "cable
  limit" (`Reason::CableLimit`). A Light run lists the modes as "advertised" and asks none.
- **Labels.** A mode is named by its power level, `step_label::mi_watts` (volts asked x current asked, whole watts): "Mi 55W"
  (PPS 5-11 V 5 A at 11 V), "Mi 66W" (11 V 6 A), "Mi 120W" (20 V 6 A). The before -> after detail is in the card's Xiaomi section
  and the report text; the step toast names the chain. The same rule lives in `tools/step_label.py` (`mi_watts`) and the web grid
  (`miWatts`).
- **Results grid.** One "Xiaomi" row: one chip per unlocked mode ("55W"), no auth chip. With no mode, one "auth"
  chip: passed (the chain finished, nothing changed) or struck as a skip (no SVID, no answer, stalled; the reason is in the Steps
  row's note and toast and in the report text). While the chain waits, the pending "auth" chip.
- **Report card** (format 12): the card record carries no Xiaomi row. The card's extension block carries a **Xiaomi section** at
  its tail (`report_card_deep.hpp`: chain u5, n u3, then per mode before / after PDO, level, verdict, reason), on a card of any
  level, when the source listed the SVID (no section for "no SVID"). The device card shows it as a "Xiaomi" fact line
  (`cards_mi_text`: "55W✓ 66W skip", "done, no new modes", "no answer"). The QR link, `tools/report_card.py`,
  `tools/charger_summary.py` and the web viewer (`docs/site/r/deep.js`, `card.js`) decode it. A block that does not fit the
  QR record is left out whole.
- **Not journaled:** the "before" PDOs (`Evidence::mi`) do not survive a reboot resume; a resumed run's mode reads "not kept".

Hardware cases this was built against (host-tested only so far): Xiaomi 20K, PPS 5-11 V 3 A -> 5 A with a 5 A cable ("Mi 55W");
FH22, the chain finishes and nothing changes ("done, no new modes"); CUKTECH 120 W, PPS 5-11 V and 5-20 V at 6 A ("Mi 66W",
"Mi 120W", tested on a 6 A cable, "cable limit" on a 5 A one). Remote command 0x0E (`ChargerHunt`) is retired: it always answers
count 0.

## Setup and the cable identity

The page opens on **Review** with the cursor on START and the last picks filled in (2026-12-31; it was a three-step wizard). Review's Tests,
Depth and Spoof rows open their pickers. A pick returns to Review on START, BACK without a pick to the row that opened the picker. Every
cursor is a 0-based row. The picks of tests last until a reboot, the level and the cable are stored. With nothing picked yet the rows
show what START would use: `All tests`, the stored level (Medium on a new K2) and `EPR 50V 5A`.

1. **Tests** (stage 0). Four presets (`All tests`, `PD only`, `Legacy only`, `Vendor modes`), then `Custom...` (five rows).
   - The solid square (hollow when not picked) marks the preset matching the mask (on `Custom...` when the mask matches no preset).
     OK on a preset selects it and returns to Review.
   - Each preset carries a note on the focused row: `All tests` = "PD, QC, UFCS, vendor modes", `PD only` = "PD fixed, PPS, EPR,
     Xiaomi", `Legacy only` = "QC, UFCS, vendor modes" (all the D+/D- families), `Vendor modes` = "Huawei, Samsung, OPPO, vivo"
     ("OPPO, OnePlus, vivo" with Settings > Huawei/Samsung off).
   - One label names a step, `<protocol> <V> <A>` (`PPS 20V 5A`, `PPS 11→8V`, `QC3 12V`, `Mi 55W`), the same on rows, details,
     chips, summary and report card text.
   - `Custom...` opens the per-family list (stage 14, "Custom tests"): the six families in run order with `ON` / `OFF` / `PART`
     counts. They are `Huawei / Honor` (FCP, SCP), `Samsung` (AFC), `OPPO / OnePlus / vivo` (VOOC, SVOOC, SVOOC65, VIVO),
     `Xiaomi / Redmi` (the 0x2717 chain and its modes; it mirrors `USB PD`, the probes run inside the PD unit, so the row is not
     toggleable), `USB PD`, `QC / UFCS` (QC2, QC3, QC3+, Class B, UFCS). The "select / clear all" row is gone. A short OK on a
     family toggles the whole family, a long OK opens its Group page (stage 1: `PD fixed`, `PPS`, or one row per algorithm; a short
     OK toggles a row there).
   - The Running grid follows the same family order. The finished Results (the K2's Results and saved cards, the web's card
     and finished grid, `charger_summary.py`) read in **display order** (user, 2026-12-10): USB PD, then QC2, QC2B, QC3, QC3B,
     QC3+, UFCS, then the vendor modes FCP, SCP, AFC, Xiaomi, the VOOC family, VIVO, then the source's facts, then the folded
     `No reply` / `Skipped` rows (`result_layout` `display_rank`, a stable sort of the rows when `OemNotes::fold`; ctgrid.js
     `DISPLAY_RANK` when not live). The run order is unchanged; only the drawing reorders, and the Running grid keeps the
     plan's order so its live row never jumps.
   - **Skipped levels** (user 2026-12-23: "We shouldn't have blank black fields, if they were not run they should indicate as
     Skipped"). Finished Results keep on a unit's line only what was run, measured, claimed or advertised. Every other level of
     the unit (a Light run's unasked legacy levels, UFCS and SCP levels known from adapter data, an OEM level not tested, a
     level skipped for the cable or a refusal) is listed in the unit's `Skipped` line: the family word, then the levels struck,
     SCP watts over them. A family with no result at all is one word on the `Skipped` words row. The head's skip count is
     in steps, as the pass and fail counts and the `34/34` beside it (`result_layout::skipped_count`; the shell summary and the web count the
     same): a family listed as one word counts each of its steps. A PD offer a Light run listed and a kind never offered are no skips. A wrapped line repeats its label, a wrapped `Skipped` line its family word too. Running keeps every level on
     its unit's line, struck; Steps keeps one row per level with "Listed" or "Not run" and the claimed watts in its toast.
     The web (card page, finished grid) does the same; `charger_summary.py` words each such level "skipped".
   - The rows (Running grid, Results, Steps filter) come from the step list alone (`result_layout::build`). The runner walks that
     list by index, so the list is the execution order, and a Running row stands where the plan first runs one of its steps. No copy
     of the order exists: QC2 is followed by QC2 Class B, QC3 by QC3 Class B, a custom unit order (`charger-units`) moves the rows
     with it, and the Xiaomi unit is one row ("Xiaomi": the chain chip, then one chip per unlocked mode) at the place the planner
     runs it, the end of the PD unit (a re-plan that regrows the rows moves it with the plan).
   - The text layouts (report card, `charger_summary.py`) separate the families with short section headers (`Huawei`, `Samsung`,
     `OPPO`, `Xiaomi`, `USB PD`, `QC/UFCS`, plus `OEM / PD` for the vendor-label facts of a PD source; `Row.label` holds 8
     characters). A section whose rows all fold into the `No reply` / `Skipped` summary rows drops its header. The on-device grid
     is units only (no header rows).
   - A PD row (fixed levels, EPR, SPR AVS, EPR AVS, one PPS range, a sweep) opens a Steps page of THAT row only (`row_has`, the
     mapping the grid cells use): the row's own grid lines (at most two) as a header, only its steps below, title `<row> steps`,
     footer `<row>: n pass, m caution` (`result_layout::family_footer`). A PPS row is one APDO range; its sweep is a row of its
     own. Back returns to the same Results row.
   - Every other protocol row does the same (user, 2026-11-30). `QC2` lists only the QC2 steps (never QC2B, QC3, QC3B, QC3+ or
     UFCS), each legacy unit its own, `Xiaomi` its hunt steps. Of the VOOC level rows, `VOOC` lists its lead unit (the detection
     chip it draws) and `SVOOC` the other family units (SVOOC, SVOOC65), so every step sits on exactly one row. Each has its grid
     line as the header. A folded row (`No reply`, `Skipped`, `No D+/D-`, `No offer`) lists the units it names, without a header.
   - A fact row lists, under its own grid lines, the steps of the protocol it is about (`result_layout::FactOf`, user 2026-11-30).
     It has at most two grid lines: every fact's words fit two lines in all four rotations (user 2026-11-30), and a second line
     repeats the label, as on the grid. `SV cap` lists the VOOC family (VOOC, SVOOC, SVOOC65), `SOURCE rebalanced Nx` (read from PD
     data) every PD step. Only these two facts show, a result and a caution about the run (user, 2026-12-10). The identity facts
     (QC label, OEM name, OPPO SVID, SCP cap, Mi auth) stay in the record and the shell.
   - The K2 fact words are short (units with no space, quantities one space apart): `SV cap <=11.0V 10.9A 120W` (an abort:
     `<=12.0V 10.9A edge storm`). The stop time and "claimed" are the web's (the dashboard's `svoocLines`; a Deep card's
     `SVOOC ceiling` section).
   - A handover fault or a reboot in the handover replaces the best line with `Handover fault` / `Rebooted in the handover` in the
     error colour (`charger_test::handover_warning`). A charger left dark by the legacy exit (`no contract (hard reset)`, the
     K2 sent the Hard Reset and no contract came back) reads `Charger dark: unplug 3min` there; a later attach that comes up
     drops it. A silent `no caps` ending is normal and is not shown. Every other handover outcome stays in the record and the shell.
2. **Spoof** (stage 2). The shared cable-identity list (below); OK on a row picks it and returns to Review.
3. **Review** (stage 4). The rows are 0 `Tests` (the preset or `Custom`, and how many tests run), 1 `Depth` (opens Scan setup), 2 `Spoof` (the short identity name plus its rating, plain `Off` when the pick
   is Off: a START with Off disarms whatever is armed), then `Peak` and `Power`, which only inform and take no cursor, 3 the START ticket
   (the other-port reminder is its hint) and 4 `Last result`, when there is one. The first OK on START opens the confirm window, the second starts.

   **Last result.** It opens the run still in RAM (the Results stage) when that run belongs to the charger on the plug, when no charger is
   known, or when no card is stored; otherwise the newest card of this charger, else the newest of any charger. The tail says which: `In memory` or
   `Saved`. The focused row's note names the card, or says `Not saved to a card`.

   **Other-port reminder (2026-11-21, the user's decision).** The START ticket's hint `other port must be empty` is the
   only reminder. The amber band `OTHER PORT FREE`, its two lines and the Caution footer `Check the other port` of 2026-11-15
   are gone, because the K2 cannot detect a device there. START's own arm + CONFIRM is the acknowledgement: one confirm per run.

   **No Offers depth (2026-11-21, the user's decision).** The levels are Light, Medium, Deep. A "read offers" run (a fourth
   depth, 3b66351c) was removed: Light plus the PD pick lists the offers. Wire value 3 stays reserved. An old journal or card that
   carries it still decodes (a card reads "Old", a journal replans as Medium), and nothing plans it.

   **Inline latch policy (2026-11-15, the user's decision).** The Link's inline latch keeps only 100 %-certain evidence
   ("unblock steps blocked by the phantom 'other device' tests; I'd only keep them when we are 100 %, absolutely
   sure"): drawn current (`Load`), a sink's Request or sink-only PD message (`Request`), a foreign PD contract. A
   far-Rd CC level, an unexplained VBUS level or rise (`FarRd`, `Vbus`, `Rise`) no longer latches and no longer refuses
   a run. The enum values stay for the wire, the journal and old records, and nothing sets them. The charger test has no
   special handling of those causes, and the usb-a waiver is redundant for it (see the SuperVOOC stage). Accepted
   tradeoff: a K2 inserted into a live but silent link (no current, no sink message yet) is no longer protected; the
   START hint "other port must be empty" is the only protection. Hardware reason: the K2 reads about 1.75 V on CC2 with nothing plugged in, so a
   far Rd latched with an empty top port on the CUKTECH USB-A port (`docs/features/CHARGER_QUIRKS.md`).

Back is always `Back` and retreats one level: Group -> Custom -> Tests -> Review, Spoof -> Review, Results -> Review (on START).
On Review it leaves the page. Running (5), Results (6), Steps (7), Detail (8),
Resume (9), Changes (10), Refuse (12) and Waiting (13) keep their numbers, and their masthead is Review's. They
are on the kit too: the Running stage is a volts ladder beside a hero readout (the unit under test, VBUS and its window), the
Steps and Changes lists are kit rows with a verdict marker, Detail is a fixed six-row table, and Waiting is a hero readout with
a timeout bar.

The cable identity is the one list shared with Tools -> Spoof (`CableIdentityList`, `include/k2/ui/ui_cable_list.hpp`, held in
`UiContext::cables`). Both screens show the same names in the same order, with one selection and one armed marker.

- Rows: `Off (real cable)` (no rating column; the note under the focused row says "Nothing answers for the cable"), the three
  built-in chips (ids 1, 2, 4; id 3 is a retired alias of 4), then the saved clones.
- A row is a short name (`EPR`, `Xiaomi`, `OnePlus`) with its rating in a second column (`50V 5A`, `6A`, `100W`). `Xiaomi` 6A is the
  Xiaomi-VID 20 V 5 A identity, no EPR, and the only one that answers the source's SOP' 0x2717 cable-auth challenge. A saved clone
  shows its library name in data colour with a dim "saved" tail, so it reads apart from the built-ins.
- The solid square marks the pick (there is no "USE" word). OK on a row of the Spoof list selects it and returns to Review.
  Browsing arms nothing.
- The tail pill depends on the screen the row is built for (`CableIdentityList::fill_spec` builds the row for both). In
  Tools -> Spoof the identity answering right now wears the amber "ARMED" pill. In the charger test the pick wears "NEXT" and the
  identity answering now "CURR" (dim amber) while they differ. The shared row keeps "ARMED" when pick and armed are the same (with
  nothing armed the pick is the radio alone). Review shows the choice as the "Spoof" row.
- The selection is remembered across power cycles (`/cable.cfg`, `include/k2/chargertest/cablepref.hpp`). It is written only when
  it changes and read at Ui init before the boot arming, so "pick a cable, then PLUS-boot" arms it on a self-powered boot (a
  HID-powered boot restores it but does not arm).
- The default is the built-in EPR 50 V / 5 A cable (`ctcable::kDefaultChoice`, owner decision 2026-11-17: when the EPR and AVS bits
  are set they are tested). It is START's: with no record, a damaged one, or a record naming a saved clone that is gone,
  `selected()` (the dialog, `Cmd::ChargerCable`, `confirmed_start`) answers the default while `chosen()` stays Off. Only `chosen()`
  feeds the boot arming, so a blank volume arms nothing at boot. The default is never written.
- An explicit pick, `Off (real cable)` included, is a record like any other and is honoured (`tools/ct_start.py --cable off` makes
  it too). A record that names a gone clone is removed (`[CABLE] selection cleared`). OK on the default row of the Spoof list is a pick and
  records EPR, and so is a START from Review: the cable shown there is the one that was agreed to.
- Arming stays explicit: the charger test arms at START, Tools -> Spoof arms on OK (OK on the armed row disarms; OK on Off selects "no
  identity" and disarms). The Ra mode is the charger test's business, and Tools never switches it on.

START is two OK presses on Review, in this order (reordered 2026-11-06: the confirmation first, the Rd last):

1. **First OK**: opens the confirm window (`open_confirmation`, `confirm_live`; footer "No load! OK twice within 5 s"
   becomes "OK again within 5 seconds"). It touches nothing: no Rd, no identity armed, no Ra guard, no e-marker scan.
   - Review's status pill (a refusal, or "No VBUS. START wakes it" when only the Rd is missing) floats at the bottom, and at the top
     while `Last result` has the cursor, so it never covers the focused row; leaving Review drops it.
   - A preview refusal shows on the footer at once and opens no window. The exception is "no source" / "not safe 5 V" while no sink
     is inline and VBUS is below 4.5 V: the Rd is what brings the source up, so the final check is left to the end of the wait.
   - Back, a changed proposal or 5 s without the second OK close the window. Nothing needs undoing.
2. **Second OK** (`confirmed_start`): the Ra guard (`guard_topology` / `raguard::spoof_allowed`). A cable or no charger refuses with
   the Refuse stage, still before anything is armed. There "Start, skip spoof" goes on without asking again (this run without the
   identity; the stored pick stays), "Start anyway" arms the identity and records the reading, and Back returns to Review.
   - Then the identity is armed: whatever was armed is disarmed first and the pick takes over (Off arms nothing, so a START with Off
     disarms a Tools -> Spoof arming too).
   - Then the **last stage**: the Rd is presented and the Waiting stage (13, "Waiting for charger") follows the VBUS and the
     source's capabilities (`start_begin`, `wait_step`). A charger that is already up (or a self-powered or bus-powered K2) passes
     through it at once.
3. **The run starts by itself** when the wait ends (`launch`: the final preview on the fresh reading, then `begin_run`), with no
   further press. OK or Back in Waiting cancels it (Rd off, nothing started, back on Review). A wait that times out, or a final
   check that refuses, ends on Review with the reason on the footer and a passive K2.

   **The + key in Waiting.** On this board the physical + key is wired to the CC pins: holding it for a few seconds wakes a
   charger that sleeps with no sink on the line.
   - Waiting swallows + and - in every press length (no paging, so a long + no longer cancels the wait; `dispatch()` takes a
     paging lock while the stage is Waiting; BACK, OK and the BACK hold work as before).
   - With no VBUS the footer says how to wake it ("No charger. Hold + few secs" with nothing on either CC, "No VBUS. Hold + few
     secs" with an Rp on a line).
   - On a direct plug the K2 first wakes the charger itself: the single Rd moves between the two lines on the `pd::LineFallback`
     schedule (1.5 s, 1.5 s, 5 s, 5 s, then it stays; pattern `direct-plug-one-line-wake`). While that schedule is live the footer
     names the line instead of the key hint ("CC1 picked. Waking charger" before the first move, "Now on CC2. Waking charger" after
     one; Info tone), and the checklist's first row reads "Rd on CC<n>". The key hint returns when the schedule is over, and "No
     charger. Hold + few secs" keeps its place. A line the operator pinned (key mode PLUS / OK, `pd-reread --line`, the Ra mode) is
     never moved.
   - Shell: `pd status` carries `trial_line` / `trial_moves`, the charger-test status the stage.
   - While the physical key is down, and for 2 s after, the session logs `[WAKE] + pressed: CC1 .. CC2 .. VBUS ..`, then
     `[WAKE] t=<ms since press> key=<0|1> CC1 .. CC2 .. VBUS ..` every ~100 ms, then `[WAKE] + released after <ms>` (mV, `%d`
     numbers only), so `k2_stream view --kind log` shows what the hold did to the lines. The CC cells show the raw mV instead of
     the Rp word while it is held. Pure parts: `k2/ui/wait_plus.hpp`.

The resume path never asks for a confirmation. There is no "Ask" chooser anywhere. Stage numbers 3 (Identity) and 11 (Ask) are
retired and never entered. They stay reserved so the remote `stage` values do not move (the Custom list is the new stage 14;
remote and web clients show it as "custom"). Remote `charger-cable` (`ctcable::Choice`) sets the same choice, and the resume path
re-arms the journaled identity.

`tools/ct_start.py`:
- opens Tests from Review and picks "All tests" (OK returns to Review, on START; on firmware before 2026-12-31 it walks Tests, Spoof cable, Review);
- leaves the cable to the K2's own choice (the EPR 50 V / 5 A default, or what was picked) unless `--cable` names one, reads the
  choice back and prints it;
- presses OK on "review" (twice), never in "waiting";
- answers "refuse" with Back, and treats Review after a "waiting" as the K2's refusal.

`tools/ui_walk.py` tells the two setups apart by the row count of the list on screen (`0x0B req [3]`), never by a press: row 0 of the older Review is START.

The Refuse stage (12) explains the guard's refusal. The band reads "Cable connected" and the lines below "the spoof won't reach the charger." It offers `Start anyway` and `Start, skip spoof` (BACK returns to Review; `Start, skip spoof` runs without the identity and leaves the stored pick in `/cable.cfg` unchanged). On a port that pulses VBUS with no sink (pattern `usb-a-sink-probe-pulse`) a spoof is refused the same way: the band reads "USB-A port", the lines "USB-A has no e-marker. The spoof won't apply.", the footer `Skip spoof on USB-A`, the cursor opens on `Start, skip spoof`, and the K2 logs `[TEST] spoof refused: VBUS pulses, a USB-A port (N ms period)`, which `ct_start` prints with exit 6.

It has one reason: the topology guard (a cable on the plug). The late "Self-powered" warning for a START with an identity on a
self-powered or bus-powered K2 is gone. Such a K2 boots from the charger's VBUS, so the Ra can only follow the charger's attach,
and a charger that reads the cable at attach (`cable-look-at-attach` in `CHARGER_QUIRKS.md`) has already decided without it. The
START now just goes on (nothing to answer).

When it can pay, the run begins with a **planned re-attach**: a self-powered START (pinned Rd on CC2, no host) with a spoof cable
that claims 5 A or more, against a source whose offer is **cable-limited** (`rdintent::plan_reattach`; pattern
`cable-limited-offer`, no SVID needed).
- The source's Source_Capabilities_Extended PDP (the claim) is at least `kClaimMarginW` = 10 W above the best power it offers, and
  nothing it offers is above 3 A (`cable_limited`).
- A source that sent no Source_Caps_Ext falls back to its shape alone (`cable_limited_no_claim`: the top fixed level is 20 V at
  exactly 3.00 A, nothing above 3 A).
- The claim is only there after a probe or re-read, so the START preview promises the blink only when it is already held.
  Otherwise the run's **arm step 4** asks for it (`probe_start`, the Runner is held, at most `kClaimWaitMs` = 1 s, retried while the
  sink is busy) and decides then, with the shape fallback when none arrives.
- A 30 W charger whose PPS offers 33 W is not cable-limited: no blink.

The confirmation footer then reads "Press again. K2 blinks once", with no other message and no extra stage. After the journal's
header and meta record (arm step 3) the page writes the intent marker (`rdcomeback::begin_reattach`, written and read back; if that
fails the blink is skipped and the run goes on). It drops the Rd for 30 ms with the Ra kept (`fusb302::rd_glitch_begin/end`) and
holds the Runner in its Baseline (nothing is judged). The K2 normally dies in the VBUS dark, and the comeback boot resumes the
journaled run with the same identity armed. A K2 that survives (a host on the other port) goes on at the new contract, or after 5 s
without one. BACK, a stop or the end of the run give the Rd and the marker back at once (`reattach_drop`). The run-time marker
(`rdcomeback::set_run_cable`) also brings a K2 back pinned after any mid-run VBUS loss, planned or not.

`Start anyway` arms the identity against the guarded reading. The run records it in the journal's meta byte 19 (`RunMeta.guard`:
0 = not judged, else topology + 1, bit 7 = started anyway), in the report card's `Cable.flags` (bits 3..5 = guard + 1, bit 6 =
started anyway) and, in the card JSON, `"guard":"<unknown|none|cable|direct>"` plus `"guard_bypassed":1` (both only when set;
`tools/report_card.py` decodes the same bits). The log line is `[GUARD] started anyway against a <reading> reading`.

## Cable identity per unit (Ra and spoof)

The Ra mode and the e-marker spoof belong to the Pd-mode units (Pd, PdLow) only. With an identity selected, the runner
asks the page for it while detached, right before `attach(mode)` with `mode != Legacy` (`Env::identity(bool)`):

| Boundary | Ra / spoof |
|---|---|
| Legacy unit (QC2 ... VIVO), HID-powered; the VOOC family too | off: Ra released (`fusb302::ra_run_own()` hands the mode back), forced scan line freed, spoof disarmed; the attach runs with plain Rd, as in a run with the spoof skipped |
| Pd or PdLow unit, HID-powered | on at its attach: Ra, then the spoof armed again (`arm_cable(.., in_run=true)`, the run's own busy state must not refuse it) |
| `end_legacy` closing Pd attach | no call: the run is over |
| Self-powered or bus-powered K2 | no call, ever: the pinned Rd cannot be opened between units, so the Ra armed at boot stays for the whole run |

Why: the identity stays scoped to the units it serves (PD). The default EPR identity follows the same rule. The Baseus 70W
evidence first read as `ra-disables-legacy` was really `legacy-off-on-direct-plug` (docs/features/CHARGER_QUIRKS.md): the Baseus 70W
run with the EPR identity for the whole run went from 27 pass to 1 pass. The card header and the journal keep the chosen identity
(`run_cable_`) for the whole run, and only the electrical state follows the unit.

Limitation (decided, not a bug): a self-powered or bus-powered run keeps Ra for every unit, so D+/D- results on a source
with `ra-disables-legacy` are not valid there. Run those units with the spoof off, or from a HID-powered K2.

One-wire cable (pattern `ra-on-the-cable-cc`, user 2026-12-17): when the driver names a cable's one CC wire under the run's Ra
(`fusb302::ra_one_wire`, CC1 or CC2), the page drops the identity for the rest of the run (`one_wire_step`): Ra, forced line and
spoof off, the run's Rd stays, a START wait or a Pd attach wait starts again on the live wire. `identity(true)` and
the cable check's identities arm nothing after that (`CableSkip::OneWire`; a read under way when the cable is named ends with it). `Input::one_wire` drops the spoof's limits, and the
modes the 0x2717 chain unlocked run at their offered level (the cable cannot be read). The card's guard reads `one-wire`
(`report_card::kCableGuardOneWire`), the Results grid shows "SPOOF off: one-wire cable". A pinned self-powered K2 keeps its lines
and logs a warning. A resume after a reboot arms the journaled identity again and finds the cable again.

The Deep switching check (PD, a D+/D- mode, PD again) needs no attach of its own at the run's end when the legacy exit behind the last
D+/D- unit brought the list and the 5 V contract back (`[CT] PD back in the legacy exit`). A silent exit, or one with a Hard Reset, is
followed by one more PD attach with no rows, as before.

The Deep cable check reads the list under three identities, each on an attach of its own (none, 3 A 20 V, EPR 50 V 5 A). When the run's
identity is the built-in EPR 50 V 5 A cable, the last read arms it as the run's (`run_identity_on`) and the PD unit goes on in that
attach. Another identity, a one-wire cable, a self-powered K2 and a resumed run keep the unit's own attach.

## Re-announced source list

A source may announce its capabilities again after the cable discovery (SOP' query), with different currents or extra
APDOs (pattern `reannounce-after-cable-discovery`). `Runner::follow_list` handles it. It runs in `poll_impl` before the "offers
changed" check, in Pd mode only, when the caps signature changed at the same spec revision, outside the K2's own EPR entry
(`epr_stage_ == 2`) and with no partial EPR chunk. The new list is re-planned PER ROW (pattern `budget-reannounce-mid-run`:
a shared-port splitter re-splitting its budget mid-run drops one offer while the rest stay or grow):

- No PD row has started and the plan is not frozen: the PD unit is planned again (`replan_pd`). Extra APDOs get rows and the
  rows carry the new currents (the summary shows PPS 5 A).
- Otherwise, a Pending or Running row the new list still offers takes the new slot and PDO word. `find_offer` decides: the same
  slot, or a slot of the same kind (SPR 1-7 or EPR 8+), carrying the planned PDO or one that covers it, extra APDOs allowed.
  What "covers" means depends on the row:
  - A FIXED row is kept while its voltage is still offered, at ANY current. 15 V 3 A becoming 15 V 1.5 A keeps the row, which then
    runs at the lower current word, and the card notes the reduction. Only a voltage that is gone withdraws it.
  - A PPS / AVS row needs the same type, its target voltage inside the new range and a limit of at least its own current.
  - The row in flight is looked up the same way anywhere on its side of the SPR / EPR boundary. An offer that only moved slot
    re-queues it (restarted at the new slot and current word, not a try). Only an offer that is gone ends it as `Withdrawn` and
    releases to 5 V (the sink's single-Request gate serialises the release).
- A row the new list no longer offers is skipped with `Reason::Withdrawn` ("withdrawn by source"), not `CapsChanged`, and the unit
  goes on against the new list. A withdrawn PDO that comes back revives its rows (Pending again) while the unit has not ended.
- Each re-plan bumps `revision_`, calls `plan_changed()` once, logs `[TEST] re-plan: <n> rows follow, <m> withdrawn, <k> back` and
  counts into `Evidence::rebalanced` (noted "SOURCE rebalanced Nx" on the results card). A re-announce that changes nothing for the
  plan (a word-only current change, an identical list) is not counted and not logged.

A complete `EPR_Source_Capabilities` outside the K2's own EPR entry/exit (`epr_stage_ == 2`) is a re-announce like any other. Only a
partial chunk stays excluded.

An EPR-capable SPR list (PDO 1 EPR bit) never gives its EPR rows `NoOffer` (2026-11-17, Baseus 140 W on its own cable). The
rows wait as placeholders until the EPR list is read. `record_pd_skips` keeps them out of the journal until the unit decided
(`pd_skips_held_`; the end of the run or a skipped unit journals them for good). `follow_list` leaves the plan alone while an EPR
proof is held and the list that came back after a source Hard Reset is SPR-only: the entry is retried (the `kEprEntryRetries`
budget) instead of the rows being re-planned away. The cable the run read stays with the run
(`ChargerTestSession::physical_cable()`). The driver forgets the cable at every attach, so without this the card header would read
"cable not read" after the real cable had answered the charger's own SOP' query.

Restart rules for a mid-run re-announce (user decision 2026-11-09):

- Settle first: after any new list, no Request is sent until the list has been unchanged for `kListSettleMs` (1500 ms). Each list
  that arrives inside the window restarts it. The sink's single-Request gate still applies. One exception (`Runner::known_return`):
  a list this attach has held for the full 1500 ms (counted from START's contract when the first unit keeps START's attach) and that
  comes back because the K2 itself left or entered EPR mode, or the entry's EPR list when it equals, word for word, the one the source
  gave in SPR mode right before the entry, or the SPR list it gave both before its Xiaomi chain and as the answer to the chain's own
  Get_Source_Cap (then the attach asks no second time and may reach the entry before the 1500 ms). A list that
  differs, changes by itself, follows a reset or the source's own exit, or belongs to an unfinished Xiaomi chain settles in full.
- The row in flight is restarted at its new slot and current word once the list has settled (the restart is not a try:
  `tries` counts only source failures). A row not offered ends `Withdrawn`, then releases to 5 V through the sink gate.
- Before the PD unit closes, the end-of-unit sweep in `next()` re-checks the Withdrawn rows against the list in force (after a
  settle). The ones that are offered then run at the new slot and current word. If the list in force still lacks them, the unit
  stays open, idle at 5 V in the Baseline, for `kWithdrawnWaitMs` (15 s) from the first time it would have closed. A list that
  comes back inside the wait revives the rows through `follow_list` as above (a passed row is never run again, a row whose voltage
  came back at another current runs at the new word). Then the unit closes with the rows `Withdrawn`, and an offer that returns
  only after that stays unseen. The bound is two of the Anker splitter's ~6.6 s re-announce periods (13.3 s) plus the 1.5 s settle
  window, rounded up. A revival re-arms the wait for the next re-split. A Xiaomi mode row is an ordinary row of the PD unit and
  follows the same rule.
- Flapping is not a failure: no counter gives up. The runner keeps settling and re-planning.

Limits: a `spec_rev` change and no list back within `kCapsReturnMs` are a genuinely different list and stay
`CapsChanged` ("offers changed": the unit is skipped, the run continues). A same-revision list that drops EVERY pending
and in-flight row of the unit is a re-split like any other (user decision 2026-11-17, Anker 2-way splitter: after the 5 V
and 9 V rows passed it re-announced 5 V 1.5 A + 9 V 3 A; the 12/15/20 V rows and the Mi 20 V 6 A row were gone). The rows
are `Withdrawn`, `Evidence::rebalanced` counts it and the unit waits as above instead of being skipped. The excluded
cases (VBUS dark, the `preauth_tail` window, EPR entry/exit, the hunt-Reject answer) keep their own handling. The logs cannot
prove the cause of the Baseus re-announce (the SOP' query itself, or the Ra); the planner follows the list either way.

## PD row judging (review pass 2026-11-11, host-tested, hardware check pending)

How a PD row is judged and how long it waits. All of it is host-tested; none of it has run on hardware yet.

- **Band.** A fixed PD row above 5 V is judged on the 250 ms running mean (`VbusMean`, `kBandTauMs`). One sample beyond 15 %
  of the level fails at once. A programmable (PPS / SPR AVS / EPR AVS) row asked to RISE gets the same tight band as a fixed
  level (+-5 %, at least 100 mV): the source drives the output up itself, so a landing 8 % high is out of regulation. Only a
  DOWN-step keeps the wide unloaded ceiling (target + max(10 %, 600 mV)), because an unloaded source cannot sink its output.
  `Runner::from_mv_` (VBUS when the level was asked) tells the two apart. An unknown start keeps the wide ceiling.
- **No PS_RDY on a down-step.** A source that Accepts a lower PPS / AVS level and never sends PS_RDY (pattern
  `no-psrdy-on-downstep`) counts as ready only after VBUS stayed steady inside [target - max(10 %, 600 mV), ceiling]
  (within `kRiseMv` of the first in-band sample) for `kDownSettleMs` (300 ms). One glitch sample, an output gone dark or a
  fall through the band does not count. VBUS that never gets there still times out at 4 s.
- **Hold guard descent window.** The sink's hold guard lets a falling VBUS finish its descent (stall rule: at least 50 mV of
  progress per 600 ms; rise rule: more than 150 mV up aborts). The window after the settle time scales with a PPS / AVS
  down-step: 2 s per volt of drop (a 0.5 V/s fall, the ~2 V/s drain of an unloaded source passes), at most 10 s, so a 20 V to
  5 V step holds; fixed targets and small steps keep 3 s (`descent_window_ms`).
- **A deep sweep records a mean.** Each sweep point (QC3, UFCS, SCP) is a mean, not the one sample that closes the wait: of
  the early window ("Early sweep points" below), else of the last `kSweepSettleMs` (100 ms) once steady, else of the last
  `kWalkSteadyWindowMs` (300 ms). A burst-mode swing of tens of mV no
  longer reads as sweep error.
- **A capped row ends on its plateau.** A PPS / AVS row whose output stands steady below the band with the contract live
  (ready, not a sweep row, plateau held `kCappedPlateauMs` = 5 s, `capped()` true) ends `Capped` there instead of at the 12 s
  row timeout; the timeout path keeps the old rule.
- **A voltage fold is a CAUTION, neither pass nor fail** (user decision 2026-11-16). A deep-sweep row whose track check
  (`pd::TrackScan`, on the step rule the PD Spec Check's `pps_track` uses) finds a fold keeps `Verdict::Pass` and gets
  `Reason::Folded` ("output folds back"): the kit's partial verdict, the same tone as Capped, band word "CAUTION", never red.
  Since 2026-12-19 the PD sweeps run in PD Spec (its `pps_track` check and the range shape); the rule stays for the legacy sweeps and older cards.
  - A fold is a point where the output drops by more than 50 mV below the previous level (or the previous request when that
    point overshot) on a move up, and stays behind. A dip the sweep climbs back from is withdrawn.
  - A real track break (offset jump) keeps its own verdict.
  - The fold facts (`fold_mv` = lowest value measured from the fold on, `fold_from_mv` = the setpoint of the first folded point)
    read "folds to 19.4V above 19.9V". The "above" is the last setpoint that still tracked (`ctsweep::format_fold`; a whole volt
    drops the ".0").
  - A fixed PPS / AVS row inside the band but on the folded side of a fold of the same APDO gets the same caution. The sweep
    runs after the APDO's fixed rows, so those rows are marked when the sweep closes (`Runner::sweep_close` amends them through
    `Env::amend`), not while they run.
  - Counting follows Capped: a caution is tallied in the `capped` column ("~" in the summary line, "C caution" in the steps
    footer), never in pass or fail, and the run verdict reads it as the partial band, not as a failure.
  - Surfaces: results strip (an amber caution count of its own), steps row note "CAUTION: folds back", Detail band and footer, sweep-row footer,
    card row "folds to 19.4V" and sheet "Caution" with a Note row (card format v10 packs `fold_dv` / `fold_from_dv` in the sweep
    word; a card caution is `fold_dv != 0` with no range failure), `tools/charger_summary.py`, `tools/web/k2proto.js` /
    `ctgrid.js` / `k2.html` and `docs/site/r/card.js`. Wire schema 1 maps `Folded` to a plain pass; schema 2 carries the reason.
  - A card range that also failed (the FH22 PPS 5-21 V range, whose 21 V rows end Capped) keeps its "caps" text: the card holds no
    per-step verdicts, so the Capped finding reads instead of the fold note, both amber. The device's chip for that APDO (range
    and sweep merged) still reads CAUTION.
  - The `[SWEEP]` and `[TEST]` log lines print the engine words, so a folded sweep logs "pass" followed by the reason "output
    folds back".
- **A dip is its own caution** (user decision 2026-12-10). A fold the output climbs back from is withdrawn (it is no fold).
  When its level sat more than `pd::kTrackDipMv` (100 mV) below its base, the sweep row keeps `Verdict::Pass` and gets
  `Reason::Dips` ("output dips", cell "dips"), with the deepest dip of the row in `Summary::dip_mv` / `dip_at_mv` (the live scan
  over every point, on- or off-grid). A fold that stands wins (`Folded`); a dip marks no fixed row. The footer note reads
  "dips to 12.3V at 13.04V" (`ctsweep::format_dip`). It counts like Folded (a caution, never also a deviation); schema 1 maps it
  to a plain pass. The card keeps no sweep reason: a dip point is always more than 100 mV under its request, so the card's
  sweep worst error shows it as the deviation caution. An overshoot followed by a point back at its request (UGREEN 65W) is
  no finding at all (`pd::track_base`).
- **A passing sweep is never red; a deviation is a caution too** (user decision 2026-11-16).
  - The sweep of an APDO has no row of its own in the Results grid any more: its verdict folds into the APDO's one chip (the
    worst of the range steps and the sweep; `result_layout::range_row`), and the footer of that row reads the sweep (the fold text,
    or "peak X V@Y V"). The range chips of one kind word share one line (every PPS APDO on the PPS line, SPR and EPR AVS on the
    AVS line; user 2026-12-08). Once a sweep ran, the line's label reads "PPS+S" / "AVS+S", the "+S" in the worst sweep tone of
    its chips (`result_layout::line_sweep`), one rule with "SCP+S".
  - The sweep part follows the step's verdict: red only when the step failed. A passing sweep (`Verdict::Pass`) is green while
    its worst |error| (`worst_err`, the larger of the two parts of a split PPS sweep) stays within `result_layout::kSweepPassMv`
    = 100 mV, amber above it and amber at any fold depth, never red at any error.
  - The deviation counts like the fold: `result_layout::deviates` / `caution(step, view)` / `verdict_word(step, view)` give the
    "CAUTION" word and the `capped` tally ("~", "C caution"), the Detail Reason row reads "off 450mV", the focused Steps row note
    "CAUTION: off 450mV". The report card does the same with the stored worst error (clamped to +/-127 mV, so "deviates" is
    101..127: `report_card::tone::deviates`, `docs/site/r/card.js` `deviates`; card row "off >100mV", sheet "Caution" with a Note
    row "sweep off >100mV").
  - A fold dominates (already a caution), and a failed range keeps its own verdict. `worst_err` / `worst_mv` keep the whole record
    (card, log); `track_err_mv` no longer grades a chip.
  - The web wire rows carry no worst error, so `tools/web/ctgrid.js` keeps the verdict grading (plus the fold reason) and cannot
    show a deviation caution. Its grid has the same one-line-per-kind rows and the label mark "PPS +Sweep" / "SCP +Sweep"
    (`CtGrid.layout` line `mark`).
  - Tests: `test_a_deviating_sweep_is_a_caution_never_red`, `test_a_split_sweep_deviation_reads_the_same_on_both_parts`
    (`tests/test_result_layout.cpp`), `test_a_tracking_deviation_is_a_caution` (`tests/test_card_tone.cpp`),
    `test_a_sweep_off_by_more_than_100mv_reads_as_a_caution` (`tests/test_ui_charger_test.cpp`), `tests/test_cardpage.mjs`;
    `test_track_err_stops_at_the_fold_onset` (`tests/test_sweep.cpp`) still pins the summary. Further host tests:
    `test_a_fold_the_sweep_finds_is_a_caution_on_the_apdos_rows`, `test_the_fh22_list_cautions_pdo6_and_pdo7` (PDO6 PPS 5-21 V,
    PDO7 SPR AVS 9-20 V) in `tests/test_charger_test.cpp`, `tests/test_sweep.cpp`, `tests/test_ui_charger_test.cpp`
    (`test_a_voltage_fold_reads_as_a_caution`), `tests/test_ui_no_truncation.cpp`.
- **PS_RDY timing is noted, never judged.** The sink stamps Accept and PS_RDY. Per row the runner latches three flags in
  `Evidence::timing`: bit 0 PS_RDY while VBUS was outside the row's band (`early-ps-rdy`), bit 1 PS_RDY inferred by the sink
  (the no-PS_RDY down-step shortcut), bit 2 PS_RDY later than the spec maximum (550 ms SPR, 1020 ms EPR; the 1500 / 4000 ms
  tolerances of the engine stay). `Evidence::ps_rdy_max` holds the worst Accept-to-PS_RDY time in 20 ms units. One log line
  `[CT] ps_rdy row=<n> flags=<bits> ms=<ms>` appears per flagged row. The remote status carries both bytes in the schema-2 header
  (`evidence.ps_rdy` in `k2_remote.py --json`, a "PS_RDY quirks" line in its text view). No verdict reads them, the report card
  is unchanged, and a resume loses them (`Evidence` timing is not journaled). A card note would need the flags and the worst ms
  in the card record plus a note slot.
- **Resume.** The EPR proof and the late PD plan (a list first heard after START) are rebuilt from the journal on a resume, so
  a run that reboots between the cable read and the EPR rows plans and runs as the uninterrupted one would.
- **The Xiaomi unit and the preview.** The chain row is planned whenever fixed or PPS is selected; its mode rows only exist
  once the chain has run (they are inserted behind it from the diff), so `Runner::preview` counts the chain row alone. Review's skip count follows Results' (`counts_as_skip`): a kind never offered and
  a listed offer are no skips. Units that will not answer are not known before the run, so Results can show more skips.
- **Overvoltage abort and the over-spec finding.** What the run may REQUEST stays the nominal monitor ceiling (`fits_monitor`,
  `request_cap_mv`: 36 V INA226, 48 V INA228/237; a 48 V level on a 36 V monitor is still a skip). The abort that ends the run
  with `OverCap` (the runner's per-sample check and `Sink::on_vbus`) sits at `pd::overcap_abort_mv`: ceiling + 5 % = 37.8 V on an
  INA226 (under the chip's 40 V maximum), a fixed 55 V on an INA228/237 (user decision 2026-12-17). The spec's own ceiling for a
  level is `pd::spec::over_spec_mv` = 1.05 x level + 0.5 V (vSrcNew + vSrcValid; PPS +0.1 V, AVS +0.5 V): 50.9 V at 48 V, 38.3 V
  at 36 V, 29.9 V at 28 V. A row that ends above it fails with Reason::Voltage shown as "over spec" (measured V = the value column;
  a row that never settled is read the same unless it was a down-step), and the run goes on. PD Spec already grades the same line
  (Overshoot / PpsOvershoot / AvsOvershoot) and is unchanged. On an INA226 the 36 V level's 38.3 V line is above its 37.8 V abort:
  the abort wins there. The 50 V EPR cable class tolerates the spec's 50.9 V (`measured_cable_limit_mv`), the 20 V class 21 V.

## Results grid

The Results stage (stage 6) is the kit `ResultGrid` under Running's run strip and a one-line summary strip.
- Run strip (y 3..20, rule at y 24): done / total, then the pass, fail and skip counts, each led by its verdict glyph; no clock.
  A caution count of its own (amber glyph) sits between pass and fail when a step is a caution, on Running too.
- Summary strip (y 29): the best passing mode per family, or "No passing mode".
- The grid starts at y 50: a 60 px label strip with the unit name and up to five verdict cells per row (flex-filled, 1 px gaps).
  A row whose cells carry a current is 40 px (cells 24 px plus one bracket per run of equal current), a volt-only row 26 px, and a
  family's first row opens with a 2 px section rule. A unit that never ran spells the reason as its one cell. The focused unit
  lights its label strip.
- The grid scrolls by pixel height (`list_state()` reports the grid's own first/visible values). A last pseudo-row, `Changes`
  (`N changed`), follows the units when the run saw the source change its offers.

### PD spec section (retired from the Deep run)

The Deep run has no spec stage any more: `State::Spec`, the stage's Running ladder rows, its grid section and `spec_planned` are
gone, and the Deep preset no longer counts a spec stage in its steps. The 41 PD spec checks are the **Tools > PD Spec** page
(`docs/features/PD_SPEC_CHECK.md`; `PdSpecSession` + `PdSpecPage`), which runs them on a charger the same way: Review, Waiting,
Running, Results, Detail.
- Its results go on the same charger card in their own section ("PD SPEC", the card's section header; the list tail reads T, S or
  T+S for a charger test, a spec run or both), and Charger results shows the section.
- A run's journal no longer records spec rows: journal format 6 skips an old spec record on replay, and the next arm sweeps the old
  spec files.
- Remote `0x5A` (spec tool) and the `k2_remote` spec commands read the tool. The `0x0B` spec forms (6, 7, 9, 11, and 8 under
  `K2_SPECROWS`) answer total 0.

`result_layout` turns the run's steps into rows and tokens (`build`; the on-device grid has no header rows, a skip tag glued to a
token is not drawn). `wrap` fits them to the cell area (`Metrics{adv, pad, gap, avail, mark, max_groups, cells}`):
- The grid sets `cells` (equal-width cells, only the head's volt text counts) and `max_groups = 5` (153 px at 8 px advance; the
  row's capacity, which never wraps a line before the width does).
- A line holds one family (PD fixed, EPR fixed above 20 V, PPS, AVS, each legacy protocol) and wraps only on width.
- The text layouts keep the defaults.

`summarize` picks, per protocol family, the passing mode with the most watts (volts and amps from the step: the PDO's advertised
current for PD, the requested one on a full-current PPS row, the probed current for a Mi hunt). Legacy D+/D- steps carry volts
only. The footer follows the focus (`describe_unit`: pass / fail / skip counts of that unit); OK opens that row's own steps. The PD
source revision no longer has a note line on this screen: Review's `Header` row keeps it.

Perf (host, `test_ui_perf`): first paint about 125 000 px (budget 138 000; the whole body once is about 45 000, then the
hero strips, counters, rules and the 26 / 40 px rows, each filled and drawn). A selection move inside the window costs about
32 000 px (budget 35 500: two rows plus the footer), and a move that scrolls the window about 65 000 px (budget 72 000: the
grid has no blit). Between steps the worst tick (a unit boundary that shifts the grid window) is about 59 000 px (budget
64 500).

### Running stage in flight (paint budget, grid follow)

While a step is in flight (`Runner::quiet()`: Requesting or Holding) the page is capped per tick instead of silenced
(the old rule, commit 9cc1696, froze the screen for whole rows):

- `kFlightPx` = 9 200 px (about 20 ms at 2.13 us/px) shared by the chip, the run strip and its clock, the progress bar, the
  phase line, the hero (2 Hz), the window line and the ladder's dirty rows and labels (a new scale paints over several
  ticks). The step outline (below) is charged to the same budget but is never gated by it.
- `kFlightRowPx` = 208 x 42 + `kStrikeRowMaxPx` + `kMarkRowMaxPx` px (about 20 ms): one row of the cells, alone, on a tick
  where nothing else painted. `ResultGrid::draw_some` paints the running row first and defers the rest (`pending()`).
- `lcd.cpp` services USB, the FUSB302, the UFCS handshake and the QC handshake (`fctrig::service_hs()`) once 1 ms
  has passed since the last round (elapsed time, checked inside DMA waits and after every stream call, carried across
  windows). So none of this adds a blind spot above about 1 ms plus one round.
  - The hook serves the QC2 / QC3 / QC3+ handshake (HsDischarge, HsFloatDp, HsBias, HsWaitDrop of `fc::Engine`; the shared step is
    `Engine::hs_step`, re-entrancy guarded against `poll()` by `busy_`). Every timed edge there is a lower bound (100 ms at
    0 V, 100 ms D+ high-Z, 50 ms before the dm0 sample) or a poll with a wide upper bound (the charger drops about 1.25 s
    after D+ 0.6 V), so a late round delays an edge by at most one hook round plus a paint. The hook never logs and never
    aborts: `poll()` handles a bad dm0 or the drop timeout.
  - The hook does not serve the other engine windows. `Engine::paint_critical()` stays true for the FCP handshake (its
    drop starts the register script, run by `poll()`), the SCP wake (HsbBias .. HsbFinish: 190, 322/190/87/50 and 38 ms
    pulses, tolerance not measured), VOOC listening (15 ms receive slices), UFCS open and the vivo UART phases.
  - `Runner::paint_blocked(fctrig::paint_critical())` is true there and the tick paints nothing. The step chip names the
    window (`FCP: handshake`, `SCP: handshake`, `OPPO: listening`, `UFCS: handshake`, `VIVO: handshake`), painted in the tick
    before the engine starts (`ChargerTestPage::kAnnouncePx`, the one paint the flight budget does not count) and replaced
    by the step's own name when the window ends. The SCP reset (HsbReset, a 1 s wait at 0 V) is no window.
- The cells under the window line are the unit under test only (its levels as volt-only verdict cells): no follow and no scrolling, and PLUS / MINUS do nothing on Running. The finished units are on Results.
- The cell under test keeps its Pending look and carries a solid `kFocus` dot, 5 x 5 px (`kRunDotPx` = 25 px), against
  the top-right corner of the cell, clear of the label ink. The dot is steady: it does not blink, so nothing repaints
  while a step runs. It is a shape on a plain cell, so it tells the cell from Pass, Fail, Partial, Skip (strike) and None
  without relying on colour alone.
- The mark moves in the tick the step changes: the cells' rebuild and `ResultGrid::sync_dots` come first in
  `paint_running`, before the chip, the strip, the hero, the window line and the ladder. `sync_dots` erases the old mark and
  paints the new one with no budget gate (or a cell's worth when the mark would touch the label). The row repaints that
  follow may lag by a tick or two. When the new cell is not on screen yet, the dot paints as soon as its row does. The chip of
  the step in flight is found by its level (`Token::mv`), because a legacy chip merges the up and down steps of one level and
  stays pending until the last of them.
- Each step's end line carries the longest main-loop gap and the longest UI-tick gap during the step, what painting cost
  it, and the longest continuous time the page wanted to paint and could not
  (`[CT] gap row=N loop=Xms ui=Yms paint=Pms px=N fs=Fms blocked=Bms`, `include/k2/core/gap_meter.hpp`). `blocked` runs
  from the first tick the page sat out inside an engine window to the first tick it painted again (`BlockMeter`, noted
  by every `ChargerTestPage::update`); the screen is still for that long. A row that began and then ended as a skip (the
  QC2 Class B 20 V wait, "Class A") gets the same gap line. Rows skipped without ever starting do not. The run's worst
  window is in the DebugLcd reply (`k2_remote.py --json debug lcd`, key `blocked_ms`, `lcd show`).

## Runner polls between the UI ticks

While a run is active the main loop polls the Runner between the 20 ms UI ticks too (`ChargerTestSession::pass`): every 6 ms
(INA226, INA237: no conversion is read twice; 5 ms with `sweep_early` 0) or 10 ms (INA228), each with its own VBUS register read, never over a sliced
paint. A wait then ends on the first reading that ends it instead of up to 20 ms later. Every millisecond constant is
unchanged, and the page, the display filter and the meters keep the tick.

Such a poll (`Input::between`) only takes a wait forward: the settle of a 5 V state on a 5 V reading, or a row whose level the
sink or the engine holds. It never judges a fault, a failure or a timeout, never breaks a stability window, and adds no
sample: the band mean, the plateau, the cut and dip trackers and the evidence windows (a sweep point's settle, a D+/D- row's
proof, a PD row's flat hold) hold the ticks' samples alone, at the ticks' spacing. An evidence close recognised on such a
poll holds its own reading against the same band as those samples (`WalkSteady::tail_steady`, `now_mv`). A held START and
the identity question count on ticks only.

### Early sweep points

A UFCS, SCP or PD sweep point may close before its 100 ms (`SweepEarly`): at least 10 conversions over at least 60 ms, all within 3 mV, the means of the first and second half at
most 1 mV apart, and VBUS moved at least half the step that was asked (a source may grant a level before its output moves). The window
runs from the ask, so an output that is on its level before Power_Ready (or SCP's own proof) closes the point sooner, on the first
conversion after the grant at the earliest. A window begun before the grant counts only when its error is within 10 mV of the point
before's (`kEarlyErrMv`; 5 mV at most in over 1000 recorded pairs, FH22 and Baseus 140W); else it starts anew at the grant, as for an output that pauses under the
target. A ramp breaks the 3 mV and starts it over. The window keeps the newest 16 conversions, and the
level is their mean. Anything else takes the 100 ms path, and
`k2_remote.py charger-legacy-tune sweep_early 0` (RAM only, 1 again at boot) sends every point there. The samples are the polls between the ticks, 6 ms apart
with the knob on, so that no conversion of an INA226 or INA237 counts twice; an INA228 (10 ms polls) seldom has ten in time. A
row's first point and QC3 points never close early (a QC3 point already takes the engine's own quiet time as its settle).

Every sweep point logs one line, with the knob on or off:
`[CT] point <asked> mV: <level> mV, window <ms> ms, <n> samples, early <0|1>, <ms> ms after the ask`.
Host tests: `test_the_early_window_counts_fresh_flat_moved_samples`,
`test_the_sweep_early_knob_closes_flat_points_sooner_and_no_other`, `test_the_early_window_runs_from_the_ask`.

## Legacy entry when the source never gives up PD

If a Legacy attach still sees caps or Hard Resets after the give-up limit, the runner retries once with a longer wait. If the
source still does not fall back, the unit's rows are `Skip` with reason "blocked by PD" (new reason).

## Self-powered and bus-powered K2

A K2 booted with PLUS or OK held pins one Rd and takes its power from the charger under test
(`fusb302::self_powered()`). A K2 that finds itself running from VBUS on the measured port is bus-powered and treated the
same (below). Every unit boundary above ("detach, wait dark, attach") would remove VBUS and the K2 with
it. The runner latches the mode at `start()` / `resume()` (`selfpwr_`; the live flag turns false after a detach) and
uses these boundaries instead. Nothing in this table touches CC, the pinned Rd or the e-marker identity.

| Boundary | HID-powered K2 (unchanged) | Self-powered K2 |
|---|---|---|
| Start of a Pd unit | detach (Rd off, wait for VBUS dark), attach Pd | `hold(Pd)`: Soft_Reset, then one Get_Source_Cap and a Request for PDO 1 at 5 V; never a Hard Reset |
| Start of a Legacy unit (QC2, QC3, QC3+, AFC, FCP, SCP, VOOC, SVOOC, SVOOC65, UFCS, VIVO) | detach, attach Legacy (PD-silent) | `hold(Legacy)`: the pinned Rd stays, the engine goes PD-silent (Auto-CRC off), VBUS stays up |
| Legacy to Legacy | one silent attach shared (`continue_legacy`) | the same: no hold between them |
| End of the run or Cancel after a Legacy unit | `legacy_only(false)`, then the Rd off with the run (a PD rescan only where the Rd stays: unsafe, suspend) | `hold(Pd)` (Soft_Reset); no rescan |
| PdLow (PPS / AVS rows below 5 V) | runs after its own detach and Pd attach | skipped, reason "needs external power" |
| Legacy retry after "blocked by PD" | one retry after a detach | none: the unit is skipped "blocked by PD" (a retry needs a detach) |

**Held caps and the PD give-up.** A self-powered K2 takes a plain 5 V contract as soon as the source's caps arrive and stays in
it (the self-hold, see `docs/features/CHARGER_QUIRKS.md`, `caps-retry-window`). So at START the Runner plans its PD rows from the
caps the sink already holds instead of asking a quiet source again, and the `hold(Pd)` Soft_Reset at a unit boundary works from
that live contract. If the list is gone at START although PD was heard earlier in this attach (`Input::pd_seen_attach`,
`fusb302::pd_seen_attach()`), the PD rows are skipped with the reason "PD gave up before START" (`Reason::PdGaveUp`; the source
stopped announcing and only a detach brings it back) instead of "not advertised". Without PD ever seen the reason stays "not
advertised".

A step that inherently removes VBUS is skipped with the distinct reason "needs external power" (`Reason::NeedsExternalPower`;
schema 1 of the remote protocol maps it to "disabled"). PdLow is the only such step today: a source may latch its output off
below 5 V (pattern `latch-off-low-pps`), and a K2 on that output would reboot without a way back. Run it from a K2 on a
separate supply.

**Bus-powered counts as self-powered.** A K2 that runs from the tested charger through the measured port without a key-mode
boot (a USB-A port with an A-to-C cable on the bottom port, HID unplugged, plain boot) gets the same run.
`power_source::bus_powered()` (`src/pd/power_source.cpp`) decides once, at 2 s of uptime or as soon as a USB host is
configured (then never): no host and VBUS present (>= 4 V) means bus-powered. The decision is latched for the session and
logged as `[PWR] supply: ...`. The page feeds `fusb302::self_powered() || power_source::bus_powered()` into
`Input::self_powered`, so the table above applies unchanged. HID-powered runs (a USB host is configured) are untouched.
Limit: a host-powered K2 with HID disabled and a charger on the measured port cannot be told from a bus-powered one.

Loss of VBUS anyway (a Hard Reset dip longer than a second, a charger that cuts the output): below 1000 mV on a self-powered
run the Runner suspends (`suspend()`). The run is not finished: the journal stays open with its phase marker, the rows
stay Pending, and the page waits for VBUS to be steady for 0.5 s and then resumes by itself (`auto_resume_`). The Detach /
Attach states never suspend (a HID-powered run reaches them with VBUS dark by design).

**A reboot always resumes.** A run interrupted by a reboot or a power loss resumes by itself in every power mode: the next
boot with a pending journal waits for VBUS to be steady for 0.5 s (a Resume screen shows the wait; if VBUS never comes
back it keeps waiting) and resumes with no click. Holding BACK at power-up still cancels the resume. The first Baseline
after a resume adopts the new PD session instead of counting it as a loss.

**An ended run never comes back.** The rule is "interrupted resumes, ended does not". A run ENDS on a verdict, a cancel, a fault
or a lost source on a K2 that cannot wait (not on a suspend). When the Runner ends it for good, it calls `Env::closing()` BEFORE it
skips the pending rows, and the page writes the journal's Finish record there. A reset in the middle of the skip rows then leaves a
closed run, not a stopped run with Pending rows. Replay treats a Finish as final whatever the rows say, so an older journal
that was marked stopped (an earlier firmware wrote its Finish after the skips, or lost it) does not resume either.
`Journal::finish` is tried even after an earlier write failed. The boot logs `[CJRN] run N is closed, not resumed` for a run it
finds closed. The Resume screen's "stopped (source lost)" is only the default reason of a restored run, not a record that the run
ended. BACK on the Resume screen, BACK held at power-up and a run that cannot resume all close the journal too.

**Reboot budget per unit.** A unit (protocol) may cost at most 3 reboots or power losses (`kRebootBudget`, counted per
unit in the journal's `at.rec` entry, across resumes). Losses 1 and 2 resume the same row. On the 3rd the unit's remaining
rows are skipped with the reason "rebooted 3x" (`Reason::RebootLimit`) and the run continues with the next unit; it never
stops because of this. A suspend with the K2 still running (VBUS dipped and came back) is not charged to the budget, it is
bounded by `kMaxResumes` (16 per run).

**A cable identity cannot reach a charger that reads it at attach.** A self-powered K2 boots from the charger's VBUS, which
exists only after the charger decided on its attach, so the Ra (PC13 high, CC1) can only follow. Measured on the CUKTECH 10
GaN Ultra 120 W: the SOP' Discover Identity comes about 213 ms after the attach and only when the Ra
was there first. A Ra raised 160 ms after the Rd, 12 s into a live contract or after a Soft_Reset re-announce gives no
cable look, and the charger offers the 3 A caps of an unmarked cable. An automatic warm reboot (the pin is kept, so there
is no fresh attach) and a guided replug holding PLUS (the same order) cannot change that, so neither is built.

A real Rd edge with the Ra already on works: the planned re-attach above (the K2 dies in the dark and the comeback boot answers
the charger's fresh attach). A self-powered START with a 5 A+ identity against a cable-limited offer (no SVID needed) does it by
itself. The Ra is still armed beside the self-hold contract (`emkra::Ctx::self_hold`, best effort: it serves a charger that reads
the cable later), and the footer of a refused arming states the real reason (`emkra::refuse_footer`). Without the pattern (an
Apple-like charger) there is no blink. A HID-powered K2 still presents the Ra before the Rd.

The Review note reads "Self-powered. VBUS stays up". The card records it (cable flags bit 2), the Cards page shows
"self-powered" in its stats line, the JSON cable object gains `"self_powered":1`, and the card summary header ends in
" · self-powered".

## The journal on flash (format 2: five section files)

The run record lives in `/jr` on the littlefs volume (`include/k2/chargertest/charger_journal.hpp`). A flash write starves the
main loop (a file over 256 B costs about 35 ms of erase plus 0.2 ms per half-word, a metadata compaction 130 to 250 ms), so the
rule is one file write per tick and none inside a live exchange. The START's own files are the exception to the tick: they go one
per main-loop pass, about 1 ms apart (`ChargerTestSession::pass`), behind the same quiet-link gate, so PD, USB and the buttons
are served between two of them. A pump over 5 ms (`kArmSlowMs`) and the last run's drain stay at one step per tick. Hardware 2026-11-08 (Baseus FH22): two replan rows ran the
whole remaining replan job in one tick (about 1.2 s) because `phase()` drained the journal. Nothing drains the journal any more.

**Files.** `h.rec` (the run header: format byte 2, then per section the row count u16 and the layout hash u32), five section
files `pd.sec`, `pps.sec`, `qc.sec`, `oem.sec`, `ext.sec` (a header of id, row count, layout hash and crc16, then 18 bytes per
row), and the small records `ph.rec` (phase marker), `rs.rec` (resume), `mt.rec` (meta: unit order, guard, cable), `at.rec`
(attempt counters), `fin.rec` (Finish). A section is at most about one block. Before format 2 a run was one file per row (up to
112 files plus the header); now it is at most five section files plus the header.

**Unit to section.** The section follows the row's algorithm, so a replan of one unit touches one file:

| Section | Rows |
|---|---|
| `pd` | PD fixed (2.0 and 3.x), EPR fixed and the EPR levels, the PD revision rows |
| `pps` | PPS, SPR AVS and EPR AVS rows |
| `qc` | QC2, QC3, QC3+ (and the Class B rows), AFC, FCP, SCP |
| `oem` | VOOC and SuperVOOC (both), vivo, and the Xiaomi unit (its chain row and every mode row) |
| `ext` | UFCS and anything else |

Rows are addressed by (section, ordinal). Dropping or inserting a row in `oem` rewrites `oem` only, the late AVS rows of the FH22
list rewrite `pps` only, and a verdict rewrites the one section of its row. `Journal::note` marks a row's section dirty, and
`note_plan` marks the sections whose row count or layout hash changed. The page pumps one dirty file per tick (`hw::pump`), the
header goes last, and only when a section's count or hash changed.

**Replay.** The sections hold the rows section by section. The header (format 3) also carries the plan's order: one byte per
row, `order[k]` = where the plan's k-th row sits in the section-by-section array. The planner's step list writes it
(`Runner::steps()`, the same structure the grid uses since 98e2f39) when the plan is journaled or re-planned. Replay applies it
verbatim, so a resumed run executes exactly in the order it was planned in, and nothing re-derives an order (where the Xiaomi
rows sit) from the rows. An order that is not a permutation of the rows is a bad header: the run is not resumable. The phase
marker (section, ordinal, group, algorithm, position, voltage) is checked against the row it names. A marker for a row the plan
moved from under it is void.

**Crash safety.** An arm drops the header first, sweeps stale files, writes the sections, and writes the header last, so a cut
anywhere in it leaves no run at all. A cut in the middle of the rewrite of one section leaves the other four valid (each has its
own crc and hash). Replay checks every section against the five hashes of the header, and the order against the rows. A
mismatch, a bad crc or a missing file is `Problem::BadSection`, and a broken order is `Problem::BadHeader`. The run is NOT
resumable (chosen policy: it never resumes with rows it cannot vouch for). The boot logs
`[CJRN] run not resumable: section X does not match its header, journal dropped` and drops the header. The one window is between a
section's rename and the header write that follows it (one file write): a cut there leaves a section newer than the header, which
reads as a mismatch and costs the resume of that run. An old journal (format 2 without the order, format 1, or any other format
byte) is dropped at boot with a log line (`Problem::OldFormat`) and never read. The next arm sweeps its stale `s###.rec` files.

**No drain, a wait instead.** A request above 5 V that starts a contract names its row in the phase marker, and the marker must
point at a row that is on flash. If the plan changed (a replan, a late AVS list) and its files are not yet written
(`plan_pending()`), the Runner parks the request in the Baseline (the contract stays at 5 V, polled again) until the journal job
is done, and logs `[CJRN] wait-for-replan ms=N` when the request goes. Only a verdict-only change never waits. The EPR rows come
with the first write (2026-12-30): when the baseline EPR entry is asked for, the informational list is in hand and the plan is
still to be written, `Runner::epr_grow` plans them from that list. They are a guess until the entry's own list says the same, word for
word. Then only the header is written again (`note_evidence`: the run heard an EPR list), ahead of any verdict, and nothing waits for
it. Another list, a refusal, a reset, a stop or a lost VBUS first takes the rows back (`epr_shrink`: one "not offered"
placeholder per EPR algorithm) and goes on as without them. So does a resume from a header that knows no EPR list, unless the cut was
in an EPR row: the entry is decided again. A cable the K2 read as EPR capable asks no informational list, and its rows still come at
the entry's answer. Chained
retargets inside a contract are not gated; the file written before the contract covers their marker. The page writes in
the gaps (the link quiet for 80 ms, or 400 ms of waiting, one file per tick). The post-Finish skip rows are not journaled (a
closed run is never resumed).

**Log lines.** `[CJRN] begin|replan ok rows= pumps= busy= worst= elapsed= used=` after each job (pump count, busiest pump in ms,
blocks used), `[CJRN] slow ...` for a single pump over 150 ms, `[CJRN] wait-for-replan ms=`, and at boot the discard / not
resumable / closed lines. A section pump costs about 100 to 150 ms in the worst realistic case (a 112-row section about 250 ms in
the synthetic worst case), against 1.2 s in one tick before.

## Iteration hooks

- `k2_remote charger-test` / `ct_start.py --units qc2,pps_low` (or similar): run an explicit unit list.
- Each unit is a small object with `mode()`, `plan(caps)`, `step()`: no unit knows about any other unit.
