# Roadmap: built, waiting for a hardware check

The code of these entries is merged. What is missing is a look on real hardware, by eye or in a browser, as each **Check:** part says.
Grouped by what the check needs. "Baseus 140W" since 2026-11-17 is the Baseus FH22 2C1A 140W ("FH22 140W"). Open work: [ROADMAP.md](ROADMAP.md). Finished: [ROADMAP_DONE.md](ROADMAP_DONE.md).

- Seen as expected: reduce the entry to one line in ROADMAP_DONE.md with "verified", the date and the version.
- Seen failing: move it to "Current bugs" in ROADMAP.md with the evidence as numbers and log lines.
- The entries are shortened; `git show 02a6dc5f:docs/ROADMAP.md` has the full text as of 2026-12-29.

## Charger-test speed and image size (2026-12-29)

- **D+/D- units with fewer repeats** (2026-12-29; host tests and ARM build only). Medium and Deep before and after on the same
  charger: same rows, verdicts, reasons and levels.
  - QC3 takes QC2's session at a Class A top (5921747c) and ends its 20 V climb at the first plateau (0a1528ec): a Class A
    charger with QC2 and QC3 logs the join behind "Class A" and one climb to 12 V. A Class B charger, and the Baseus CJ11 (20 V by
    QC3 only), keep their 20 V rows.
  - The QC3 20 V ask from the 12 V row ("perf(chargertest): ask QC3 20 V from the 12 V row", host tests only): Baseus 140W, Medium and Deep:
    `target 20000mV` right behind the QC3 12 V row, "Class A: no 20V" about 0.4 s later, then 9 V and 5 V pass without a new handshake, the
    QC3+ line and the QC3 "max" as before. A line `[CT] QC3 20V early: row N asked again` there means the port does not take down
    pulses behind an unanswered 20 V ask: no recorded run shows that case, note the charger. The Xiaomi 20K bank and the GaN 3-port's
    USB-1 still pass QC3 20 V; the Huawei 100W keeps "max" 12.95 V.
  - The QC3 row back at 5 V (4418d41c) and the single last pulse (0d1ced1b): Baseus 140W, OnePlus 120W USB-A (slow fall),
    Huawei 100W (214 mV steps, two single pulses as before).
  - The UFCS and SCP rows back at 5 V ("perf(chargertest): a UFCS or SCP row back at 5 V closes early", host tests only): Baseus 140W, Deep, and
    a Huawei or Samsung charger with SCP: the last 5 V row passes about 0.27 s behind its `active` line (0.5 s before) at the same level, then
    `[UFCS] exit acked` / `ACCP exit` as before and the next unit starts. The FH22 (its exit once cut VBUS): VBUS stays at 5 V.
  - The first QC3 pulse at the ask ("perf(fc): send a QC3 step's first pulse at the ask", host tests only): Baseus 140W, Deep: the `[QC3]` line
    of each sweep point 0 to 2 ms behind `QC3 negotiating` (18 ms before), about 145 ms a point, all rows and points as before. The OnePlus
    120W USB-A (slow fall), the Huawei 100W and the UGREEN 65W (8.0 / 8.1 V toggle) pass their QC3 rows.
  - D+ bias in the Baseline behind UFCS (28bb632b): a charger with UFCS and QC, 10 Medium runs without a failed QC2 5 V row.
  - EPR entry 150 ms behind the 5 V PS_RDY ("perf(chargertest): enter EPR 150 ms behind the 5 V contract", host tests only): Baseus 140W, Deep: the EPR AVS row behind
    the 5 V PPS row sends its entry about 0.15 s behind the PS_RDY (0.5 s before), the EPR rows pass at the same levels and no `[CT] early PD ask` line
    appears. Any other EPR charger at hand: same rows; with that line, the next entry comes 0.5 s (after a reset 2 s) behind 5 V and the row shows no retry.
  - Ask 150 ms behind the second 5 V contract of an EPR exit ("perf(chargertest): ask 150 ms behind an EPR exit's 5 V contract", host tests only): Baseus 140W, Medium
    and Deep: the PPS row behind the 28 V row goes out about 0.16 s behind the PS_RDY (0.5 s before), the 15 V row behind the first 20 V row still with the journal's
    `wait-for-replan`; same rows and levels, no `[CT] early PD ask` line. Any other EPR charger at hand: same rows; with that line, the row shows no retry.
  - EPR entry behind the fixed 5 V row ("perf(chargertest): enter EPR 150 ms behind the fixed 5 V row", host tests only): Baseus 140W, Medium and Deep: the 28 V row's
    entry goes out 0.15 to 0.35 s behind "Return to 5V" (0.5 s before), passes at the same level, no `[CT] early PD ask` line.
  - The list asked once behind a Xiaomi chain ("perf(chargertest): take the chain's own list as the cable read's", host tests only): Baseus 140W,
    Light, Medium and Deep with the EPR cable identity: `[CT] Get_Source_Cap: the chain's own was answered (6 PDOs), not asked again` on every
    PD attach, about 0.3 s less on each, same rows and levels. The Xiaomi 20K bank, the CUKTECH and the Anker A120M (no ask of ours in its
    chain): same lists and rows as before; the OnePlus 120W still logs `cable read` and gets its 7 PDOs. Medium and Deep: the 15 V request behind
    the 20 V EPR row goes out about 0.16 s behind the exit's second PS_RDY (1.44 s without "keep the list known behind the chain's own
    answer").
  - First EPR row without a second list settle (b8dc99c7): Baseus 140W, the row passes about 0.3 s behind its PS_RDY; the UGREEN 65W
    (list in two steps) keeps its rows.
  - 200 ms at 5 V behind the last QC session (19e574e4): a charger with PD and QC logs the 5 V contract of the
    legacy exit in 10 of 10 Medium runs, no Hard Reset; the Anker A120M still waits 500 ms after a run with SCP. Deep now too.
  - No last PD attach behind an exit with a contract ("perf(chargertest): no last PD attach behind a legacy exit with a contract"): Baseus
    140W, Deep: `[CT] PD back in the legacy exit`, the run ends behind that detach, the Switch line reads PD, QC3 (or QC3+), PD as before
    on Results, the card and the web. With Huawei/Samsung on and a silent exit the last attach is still there.
  - Three flat QC3+ bursts (817649ed): Xiaomi 20K bank, Huawei 100W and Xiaomi 120W USB-A still pass QC3+.
- **START journal pumped between the UI ticks** (a69eea17; host tests and ARM build only). The START's section files are
  pumped one per 1 ms loop pass, back to one per 20 ms tick after a pump over 5 ms.
  **Check:** START on the Baseus 140W: `[CJRN] begin ok` with elapsed close to busy; `debug loop` worst pass and a Request
  answer time unchanged; a run cut by a reboot resumes.
- **Runner polled between the UI ticks** (dc08f852; host tests and ARM build only). While a run is active the Runner is
  polled every 5 ms (10 ms on an INA228) with its own VBUS read. Verdicts, measured levels and every ms constant are meant to
  be unchanged.
  **Check:** the Baseus 140W, one Deep run before and after on the same port: same verdicts, reasons and levels on every
  row, shorter timeline; Light and Medium too; one run on the 48 V K2; `debug loop` worst pass unchanged.
- **Early sweep points** (d49507e8, on by default since 2026-12-30; knob `sweep_early`, 0 = off). A flat UFCS / SCP sweep
  point may close on 10 conversions over 60 ms instead of 100 ms. Seen 2026-12-29 on the 48 V K2 and the Baseus 140W, SCP
  sweep off: 6 Deep runs at 0 against 3 at 1, 99 points, none at 1 over 2 mV outside the range of the runs at 0, all rows
  identical, 57.4 s to 55.5 s.
  **Check:** a Huawei or Samsung charger with an SCP sweep, both ways; one Deep run without touching the knob after a boot
  shows `early 1` on most UFCS points.
  Since 2026-12-30 ("perf(chargertest): run a sweep point's window from the ask") the 60 ms run from the ask, not from the grant (host-tested
  only). **Check:** Baseus 140W Deep, Huawei/Samsung on: every UFCS and SCP point within 2 mV of a run with `sweep_early 0`, all rows
  identical, UFCS points closed sooner after the ask than the 126 ms median before, no `FC` failure or missed frame more than before. FH22 the same.
- **One journal write for the EPR rows** (a26df352). The EPR rows go to the journal with the PD plan, so the row behind the first one does not
  wait for a second write (0 to 480 ms before). Seen 2026-12-30, 48 V K2, 1.4.3-790-352be2b1, Baseus 140W: every row as before in 15 of 15 runs; 3 of
  them still waited once (453 to 473 ms), because the first row ended before the write did.
  **Check:** a charger that refuses the EPR entry, and a run stopped during the entry: the EPR rows read as before. A power cut in the 20 V
  row: the run resumes, enters EPR again and ends with the same rows.
- **A cut row's retry that a late announcement hits is asked again** (8f6df289, host-tested only). A port that restarts under a row can announce
  its list later than the 1 s the retry waits. Baseus 140W, Deep, Huawei/Samsung on, 2026-12-30: port back at 29.1 s, retry at 30.7 s, list at 32.1 s,
  AFC 9 V "voltage not reached" and 12 V skipped; 1 of 30 SCP exits, and seen in December before the speed work (QC3+).
  **Check:** the same setup until `cut retry row` shows up again: a `legacy retry AFC` line follows and both AFC rows pass.
- **memset helper and leaner image** (319f9396, 518c2989; boot emulator only). The link turns `movs r1, #0; bl memset`
  into `bl k2_memzero`; `debug cc-probe` and `debug flash` need K2_DIAG_CMDS=1.
  **Check:** `make perf-check` after flashing, `hw_smoke`, `k2_remote debug cc-probe` answers "unknown command" and names
  the switch, `debug lcd` and `debug loop` still answer.

## Legacy fast-charge charger (QC, FCP, SCP, UFCS, USB-A)

- **Huawei 100W USB-C and USB-A: QC3+ "overvoltage" and 5 V miss, QC3 and SCP deep sweeps failed at the ~4.0 V floor**
  Fixed in db9c417f, 0ddeb349, 1f090651, 3e27e7c1, d2638f50, 56f94192, 5c919f08. The SCP sweep caution is verified on
  both ports 2026-12-19; QC3+ and QC3 are not. **Check:** Huawei HW-200500C02, Medium then Deep: QC3+ 5 / 9 / 12 / 9 /
  5 V pass on both ports (USB-A: small down batches, VBUS never under ~4.5 V on the way to 5 V), no `QC3+ failed ...
  overvoltage`, [QC3] step stays >= 20, QC3+ rows past 5 V Caution "steps 2x0mV, not 20mV" with a `[QC3+] steps` line,
  no `FAIL ?` line; QC3 sweep `[QC3] floor ~4010 mV` then a pass with the floor caution, up batches at the floor about
  0.5 s apart. Rerun: Xiaomi 20K bank QC3+ (Medium), OnePlus 120W QC3 Deep. The Baseus FH22 140W USB-A rerun passed
  2026-12-29 (1.4.3-634, 48 V K2): QC3 sweep 3.6-12 V, SCP sweep 4.5-12 V at 100 mV.
- **Shorter waits in the D+/D- units** (2026-12-29; host tests only). One run per charger at Light, Medium and Deep against a run of
  the build before: same verdicts, reasons and levels, and the SCP and QC3 sweep graphs point by point.
  - 70711d49, QC3 joins the QC2 session. **Check:** Baseus 140W USB-A, CUKTECH 120W USB-A, FH22, OnePlus 120W USB-A, Huawei 100W: `QC3 rides
    the QC2 session`, QC3 5 V passes; a `QC3 join: not taken` line is followed by a full handshake and a normal verdict.
  - 04bba71e, D+ 0.6 V in the attach settle. **Check:** CUKTECH 120W USB-A stays at 5 V under it, Baseus 140W on both ports, and a bank
    that rises on D+ 0.6 V with D- at 0 V (Xiaomi 20K): `early D+ bias -> 1`, then a first handshake that passes.
  - 26ad71de, VOOC listen 800 ms on still lines. **Check:** OnePlus 120W USB-C and USB-A name their ident 10 of 10; a silent USB-A port
    ends the family about 1.6 s sooner (an edge of its D+ divider keeps the 1600 ms).
  - d9797cf9, bb4f36f8, cb7d2d10, SCP readback, points under a floor, two-byte set. **Check:** Deep on the FH22 USB-A, Baseus 140W and Huawei
    100W (USB-C, ~4.0 V floor): same untaken points and floor caution, no `set not taken` on a point the build before measured.
  - f20ec6d9, QC3 sweep settle. **Check:** Baseus 140W and Huawei 100W, Deep: each point within 10 mV of the build before.
  - 29844a3e, dead QC3+ batches. **Check:** a charger without QC3+ still reads "no QC3+ response"; Xiaomi 20K and Huawei 100W still
    pass QC3+.
- **Shorter waits in the PD unit** (2026-12-29; host tests only). Same verdicts and levels as the build before.
  - b2381833, a list held 1500 ms in this attach needs no second settle after the K2's own EPR exit. **Check:** Baseus 140W USB-C, Medium:
    the Request after each EPR exit goes out about 0.5 s after the SPR list (1.5 s before). The Anker 2-way splitter and the UGREEN
    65W (two lists 0.3 s apart) still wait 1500 ms after a list that comes by itself; a Xiaomi bank before its chain ends too.
  - 5b985171, the last cable read is the PD unit's attach. **Check:** Baseus 140W USB-C, Deep, spoof EPR 50V 5A: `the run's own cable, the
    unit goes on in this attach`, three attaches before the first row, same cable reads on the card. With the spoof Off: four.
  - 7dbde105, Review estimate. **Check:** Review against the run time at each level, on the Baseus 140W and on one charger without EPR.
- **SCP sweep at 200 mV named a floor the charger does not have** (2026-12-29; 892b2d3d). The Baseus
  FH22 140W USB-A lists SCP 5-12 V; the sweep asked 4.9 V (held at 5 V), then 5.1 V, and read "floor 5.1V, min 5.0V".
  Its top USB-C port passes 2026-12-29 (1.4.3-649): Deep run, Sweep step 200mV, SCP "sweep 4.5-12V", no caution.
  **Check:** the USB-A port, the same run. A Huawei 100W still shows its ~4.0 V floor.
- **QC3 deep sweep that stops short read "deep sweep (0 points)"** A failed QC3 / UFCS sweep reports its peak
  (bfc1b4ba, verified 2026-12-23, UGREEN 65W: 8200 asked, 7903 measured). A QC3 sweep that stops below its top is now a
  caution like the floor, "top 13.6V, max 20V", not a fail, when no 9 V or 12 V row of the run failed (5867479c; host
  tests and ARM build only). A sweep that never moved, lost the source or could not reach a Class A level stays a fail.
  UFCS sweeps are unchanged. The 5 V row after such a sweep asked a session the engine had ended and read as a fail; it
  now opens its own (90ef59b1; host tests only). **Check:** UGREEN 65W or a Baseus Blade H1 bank, Deep run with QC3: the QC3 sweep row is
  Caution, N.N the level the meter read last: "top N.NV, max 12V" (or "max 20V") on the K2, on Steps and on the saved
  card; "top N.NV (QC3 allows 12V)" (or 20V) in `k2_remote charger-test`, `k2_remote cards show` and the web dashboard.
  The 9 V and 12 V rows read as before, and the QC3 5 V row after the sweep passes.
- **SCP above 5.55 V never followed** (2026-12-08). The 16-bit set now uses a multi-byte write `0x1B, 0xB8, 2, hi, lo`
  (b9b3600b, 9882d85c, 5485b928). Verified 2026-12-08 on the FH22 USB-A port: 10 V and 12 V 3/3, Deep run 25 pass / 0
  fail / 13 skip.
  The FH22 140W top USB-C port passes too: 5, 10 and 12 V and the 4.5-12 V sweep, 2026-12-29 (1.4.3-634).
  **Check:** the adapters on the 8-bit path (TOPADRE, CUKTECH, Anker) with the extra multi-byte write.
- **The QC3 line reads the measured maximum** (2026-12-28; 7dffc29f; host tests, renders and ARM build only). When every
  QC3 level passed, the QC3 line is one word, "max 11.9V", from the QC3 Class B 20 V row (never the 12 V row); also in
  cards with step records, web, share pages and qc3_max_mv.
  **Check:** Class A charger, Medium run: QC3 reads "max" and matches the Class B 20 V step on Steps; the Baseus Blade
  H1 (or another charger that stops above 12 V): the value above 12 V; a Class B charger: about 20 V; save the card and
  open its share link: same value.
- **No black cells in the charger test's Results** (user 2026-12-23; k2/bugs-1223). Levels not run are now listed in
  each unit's Skipped line. Light run seen 2026-12-23, 1.4.3-316-e5f5e6ce, 48 V K2, UGREEN 65W (PD, PPS, AVS); Medium
  and Deep on 1.4.3-332-01457371 had no black cell. Light run on the Baseus FH22 140W USB-A 2026-12-29 (1.4.3-634): 5 pass,
  0 fail, 30 skip, 5 V only; the shell text lists every level not run as skipped. The screen was not looked at.
  **Check:** Light run on a charger with QC3, SCP or UFCS and VIVO: no black cell with a left bar, green 5V and
  "detected", "Skipped QC3 9V 12V" and the other units' levels in Skipped lines, the head's "-" count equals them; OK on
  the SCP line and on a skipped level toasts the claimed watts; saved card and k2.html read the same. One Medium or Deep
  run: untested VOOC watts stand in Skipped lines.
- **Legacy chain: SCP join baseline, QC3+ in the QC3 session, no Pd attach on USB-A** (user 2026-12-08; k2/legacy-chain
  adb584db, f2aa861d, 04412960). Verified 2026-12-08 on FH22 USB-A; SCP join and the shared QC3 session seen 2026-12-23
  on a UGREEN 65W and an Anker Nano Neo 65W.
  **Check:** a charger that really does QC3+ (QC3+ pulses after QC3 pulses in one session) or a QC3 Class B one (pass
  take-back); an always-on USB-A port: Pd unit skipped "no PD" (an always-on port that announces PD only after a real
  VBUS cycle could fool it). The Pd skip was seen 2026-12-29 on the Baseus FH22 140W USB-A (1.4.3-634).
- **Module state structs, second set: 8 modules** (2026-12-05, k2/state-structs2; 8 modules moved to one constinit g_st,
  not run on a K2 at the time).
  **Check:** perf-check on a selftest image (systick micros/ticks now inline sample()), a PD soak, a UFCS or QC trigger.
- **Module state structs, follow-up** (2026-12-05, k2/state-structs 47604316..ebfad316). Seen 2026-12-23,
  1.4.3-214-2c32dc0e: LCD paints, log stream, settings kept across reboot.
  **Check:** a UFCS trigger; idle dim and off by eye.
- **Shell words on the host, CDC parser behind K2_LAB** (2026-12-04, k2/shell-host 36ad5c42..58ee3f5b, eebb4c22,
  e443ed81). Seen 2026-12-23, 1.4.3-214-2c32dc0e: sh words, lab refusal, log stream, pd_trace stream.
  `k2_remote fc trigger qc2 --volts 9` armed the 30 s lease and the port was back at 5 V after it, 2026-12-29 (1.4.3-634).
  **Check:** the same from k2sh, which keeps the lease.
- **Compat size pass + gate image-free floor** (2026-12-04, k2/compat-trim a88d5db6..c559a936, 20826dc8). Compat Setup,
  Pick and Result seen 2026-12-23, 1.4.3-214-2c32dc0e; Setup went on 2026-12-31 (k2/library-pages).
  **Check:** Compat with a charger that has no PD list (in that entry, under "Any K2").
- **Kind badges narrowed to the visual areas; blue FC badge; Spoof page one filled square** (2026-12-04,
  k2/badge-scope). Partial 2026-12-04, 1.3.0-917-3fe62d09: Link badges, Results badges and best line, text rows, Spoof
  page all pass.
  **Check:** Home with a QC3 charger and an inline SVOOC phone (blue badge and value, portrait and landscape, grey on
  LAST); Charger results after a run with QC/UFCS and a Xiaomi charger (best line badges, MI row, grey when the chain is
  skipped); PD Trigger list and PD Spec grid show words, no badges.
- **Running: no `?A max` placeholder** Built 2026-11-28 (`k2/tidy-140`): a step with no announced limit leaves the
  limit cell blank. **Check:** a Deep run; the FCP / UFCS 5 V hold shows only the phase word.
- **Results: QC words and SV cap abort cause** Built 2026-11-30 (`k2/fact-words`). **Check:** a QC4+/QC5 or Samsung
  PPS charger's Results row reads its words ("via PPS", "Qualcomm VID, PPS") in two lines; an aborted Deep SVOOC run
  (for example a sink on the other port) reads the cause instead of the watts.
- **PD 3.2, VID:PID fallback, and QC / legacy fast-charge fixes** Built 2026-11-26 (`67bf132f`, `b2369316`,
  `caf6de32`). Seen 2026-12-23: VID:PID beside the maker name (042B:0211 TBTDOCK) on Link and remote identity.
  **Check:** EPR release (`Sink::release()` during EPR entry) and the legacy fixes: A-to-C BC1.2 DCP, QC3 step
  learning, QC3+ 20 V Class B cap, UFCS running before QC.
- **All text literals packed (K2_P) + gate step 8 string guard** Built 2026-11-25 (`k2/strpack-all`, dd5e27f8). Seen
  2026-12-23: card sheet, Results, Trigger rows, remote identity, shell, Memory labels, Lines, QR text, bootinfo.
  **Check:** Who's attached footer words, the FC pill on Home/Detail, SVOOC ceiling and Xiaomi chain notes on cards,
  MSC `STATUS.TXT` and `NATIVE/LIBRARY.TXT`, PD trace rows.
- **Huawei/Samsung switch** Built (`k2/ct-huawei-switch`): Settings row, off by default. Seen 2026-12-23: unit counts
  8/7/4 off and 10/9/6 on, On kept across a reboot. **Check:** Results rows on a legacy charger, and a fresh K2 starts
  Off.
- **Clock tree: 240 MHz PLL, core at 120 MHz by default, HICK fallback** Done and verified (`k2::crm`, `k2::idle`).
  **Check:** fast charge at the automatic clock.
- **A Legacy row waits through a source output restart (up to 10 s)** Built (`chargertest`), not verified. **Check:**
  a charger whose output restarts in a Legacy row is waited through, not failed.
- **"AI..." charger recognition widget** Done (`fastcharge_classify`, `ai_recog`), not verified. **Check:** attach
  chargers with the D+/D- identities and see the widget name them.
- **QC 2.0 / 3.0 / 3+ trigger** Done (`qc`, `fctrig`): QC 2.0, QC 3.0 continuous and Class B verified; QC 3+ at 5 V
  only. **Check:** QC 3+ above 5 V.

## EPR charger (Baseus 140W or another 140 W)

- **PD Spec: the charger keeps to a 3 A cable** Built 2026-12-29 (user idea). C60 `cable_limit`, weight 20: the last stage of a full run detaches once,
  presents a 3 A / 20 V identity and fails an SPR offer over 3 A or a granted EPR entry. A run over a known cable under 5 A judges that cable.
  `pdp_epr` "over cable" no longer fails on the list a source sends in SPR mode (Baseus 140W, 1.4.3-634: PDO 8, score 3).
  Seen 2026-12-29 on the Baseus 140W (1.4.3-649, host-powered K2): the full run logs `[PDSPEC] cable limit: 3 A / 20 V identity presented` and passes C60
  with "limit kept, EPR refused: cable not EPR capable"; a plain attach then lists 20 V 5 A, PPS 5 A and both EPR offers again. `--families caps` with a
  saved 60 W cable: C60 passes with no extra detach, `pdp_epr` gives only the note "EPR, 3A cable", score 0.
  **Check:** VBUS stays at 5 V through the stage. A charger that ignores the cable fails. A charger of 60 W and 3 A at most
  reads "max 60W, 3A"; a self-powered K2 "self-powered".
- **Charger test: "5V release failed" leaves the charger up** (2026-12-04). The release now follows the sink's own
  state (dd2c3a53, d5be9faf, 0ef75e68) and the post-transcap bogus INA226 sample is fixed (3a7eb886). `debug
  vbus-glitch` recovery seen on the Baseus 140W and UGREEN 65W (2026-12-23). Soaks up to 2026-12-05 had no lost rows
  and no release failures.
  **Check:** a soak of about 300 charger runs (Baseus 140W top plug, EPR spoof and no spoof) with `[TCAP] frozen`
  still logged and no `[CT] pd row N lost`, never `5V release failed` with VBUS up. The last-resort "5V release
  failed. Port off" after 2 s of Unsafe (d5480d84) is host-tested only and cannot be forced on demand.
- **Untangle the two tests: Scan protocols and Validate PD Spec run alone** (user 2026-12-19; k2/untangle
  7ed921c6..e9f19186). Steps 1 and 2 verified 2026-12-19 (fw 1226, Baseus 140W, OnePlus 120W); 2026-12-24, 1.4.3-419:
  charger-sweep on refused, no Walk rows. (4) passed
  2026-12-29 (1.4.3-605, Baseus FH22 140W): PD Spec started right after a Deep run passed its Caps family. (3) passed
  2026-12-29 (1.4.3-634, same charger, USB-C): no PPS or AVS sweep in the Deep run, the SCP sweep ran, no PD Spec after it.
  **Check:** (5) PD Spec on a charger with no card saves its section and run (pd-spec saved lists it); then Scan protocols
  on it, also on another list: log "[CARD] scan joins card N", one card with both sections, no "changed, was run" line.
  (6) charger-sweep on logs "[TEST] pps/avs sweep refused: PD Spec runs the sweeps".
- **Web Offer details list the EPR offers; the remote keeps the held EPR list** (2026-12-08; k2/web-offers-epr). On
  2026-12-23 (Baseus 140W) the held EPR list was lost after a PD and SCP run; both faults are recorded as fixed under
  Current bugs.
  After a Light and a Deep run on the Baseus FH22 140W, k2_remote pdos kept both EPR offers (held: true), 2026-12-29
  (1.4.3-634).
  **Check:** after a Deep run, the K2 Offers page and the dashboard ("EPR held") show the same EPR offers. Web page at about 960 px after a Light run: details PDOs 1-9 with 7 grey, "8
  PDOs, EPR listed only", 28V and 15-28V (5A) rows, no overlap; --json pdos epr_list.pdos 8 and 9.
- **A Light run's EPR list kept, marked "listed only"** (user 2026-12-08; k2/light-epr-list 72740072, 48d49eb2,
  d7338ee1). Verified part 2026-12-23, 1.4.3-254-27daa7c1, Baseus 140W: Light run keeps 9 PDOs, 140 W, listed true.
  **Check:** a Light run then a Deep run with the EPR cable (5A class) removes "listed" on that entry; export and make
  site show "EPR listed only" in the list header.
- **fusb302 driver state in one struct (size lever 5)** (2026-12-05, k2/fusb302-state 518dbea8..3fbbc6e6; one constinit
  detail::g_st, not run on a K2 at the time).
  **Check:** perf-check on a selftest image (PD service/poll checks), then a PD soak with the Baseus 140W (attach, caps,
  requests, detach, re-read).
- **Web offer-kind badges** (2026-12-03, k2/web-badges 28570e1b). PD, QC, MI, UFCS, EPR badges seen on the web card and
  Charger page 2026-12-23.
  **Check** on the web with a live EPR charger: an EPR AVS offer reads AVS, a fixed PDO above 20 V or at position 8+
  reads EPR.
- **Web UI `#charger` / `#link` EPR classification & survey EPR offers (`DEBUG_EPR_INFO`)** (2026-12-03, k2/integ;
  browser tests only).
  **Check** over live WebHID with an EPR charger: a 21 V SPR PPS is not labelled EPR; #charger merges the survey's EPR
  offers (28V 5A, AVS 15-28V) into Source caps and Offers; PD Trigger and wire Offer details stay on the live caps.
- **Link Overview slices in the Stack layout** Built 2026-12-01 (10424da5). Seen 2026-12-02 (1.3.0-776-df715df6,
  inline 45W charger, e-marked cable, PPS sink): sorted and packed rows, live row, stale LAST grey, `stack_low 6632
  B`. **Check:** landscape, "+N more" with the live row pinned (Baseus 140W inline or OnePlus 120W), and a direct plug
  showing Cable "none".
- **Cable LIMIT judged in the live contract's kind** Built 2026-12-01 (184da50b). Seen 2026-12-02
  (1.3.0-776-df715df6): a 20V 5A 100W e-marked cable shows no `LIMIT` on a live 3A/33W PPS contract. **Check:** a 3A
  cable shows `LIMIT`; the setup Baseus 140W -> K2 inline -> Baseus 10K bank on fixed 20V through an OPPO 20V 5A cable
  reads CABLE 100W without `LIMIT`.
- **EPR Enter Failed reasons: one decoder** Built 2026-11-28 (`k2/tidy-140`): one decoder `pd::epr_fail_name` for K2
  and tools. Seen 2026-12-23 (Baseus 140W, `pd request 8` with cable none): log, `diagnose`, Diagnosis page and
  charger-test skips read "cable not EPR capable". **Check:** the charger test Results detail of that step reads the
  same words.

## PPS or AVS charger

- **PD Spec: meter noise no longer restarts the PPS settle** Fixed in 92871e14: `pps_settle` is judged on a mean of 16
  samples. In a host model the mean of 4 read a third of clean steps late at 6.5 mV of noise on either monitor, the
  INA237's 16 averages none; the INA237's real noise is not measured. The row stays unverified and not scored.
  **Check:** 48 V K2 (HW Q7.03), Lenovo C135, PD Spec, cable EPR 50V 5A, as on 2026-12-28: `pps_settle` fails near the 8
  of 360 of 1.4.3-512, not the 116 of 1.4.3-554, the score unchanged by it. Same charger on the 36 V K2: a like count.
- **PD Spec matrix shows an unverified check as fail** Fixed in 8e7b0ad3; matrix cells read "unverified" on the K2
  (verified 2026-12-24, 1.4.3-419-30b05689, UGREEN 65W). **Check:** the APDO matrix P70 cells (`i` web, `U` host text)
  on a new share of a PPS charger.
- **Offer-kind badges on every screen; Compat Result rows by marker + note** Built 2026-12-03 (`k2/kind-badges`);
  scope narrowed 2026-12-04 to Home, Link and the charger test's Running and Results. Seen 2026-12-23
  (1.4.3-214-2c32dc0e, 48 V K2, 5 V 3 A dock): PD badges on Home, Link, PD Spec, card list and grid, Compat rows by
  marker, grey/LAST. **Check:** PPS, AVS and QC badges live.
- **Results PD line drill-in** Built 2026-11-27 (`b9a820da`, `1295db5b`, `1823a313`; 2026-11-28 `No offer` row and
  range footers). Seen 2026-12-23: OK on the PD row opens its steps. **Check:** OK on a PPS, AVS and `Skipped` row
  (lists, footers, Detail, BACK), one Xiaomi row on a Xiaomi charger, and on an SPR-only charger the dim `No offer`
  row with Results `nS` equal to `k2_remote ct` `n skip`.
- **Charger-test levels** Built (`k2/ct-level`). Seen 2026-12-23: Test level survives a reboot and sets the Review
  counts. **Check:** on a PPS charger (Anker IQ4) a Light run keeps VBUS at 5 V (no Request above 5 V, `vbus_fast`
  never above 5.5 V), listed levels green, unasked ones under Skipped, header "Light run"; `stack_free` stays above
  its floor.
- **SPR AVS 9-20 V requests** Row says partial (request fields exist, no UI), but `ui_pdtrig.cpp` now lists AVS PDOs
  and the Trigger page retargets a held PPS / AVS contract. Not verified. **Check:** request an SPR AVS voltage
  between 9 and 20 V from the PD Trigger on a charger that offers it; high voltage, watch VBUS.

## PD charger with special behaviour (offers that change, refusals)

- **PD Spec: caution when the charger never asks the cable** Built in e7b0fe94 (user decision 2026-12-29). No SOP'
  request after the re-attach gap and the one Hard Reset: the run goes on as Off with the toast; a charger that is EPR
  capable, over 60 W or offers over 3 A also gets the note `cable never asked`, no penalty. Host tests only. **Check:**
  host-powered K2, warm START with cable EPR 50V 5A on such a charger (log `[PDSPEC] cable not read` or `cable not
  asked` after `hr for cable`): Results shows "note" on Fixed per PDP (EPR per PDP when that one fails), OK reads `cable
  never asked`, `k2_remote pd-spec` prints `CAUTION: The charger did not read the cable`, the card and the web page show
  the note. A charger of 60 W or less, 3 A at most: the toast only. A charger that asks (Baseus 140W): no note.
- **A refused question took the asked level with it** Fixed in 754609fe and 0a2cd1dc: a refusal of the K2's own
  question ends the question and the Request goes out. Host tests only. **Check:** a charger that refuses
  EPR_Get_Source_Cap: `pd attach`, then `pd request 2` inside the auto read: 9 V comes and no "rejected".
- **Our reply to a VDM can overwrite our own queued Request** Fixed in 5ee87abe: every answer has its own slot and
  leaves first, then the Request. No harm seen 2026-12-24 on the UGREEN 65W, which sends no VDM and lost no message,
  so the fault itself was not met. Baseus FH22 140W clean 2026-12-29 (1.4.3-605):
  10 attaches, Link reset 5 of 5, `pd-reread` 3 of 3, no Hard Reset. **Check:** Baseus 140W, UGREEN 65W and a charger that asks for our identity: `pd
  attach` and Link Reset & re-read x3, no `Hard reset sent`; a 0x2717 charger still ends its chain with the new list.
- **A Request whose GoodCRC is lost can be sent twice, and the message after a failed send can be dropped** Fixed in
  d3a5b670, 6c4cc427, 08c7f823 and 890cad34. No harm seen 2026-12-24 on the UGREEN 65W, which lost no message, so the
  fault was not met. Baseus FH22 140W clean 2026-12-29 (1.4.3-605):
  10 attaches, Link reset 5 of 5, `pd-reread` 3 of 3, no Hard Reset. **Check:** Baseus 140W, UGREEN 65W and a charger that asks for our identity: `pd attach` and Link
  Reset & re-read x3, no `Hard reset sent`; in a trace with a RETRYFAIL the next new message has the next id.
- **FUSB302 I2C NACK storm fix + runtime bus recovery / fast->slow fallback** Built 2026-12-02 (`123fcc63`,
  `77453277`). Seen 2026-12-23 (1.4.3-292, 48 V K2, Anker Nano Neo 65W): `nack=0 nackfail=0`, speed fast on a healthy
  bus. **Check:** with a charger or bus that hiccups (`pd attach`): no 8x NACK amplification, no fake `TRACE POLL`
  flood, `i2c.speed` steps to `slow` with one `[FUSB302] I2C NACK burst` log on sustained NACKs, a silent POR restores
  the registers cleanly, `stack_free` unchanged.

## UGREEN chargers

- **A question the survey never sent reads "no answer"** Fixed in 50860dbe; the survey counts were verified 2026-12-24
  (1.4.3-434-1e359665, UGREEN 65W). **Check:** Link > Charger, Modes row reads "no SVIDs" and its Read row "2 of 5
  answered", the refused questions "not supported" (after `pd detach`, `pd attach`, 10 s); on a charger with SVIDs the Modes row is as before.
- **A cancelled charger test loses the charger's identity on Link** Fixed in 9442838c; verified for cancel 2026-12-24
  (1.4.3-429-464ddb7d, UGREEN 65W). **Check:** Back on Running: `pd detach`, `pd attach`, wait 5 s, `charger-test
  start --units pd --cable off`, wait 3 s, press Back, wait 8 s: a second `[SURVEY] auto read` in the log, and Link >
  Charger shows the same ID and Ext as before the run.
- **SCP 5 V "unsupported" 2 of 3 in a mixed soak** Cause: the soak took a still-releasing VBUS for an awake charger.
  Fixed on k2/fcdark-1224 (`tools/k2_mixsoak.py` watches VBUS for 5 s and wakes a dark charger; the K2 also wakes one
  itself). The failure repeated on 1.4.3-392. **Check:** repeat the soak with seed 1231, tests 57 to 58 and 132 to
  133, on the UGREEN 65W.
- **One Prove live pass took 27 ms: a pill's close rendered the whole page** Fixed on k2/redraw2 and k2/review-1224;
  partly verified 2026-12-24 (1.4.3-379-04192c27): 27 ms became 23.0 to 23.2 ms in the arming pass; the later split
  (pill first, then the cell) is not measured on hardware. **Check:** Sink library > a sink > Prove live on a UGREEN
  65W, `debug loop` reset before OK: page_ms under 15 and no pass over 20 ms from arm to result; the pill's band is
  whole after "Asks for ..." goes, portrait and landscape.

## Xiaomi chargers, banks and cables

- **Room for more protocols: 640 B of RAM, 416 B of main-loop stack, 4.2 KB of image** (k2/room-1224,
  06e0bf85..ddbcbb04; its fc::Engine / pd::Sink "Left" was closed by 81edf645 and friends). Seen 2026-12-25,
  1.4.3-492/-500, 48 V K2, UGREEN 65W: 14 h soaks, screenshots, perf-check without a slowdown.
  **Check:** a Xiaomi charger's login.
- **Firmware size: 4.7 KB back** (k2/size-1222, 4d75fa8d..415120e9; image 792980 -> 788252 B). Seen 2026-12-23,
  1.4.3-214-2c32dc0e, 48 V K2: boots, info answers, every walked page and font draws.
  **Check:** a second flash over this image; a charger test on a Xiaomi and on a UFCS charger; the web page on Windows;
  make perf-check.
- **Wake / attach consistency pass: one detach rule, one START wait** Built 2026-11-29 (5e30c4ca, f4564500, 77cfc809):
  `pd::DarkWait` and `pd::StartWait` shared by charger test, twin and PD Spec. Seen 2026-12-23: 5 charger-test runs
  and a twin run worked. **Check:** a PD Spec START that times out (retry, then the second wait) and the Xiaomi bank
  warm START.
- **PD Spec: share record fails, card identity** Built (`k2/pdspec-record`: 2f10420f 35f4b00d): record ver 3 keeps
  true fail counts; a PD Spec run takes the identity at START and joins the charger's card. **Check:** Xiaomi 55 W
  bank, delete the "(unnamed)" card 5 first, with a ZIMI card from the charger test: a PD Spec run adds its section to
  that card (tail T+S, no new card); `pd-spec result` penalty and score equal the screen's.
- **One 1500 ms Rd-off gap; a warm START emulates a fresh plug** Built (`k2/wake-gap` 54ab091a, 625556b0):
  `pd::kRdOffGapMs` = 1500 for every re-attach, warm PD Spec and charger-test START. Seen 2026-12-23 (UGREEN 65W):
  warm PD Spec start and charger test as designed, cold START immediate, `debug detach` holds VBUS dark. **Check:**
  (b) Xiaomi bank awake, `pd-spec start --confirm --cable vendor:2` logs `warm start`, `cable asked`; (e) a
  self-powered K2 START has no Rd-off; time the 1.5 s of `debug detach`. Unsettled: the 4 s cable window is a guess.
- **PD Spec: one Rd-off gap, Xiaomi cable auth for every Xiaomi-VID spoof** Built (`k2/pdspec-auth` 91b0e144,
  932bfe40): the SOP' 0x27170104 cable-auth answer is gated on VID 0x2717, so saved clones answer too (the gap is now
  1500 ms). **Check:** bank awake on the top port, `pd-spec start --confirm --cable vendor:2`: `[EMK] cable-auth
  vid=2717: armed`, any `[EMK] Mi cable-auth req=`, the outcome line. The answer is still inferred, not proven on a
  wire.
- **PD Spec: never plan or judge from a corrupt Source_Capabilities; RX FIFO read only once the frame is whole** Built
  (`k2/pdspec-capsguard`): `rx_take()` waits for the whole frame and checks its CRC; `pd/caps_sane.hpp` refuses or
  stops on an impossible list. Seen 2026-12-23: two dock runs with no "caps refused", no "rx CRC bad". **Check:**
  UGREEN Nexode Air 65 W and Xiaomi 55 W bank runs: no "caps refused", and no `[PD] rx frame good but CRC_CHK clear
  after 4 ms`.
- **PD Spec: ask for the SCEDB, "no SCE" when unanswered** Built (`k2/pdspec-sce`): `Ph::Sce` asks
  Get_Source_Cap_Extended up to 3 times; unheard, the caps rules read `no SCE` notes. **Check:** a cold-charger START
  on the Xiaomi 100 W reads "PDP 100W, ext" with one or two asks on the capture; a charger with no SCEDB sends
  Not_Supported (3 asks, then "no SCE") and the sink stays Ready, no Soft Reset.
- **Xiaomi unit** Built: the 0x2717 chain row, list diff, one row per unlocked mode by watts, cable limit skips,
  Xiaomi card section (format 12); host-tested on the 20K, FH22 and CUKTECH 120 W lists. **Check:** a charger test on
  a Xiaomi charger or bank shows these rows on screen and on the card.

## OnePlus or OPPO charger

- **Deep Charger Test and PD Spec: one sweep, two readers** (user 2026-12-15; superseded). Deep and PD Spec are
  separate again; since 2026-12-19 the charger test runs no PD sweeps. Built and verified 2026-12-24: the upward QC3
  and UFCS sweeps, the Cable, D+/D- and Switch rows (9ee30a52, d46624f8), and Last result on Review (d4c74907). The
  QC3 floor handling (0ebc2332) is verified 2026-12-15 and 16.
  Seen 2026-12-31, 1.4.3-849, OnePlus 120W: QC3 at 3.6 V reads "Floor 5.0V"; the Cable row reads none / 3A / EPR and OK says
  "Offers follow the cable".
  **Check:** the Cable row and its toast on the Baseus 140W and NOVOO 100W.
- **VOOC-family cells name the unit, not 5V** (user 2026-12-08; k2/vooc-label b4dd18c2 and card follow-up). Seen on the K2 2026-12-31, 1.4.3-849, 48 V K2, OnePlus 120W:
  the cells read "detected" and "50W 65W 100W 120W", no "5V". **Check:** the same run on the web page.
- **SysTick stamp race fix, gate-derived IRQ tiers, fault-on-nested MSP accounting** Built 2026-11-27 (`beff440e`,
  `94dda604`, `7adc8778`). Seen 2026-11-27 (Baseus 140W): full charger test 40 pass / 0 fail, no reboot; 2026-12-23:
  IRQ stack low 1112-1196 B of 1344 (msp_size is 1344 since 7664a86b), 11791 trace records with no backward time step.
  **Check:** D+/D- sniff and the SVOOC trigger.
- **Lab OPPO / OnePlus probe** Built, off by default (`k2_remote pd oppo-probe [--skip-swap] [--steps mask]
  [--auth-words HEX x4] [--repeat N]`, `pd oppo-power MV [MA] --confirm`), host-tested only. **Check:** OnePlus 120 W
  on the top plug, genuine cable dangling in the bottom port, spoof off, with and without `--skip-swap`, then cable
  unplugged; `oppo-power` above 5 V needs `--confirm`.

## Another particular charger or bank (named in the entry)

- **Faster charger test: the runner's own waits** (2026-12-29, k2/speed-runner; not verified past 803c1b67, whose run on
  a K2 kept every result row and took Light from 15.1 to 9.7 s). Each wait now ends on evidence, the long one stays for
  what lacks it (docs/features/CHARGER_TEST_FLOW.md). **Check:** the same rows, verdicts and levels as before on each:
  - PD rows close 300 ms into a flat level (921b429f, 271bc9e7, 73d772d5): TOPADRE 20 V, Baseus FH22 15 -> 19 V and a UGREEN
    PPS row still take the whole hold; the web shows a complete curve per row.
  - 150 ms at 5 V between two PD rows, now with the real sink (1ea1be20): Baseus 140W Medium, about 150 ms from the 5 V
    PS_RDY to the next Trigger. The first EPR exit goes on after about 500 ms (5fb7f2ea): Baseus 140W Medium. A Deep run
    asks the list once per attach (97f6ae3c; since 2026-12-30 in the 3 A cable read too, its list is at 3 A): no `asked again` line,
    `cable check: read 1 st=1 top=3000mA` with the fingerprint of the build before: Baseus 140W, OnePlus 120W, A120M.
  - The run keeps START's attach, reads its answers and counts its 5 V (da438bf8, 863eeb21, a269a9bf, b67e315f): OnePlus 120W,
    Anker A120M, a Xiaomi brick and a charger without a vendor chain; the card names the same charger and PDP.
  - The list ask right behind the vendor chain (d001f5d4, 3bd3949a): A120M 24 STARTs without a Hard Reset, Baseus 140W,
    Lenovo C135, OnePlus 120W, X865.
  - D+/D- rows and the SCP exit restart (803c1b67, fdcebd3d): CUKTECH, OnePlus and Huawei 100W USB-A, Xiaomi bank, Baseus
    140W Medium with the SCP rows on.
  - No dark wait on a port without CC (f369d835, 4c31c018): any USB-A port, 3 s shorter per run.
  - A plain detach ends after 100 ms of dark (ca42e93a): OnePlus 120W, CUKTECH C1 (its cable look), A120M, NOVOO RG100.
  - No re-announce watch on a port without CC (89f038c8): X865.
  - The early D+ bias runs under a source's repeated list ("perf(chargertest): early D+ bias under the source's repeats"): Baseus
    140W Light with Huawei/Samsung on logs "[FC] early D+ bias -> 1" before "start FCP", FCP answers about 0.9 s sooner. Also UGREEN
    X865, Anker IQ4, Lenovo C135, OnePlus 120W and A120M, first unit FCP or QC: the same rows and levels.
  - The early D+ bias behind a port restart ("perf(chargertest): early D+ bias behind a port restart"): Baseus 140W Medium with
    Huawei/Samsung on logs "[FC] early D+ bias -> 1" about 0.4 s after "[CT] port restart" and "[AFC] settle ... waited=0ms" right behind
    "start AFC", AFC 9 V active about 1.2 s sooner, AFC and QC rows as before. Also UGREEN X865, Anker IQ4 and A120M (the port that restarts
    at every SCP exit), 5 runs each: the same rows, and no "early D+ bias" line without a restart or an attach in front of it.
  - An SCP set that stops above its target ends 800 ms after the stop ("perf(fastcharge): end an untaken SCP set 0.8 s after VBUS stops"):
    Baseus 140W and UGREEN 65W Medium with Huawei/Samsung on, the 4.5 V row behind 12 V logs "SCP floor" about 1 s after "write 0xCA"
    (2.06 s before), still "set not taken", and the 5 V row behind it passes. Huawei 100W, Anker IQ4 and OnePlus 120W: every 4.5 V row that
    passed before still passes.
  - UFCS inside the first wait ("perf(chargertest): try UFCS inside the first wait"): Baseus 140W Light and Medium start UFCS right
    behind "Verify 5V" and pass the same rows. Anker Nano Neo 65W, 20 runs: "[CT] early UFCS: no reply" is followed by a normal UFCS
    unit, VBUS stays up in between, and UFCS is missed less often than before (32 of 142 starts). A charger without UFCS (OnePlus
    120W, NOVOO RG100): the usual "no handshake" skip at the usual time, QC and FCP as before.
  - QC2 20 V on a Class A charger ends after 0.8 s ("perf(chargertest): end the QC2 20 V row sooner on a flat 12 V"): Baseus 140W
    Medium, "Class A: no 20V" as before. JT-P18 USB-A and the Blade H1 bank still pass QC2 20 V.
  - The 150 ms behind a 5 V PPS row too ("perf(chargertest): 150 ms at 5 V behind a 5 V PPS row"): Baseus 140W Medium, about 150 ms
    from its 5 V PS_RDY to the next Trigger; the row behind it passes.
  - A deaf source's legacy exit ends after 0.5 s ("perf(chargertest): leave a deaf source's legacy exit after 0.5 s"): Baseus 140W
    Light and Medium with SCP on log "no contract in 500ms" and the next attach gets its list as before; A120M 75 or more
    exits, Light (SCP at 5 V alone) and Medium, without a dark port.
- **Anker A120M (Anker Nano 65W, VID 0x2717, PID 0) goes dark after a charger-test run and does not wake**
  2026-12-20/21: VBUS stays 0 to 13 mV for hours; recovery is AC off 2 to 3 min or a long rest. An SCP exit restarts
  the port and about 1 in 20 to 25 restarts never finishes (Accept without PS_RDY); not preventable from the sink
  (pattern `dark-with-rp-no-vbus`). Built: 27e02134, dd8cb31a, a1ce4103, d107dae2 (verified 2026-12-21); b48f57bb
  (sink answers caps after its own Hard Reset) is host-tested only. Settings > Huawei/Samsung Off (default) avoids it
  (47 of 47 Medium runs). A run whose legacy exit ends `no contract (hard reset)` now says so (041d85b3; host tests,
  one card render and ARM build only): "Charger dark: unplug 3min" on Results and the card head, "Charger went dark.
  Unplug it from the wall for 3 min" in the tools. A `no caps` ending (PD-silent after FCP, Baseus 140W) shows nothing.
  **Check:** Anker A120M, Huawei/Samsung on, Medium with units qc2 and scp in a loop until a run logs `[CT] legacy
  exit: no contract in N ms (hard reset)` (about 1 in 15 to 25): the red line stands where the best line was on Results,
  and on the saved card's head; `k2_remote charger-test` and the web dashboard say it too; the K2 does not reboot. A
  Baseus 140W run with `no contract in 3000ms (no caps)` shows the usual best line. In the same loop watch b48f57bb:
  after the K2's Hard Reset the next caps get a Request.
- **PD Spec stopped on a bank that withdraws PPS after the PPS timeout, and saved nothing** 2026-12-16, Baseus Blade
  H1 HD 20K bank, USB-C. Fixed in bfc1b4ba (keeps the verdict, records "PPS withdrawn after timeout until re-attach",
  re-attaches once and goes on; a stopped run logs that it is not saved). Host tests only. Decided 2026-12-29 (user): a
  stopped run is not saved, the card keeps its last full run. **Check:** same bank, Deep
  with Then PD Spec: the `[PDSPEC] note PPS withdrawn after timeout until re-attach` line, a detach gap, the 6-PDO
  list with PPS 3.3-13 V 5 A back, the Hard Reset and Detach items, `finish done`, card saved; the Results toast reads
  "PPS withdrawn until re-attach".
- **Firmware size: 45.3 KiB free, was 3.9 KB** Image free went 3,928 to 46,384 B and a boot gate step was added
  (9e1077d4, bf2e7175, 4b6e4812), verified on both K2s 2026-12-22 (1.4.2-1443-a34dc219). On the 36 V K2 with the Anker
  A120M, PD Spec read 36 pass, 4 fail, score 1897 with more `pps_stable` and `pps_toggle` misses; the 48 V K2 before
  the size work read 933. **Check:** PD Spec on the Anker A120M, before and after the size work on the same K2: not
  yet compared. QC3+ on the NOVOO 100W is erratic on both images (9 V timed out in 4 of 8 and 3 of 7 Medium runs).
- **START on a pulsing USB-A port started no run and said nothing** A pulse detector latches the train; START presents
  Rd and waits, Home and Graphs hold `Port pulses`, and a spoofed identity gets a USB-A cable warning (81d46762).
  Verified 2026-12-19 on 1.4.2-1151-81d46762 (48 V K2, Xiaomi 120W MDY-14-EE USB-A port). **Check:** on that port, the
  K2's own `Start anyway` and `Start, skip spoof` buttons, and a phone charging through the K2. The charger stops
  pulsing after the plug has sat in for several minutes and pulses again after a replug.
- **Shared-port VBUS cut: the Rd stays on its line** The Rd stays on its CC line when a shared port cuts VBUS; seen
  2026-12-17 (1.4.2-1101-62730fbd) on a NOVOO GaN 100W 2C1A C2. **Check:** the Link page shows "VBUS cut" on that
  setup (a Pixel on the A port, `pd attach` on C2).
- **The Trigger scan ends when the charger cuts VBUS after an SCP step** Fixed in 222fad38: the scan waits up to 10 s
  for VBUS to come back and goes on; a step that cuts twice ends as source lost. Host tests only. **Check:** the same
  charger (VID 0x2717, 65 W, 7 PDOs, 36 V K2 powered over USB), Trigger > Scan protocols: after the SCP cut the scan
  runs AFC to QC3+; an unplug mid-scan says `Charger lost` after about 10 s.
- **Device twin: the same list read "limited by the cable" or "by this charger" depending on what ran before** Fixed
  in 70c95c81 and 7792377a (shortfall levels count only when they beat the contract; a known power claim is asked
  again after the proof's last attach). Host tests only. **Check:** 36 V K2 top plug in the 48 V K2 on the Anker
  A120M, no e-marker: `twin predict` before and after `twin run 4 5 6 --confirm` reads the same limiter for every
  twin; the stream shows one Get_Source_Cap_Extended after the last attach, after the chain, no Hard Reset, then
  `[TWIN] live end done`.
- **`pd status` still says "VBUS cut, Rd held on CC2" after `pd release`** The related case is fixed in 7bc86526
  (status named the hold after our Rd was off); the text after `pd release` is right. Host tests only. **Check:** `pd
  attach` on a port that cuts VBUS (NOVOO GaN 100W C2), then `pd-reread --abort`: `pd status` shows no hold.
- **VOOC "detected" on the Huawei 100W USB-A port: real, not a false detection** The detection is real (the charger
  clocks D+ itself; no code change). The OPPO row now reads "cable presented, no PD link, auth not asked" (d482f7e7),
  host tests only. **Check:** that row on the Huawei 100W USB-A port with its A-to-C cable in the bottom port.
- **The same charger fails about twice as many PD Spec stable and toggle levels on a 36 V K2 as on a 48 V one** Cause:
  only the INA226 switched to single conversions; the INA237 stayed on 16 averages. Fixed in 5005ee5c (single 150 us
  conversions, INA228 too, untested); the capture is verified 2026-12-28 (1.4.3-545-9e49a2ab). **Check:** Anker Nano
  Neo 65W PD Spec on both K2s, same port: `pps_stable` and `pps_toggle` fail counts within 20 % of each other.
  Expected (inferred): the 48 V K2's counts rise towards the 36 V one's.
- **UFCS "no handshake" in 2 of 5 runs on the Anker Nano Neo 65W** Cause on our side fixed on k2/small-1224: an echoed
  first Ping was taken as the source's answer; the handshake now runs up to 3 times (`test_fc_ufcs`). Host tests only;
  why the charger misses the first one is not known. **Check:** 10 single `ufcs` runs on the Anker Nano Neo 65W, 5
  right after a unit that re-attaches it: no "no handshake". Read the `[UFCS] hs` lines (one per attempt) and note how
  many runs needed the second or third. Three false passes in one run: the D+/D- capture is still needed.
- **A request that met a new attach was lost, and the K2 said ok at 5 V** Fixed (`attach_wait`, ask once more on the
  new list; `bad-choice`, `aborted` and `timeout` results) and partly verified 2026-12-24 (1.4.3-406 and -419, UGREEN
  65W). **Check:** the charger swap, other-list and reset races. UGREEN 65W: `pd attach`, `pd release`, wait for
  "Contract released", `pd request 7 --mv 10500 --confirm`, then swap to another charger that has the level inside the
  10 s: exit 5, 5 V. The same from the Trigger page.
- **453 ms main-loop gap in the ui stage when the source is lost mid QC3 sweep** Fixed in 0d646524: a Done or Stopped
  run takes its Rd off at once. The Stop case is verified 2026-12-23 (1.4.3-212, loop_max 42 ms). **Check:** the QC3
  sweep loss was not rerun: Anker A120M, charger test with QC3 Deep, source lost mid sweep: no `Rescan requested` at
  the run's end, no 450 ms loop gap, and the next `pd attach` gets a contract.
- **PD Spec first on another list hides the charger test's results on the K2** Fixed in 58bd0be3: the scan joins the
  card PD Spec made and gives it its list (host tests only). **Check:** PD Spec on one list (80 W), then the charger
  test on a different list (65 W) of the same charger: one card with both sections, and the library row opens it.
- **PD Spec: a list change mid-run is an event, not a stop** Built on k2/caps-epochs (per-list runs, Unlocks passes,
  Lists page); unlock passes and list rows are verified 2026-12-19 to 2026-12-24. **Check:** a list change inside a
  run (never seen: the Anker Nano Neo 65W changes before the run settles), and OK on every Lists row. Expect `[PDSPEC]
  list changed (voltage, act=0): this run is saved, the next goes on the new list`, a second run on the new list's
  card, `pd_spec.py report` of both prints "2 source lists judged"; a splitter change after a Request names "after the
  K2's Request of PDO n". Also a Xiaomi charger that offers 6 A only to its own cable: `pd_spec.py run --unlocks
  --confirm` makes three presentations with a detach gap before each.
- **The run-start scan presents Rd on both CC lines for ~520 ms after a detach** Fixed in 64214fe9: a run with no line
  known holds Rd on one line, never both; partly verified 2026-12-23 (1.4.3-307, UGREEN 65W). **Check:** `pd detach`
  then `pd attach` on a charger on each CC line; then, when on hand, the slow-wake and shared-port chargers:
  `direct-plug-one-line-wake`, `rd-rd-debug-accessory-latch`, `vbus-cut-rp-stays`, `rp-after-rd-on-cc1` and
  `slow-rp-wake`.
- **VOOC family failed "hard reset" on a bank with no VOOC** Fixed in bfc1b4ba: a source Hard Reset in a VOOC session
  with no ident skips the family "blocked by PD". Not verified on hardware. **Check:** the Baseus Blade H1 bank, Deep
  run: VOOC, SVOOC, SVOOC65 skipped "blocked by PD", one VOOC session (`[FC] start VOOC` once).
- **legacy-off-on-direct-plug: the card note is not built** Built in d12b8f32: a direct top-plug run records it on the
  card, and the web card says so when it lists legacy protocols and none passed. Host tests only. **Check:** a direct
  top-plug run on a charger that hides legacy there, then open the card on the web.
- **PD Spec `epr_keepalive` skips "no EPR proof" with the EPR spoof** Fixed in 0e0ec08c and 7843e272; K20 alone and
  full runs verified 2026-12-12 and 2026-12-23 (Baseus 140W). **Check:** the PPS-timeout-then-K20 path (a Hard Reset
  drops the EPR list before K20) needs a charger whose PPS timeout fires: K20 is still judged.
- **PD Spec caps: a captive cable reads as a 3 A cable, so >3 A offers fail "over cable"** Fixed in e9427b8c (a cable
  that was not read gives the note `cable not read`, no fail; user decision 2026-12-13); verified for an unread and a
  read real cable 2026-12-12 (Baseus 65W strip + EPR cable, UGREEN 65W + 100 W cable). **Check:** the 67 W captive
  charger, `pd_spec.py run --cable off` on a warm START: log `none read`, cable line `off (no cable read: ...)`,
  `pdp_fixed` / `pdp_pps` cells read the note `cable not read` (OK toast: PDO 5 / APDO 6), not fail.
- **PD Spec caps: headline words the wrong bit's value** Fixed in e9427b8c: the cell, Worst and the claim headline
  name the bit they keep; seen on the Baseus 140W 2026-12-12 ("EPR per PDP: 5A over cable"). **Check:** the 67 W
  charger, `pd_spec.py run --cable 3a`: the claim headline reads `Fixed per PDP: 3.35A over cable` on the K2 (Claim
  row OK), in the `pd_spec.py` report and on the web; an old run file still reads `?A over cable`.
- **TOPADRE 65W UFCS no longer answers** (2026-11-30, likely setup, not firmware). UFCS passed 5-20 V on the charger's
  own C1 cable into the bottom port in 2026-11; the C2 port gives no handshake, and the worn bottom port now breaks
  the UART frames. Baseus 140W UFCS passed 7/7 on the same build. The note also called `proto_lab.py script ufcs`
  stale (`fc` usage changed).
  **Check:** C1 cable on a good receptacle (a C-female-to-C-male adapter onto the top plug), expect UFCS 5-20 V.
- **PD Spec: programmable-output checks, second set** (user 2026-12-11). Gain, step, range, early PS_RDY, toggle,
  backlash, entry and handoff checks, reset resume, the Phone preset and the two-part share link are built; toggle
  tune and the APDO 5/6/7 lines verified on the UGREEN 65W (2026-12-24).
  **Check:** a coarse-DAC charger and the /r/ page show P15/P35/P45/P65 per APDO; UGREEN 65W `--pps-full` shows toggle
  lines at 8 V and 16 V and the up/down spans; Baseus 140W entry/handoff all pass; a run with a source reset mid-pass
  resumes (log `reset at PDO`); scan both codes of a two-part link with a phone camera (needs a synthetic record past
  659 B).
- **Idle sleep in the main loop** (largest saving). Built: `wfi` after each pass, INT_N-driven FUSB302 wake
  (6cd63445). Measured 2026-12-25: asleep 83 % on Home; 2026-12-28: 0.45 W panel on, 0.31 dim, 0.23 off at 120 MHz.
  **Check:** CUKTECH and Apple charger runs pass as before with Request latency in the Black Box still about 2 ms
  after the caps; USB screenshots and `k2_remote` keep working.
- **A failing PD Spec check adds its weight by the share of its fails** (2026-12-28 user; d3c358ff, published scores
  df77abd6, mixsoak bands 4efa3d51; host tests and ARM build only). x1 under 4 % of the check's measurements, x5 up to
  33 %, x10 from there, x1 under 20 measurements (PD_SPEC_CHECK.md "Score").
  **Check:** run PD Spec on a charger with a failing check: the score on Results and the Lists row equals the sum of
  weight x1, x5 or x10 over the red checks (OK on a check shows its fail count); k2_remote --json pd-spec status and the
  shared QR page show the same score; if both K2s are free, one full run each on the Anker Nano Neo 65W, same port:
  scores close (recorded runs read 36 and 35).
- **Lenovo 135W cable identity; a saved cable on the port in one step** Built (840c4b11, 7b1b1258): built-in id 8
  lenovo-135w (17EF:A4AA, cable VDO 0x00084040), pd attach --cable saved:N. Partly verified 2026-12-28,
  1.4.3-545-9e49a2ab, 48 V K2, C135, no load: steps 1 to 3 pass, 20 V 6.75 A held with the built-in and a saved clone.
  **Check:** C135 in the top plug, K2 powered from the PC, no load: charger test with the cable (ct_start.py --cable
  builtin:lenovo-135w): the PD 20 V row asks 6.75 A in one step and passes; cards list shows class Lenovo, and a run
  with another cable right after does not warn "List differs from last". Warning: 6.75 A is above the K2's 6 A
  continuous rating (10 A peaks) and the firmware does not warn.
- **Lenovo 140W, 150W and 170W built-in cable identities** Built (a1be5c73, db6825ad, merged aec71f10, fb531b42): ids 9
  lenovo-140w, 10 lenovo-150w, 11 lenovo-170w, passive 50 V 5 A EPR e-markers, Discover SVIDs NAK assumed. The C135 step
  was verified 2026-12-28, 1.4.3-554-08e30314.
  **Check:** with the brick itself (C140, 150 W 3-port, C170 on 200-240 V): pd attach --cable with its identity, then
  cable_asked true and whether 20 V 7 A (C170: 8.5 A) and the EPR levels are listed. 7 A and 8.5 A are above the K2's 6
  A continuous rating (10 A peaks, docs/hardware/K2.md).
- **Firmware size: the growth of 2026-12-23 back** (k2/size-1224; image 793408 -> 787744 B). Seen 2026-12-24,
  1.4.3-357-218dde4a, 48 V K2, UGREEN 65W: 13 pages in 4 rotations, rail names, toasts, second starts of a Light run, PD
  Spec family, PD Diag and a card, UFCS, Deep, QC.
  **Check:** the Running screens (screenshots were refused there) and the Apple readout after a detach.
- **Web "Data link" section and unanswered Discover Modes** (2026-12-22, b1a9d869, a35f146e). Web section seen
  2026-12-23, 1.4.3-181-656b0bbb and -214, 48 V K2, Thunderbolt 3 dock: matches usblink and identity.
  **Check:** a partner that lists 0x8087 and does not answer (the NAK, busy and no reply outcomes are host-tested only;
  the dock on hand answers both modes).
- **Ripple scope rework** (2026-12-22, k2/ripple-scope, 14fad2fc, 9b73416d). Seen on hardware 2026-12-22 to 24, 48 V K2:
  floor, 5 V burst capture, web card, and 9, 15, 20 V on the UGREEN 65W (23-52 mVpp at PA1, 1.4.3-419).
  **Check:** run ripple-cal (procedure T31 in docs/dev/HW_TEST_PROCEDURES.md, on the TOPADRE 65W at 20 V unloaded).
  Known limit: ripple slower than about 120 Hz has no trigger and no frequency.
- **USB Vendor IDs `0x0B6A` & `0x2F16` (`f0f9eceb`, cherry-picked from `5ed2db0c`)** (2026-12-14, host tests only).
  Added 0x0B6A (Maxim, chip, weak) and 0x2F16 (Kejinming, shared, weak; emitted by NOVOO chargers) to the vendor tables.
  **Check:** a NOVOO charger or a Maxim-VID device: the VID lookup shows Kejinming / Maxim (unless the charger's own
  manufacturer string overrides).
- **One grid rule for every deep sweep: "PPS+S" / "AVS+S" / "SCP+S" labels** (user 2026-12-08; k2/ct-grid-consistency
  d8572c1a, b95c9dac, d6a15dfc). "SCP+S" seen 2026-12-23, 1.4.3-254-27daa7c1, UGREEN 65W.
  **Check:** a Deep run on the FH22 (the charger test no longer runs PPS/AVS sweeps, so judge the layout with what it
  runs): PD 5-20V, then EPR 28V on its own line, one PPS line and one AVS line, no Sweep row; the web dashboard at
  desktop width matches the K2 line for line with UFCS on one line.
- **SCP deep sweep** (user 2026-12-08; k2/scp-sweep 7bbe6789..bac179d4, eb0b6146, 5d30fd54). Observed 2026-12-08 on FH22
  USB-A (1.4.2-181-6debcb6c): 26 pass, sweep pass with 76 points; seen 2026-12-23 on a UGREEN 65W (69 points).
  **Check:** a later note still asks for the FH22 again: USB-A Deep run: SCP row with the listed span, floor points "set
  not taken", 5 V after; Results label "SCP S" without the stray "S", summary "sweep 4.5-12V"; web "SCP sweep error" and
  "Set not taken".
- **Class A QC3B row reads one "Class A" word** (2026-12-08; k2/qc3b-scp a1e62088). "Class A" dim seen on K2 and web
  2026-12-23 on a card other than the FH22's.
  **Check:** the FH22 card: the step page reads "Not offered" (dim, no strike) and the skip count leaves those out (the
  fixture reads 8 skip + 5 not offered).
- **PDO list kept for a charger with no stable id** (2026-12-08; k2/sidecar-list 6728cad9, 8853d820, 5c2183ee). Seen
  2026-12-23, 1.4.3-254-27daa7c1: the Baseus 140W list shows in cards list and export, now under a stable id from the
  list hash.
  **Check:** the sid 0 path on a charger with no stable id: re-run it (Light is enough), k2_remote --json cards list
  shows the list with sid 0, export it.
- **Unified fast rounding API (`k2::round`) & Link 50W vs Charger tab 49W fix** (2026-12-02, k2/integ 006ecd2e; full
  gate passed). All watt/volt/amp rounding goes through include/k2/core/round.hpp (half away from zero).
  **Check:** a 49.5 W charger (e.g. 11 V x 4.5 A PPS with no SCEDB): the Link Overview Charger slice and the Charger tab
  hero both show 50W.
- **PD 3.2/3.3 caps rules, sink RMDO, and Connection page badge alignment** Built 2026-12-02 (`k2/integ`). Seen
  2026-12-23 (1.4.3-292, 48 V K2, Anker Nano Neo 65W): PD Spec read revision 3.2 and the Link Charger chip reads PD3.0
  after a plain attach, by design (no Get_Revision on the auto read). **Check:** PD Spec on an SPR AVS source of 27 W
  or less: the R3.3 throttled 15 V SPR AVS case (no 20 V fixed) does not false-fail `max V want 20V`.
- **Identify: Get_Sink_Cap_Extended + dual-role mark** Built 2026-11-30 (`k2/drp-identify`). Seen 2026-11-30
  (f2bea4f1): the Baseus bank answered SKEDB (SPR min 5 op 100 max 100), dual_role [cc-toggle, sink-pdo], Sink tab
  Role/PDP rows; 2026-12-02: the twin Re-learn note "Best inline: K2 on a charger". **Check:** learn a dual-role
  device alone and see the toast `Saved. Best: learn inline`; a wall charger stays `dual_role: false` in `k2_remote
  identify-device --json`.
- **FUSB302 extras: VCONN alarms, error IRQs, faster bus** Built 2026-11-28 (0db2122e, 3f2a2110, plus one retry of an
  address NAK, `k2/i2c-nak-retry`). Seen 2026-12-23: no "I2C fast timing failed", heartbeat bus=fast nack=0 stretch=0.
  **Check:** 100 re-reads on the UGREEN or Anker IQ4; after a long PD run `nacks` above `nack_fail` (heartbeat
  `nackfail=`) shows saved operations.
- **PD Spec engine, rules and result format for 1.4.0** Built (`k2/pdspec-rules`: ce70df5f, b62ae39d, dfe6abd8,
  ebf5dcb1, b59ddd7d): 48 checks, PSC3 blob, cable input, family mask, K2 data frame share. Seen 2026-12-23 (UGREEN
  65W): the run completes and Long OK opens a share whose QR decodes (555 B URL). **Check:** `k2_remote pd-spec start
  --confirm --cable 3a` fails an offer over 3 A; needs a charger that offers over 3 A without a 5 A cable (the UGREEN
  does not).
- **PD spec: caps power rules** Built (`k2/pdo-order`, 00bcc98d + cfa1230e): `pdp_fixed`, `pdp_avs`, `pdp_pps`,
  `pdp_epr`. Seen 2026-12-23 (UGREEN 65W, PDP 65 W): fixed pass, AVS pass, PPS FAIL "needs 3.25A" at PDO 6, EPR skip.
  **Check:** the Anker IQ3 (PPS "15V Prog barred" PDO 5 by host reading; Note when the source says R3.1), a card and
  journal saved by 1.3.0-336 still open, and the detail Limit names the PDP basis ("PDP 100W, ext" / "PDOs").
- **PD spec: USB PD R3.3 caps rules** Built (`k2/pd-r33`, c4e2bfc4 + b7d8c068 + b9d647ae). Seen 2026-12-23 (Anker Nano
  Neo 65W, R3.2): PPS per PDP fails "15V Prog barred", note "PPS without AVS: allowed before PD R3.3". **Check:** a PD
  Spec run on a PPS-only charger that reports R3.3 (none on the bench): "PPS PDP" reads "no SPR AVS" (fail) if it
  re-sent caps after the K2's SKEDB, else "no AVS yet".
- **PD spec engine: no Overvoltage stop on a slow PPS fall; ResultGrid keeps Noted** Built (`k2/spec-ov-verdict`,
  90f60b37, 468d21f8). Seen 2026-12-23: full PD Spec runs on Baseus 140W, UGREEN 65W and Anker 65W with no Overvoltage
  stop, "note" cells shown, but none of them falls slowly enough to prove the fix. **Check:** a no-load run on a
  charger whose PPS output falls slowly when unloaded passes without an Overvoltage stop.
- **Charger tab: PDP as hero, offer groups** Built 2026-11-23 (`k2/charger-offers`; hero is the top mode since
  0509997a). Seen 2026-12-23 (Anker Nano Neo 65W): rows fit, hero 60W with `PDP=65W` in four rotations. **Check:** a
  bank (SPR + PPS), a 140 W EPR charger (EPR + AVS rows), a PD 2.0 charger and a non-PD charger in rot 0 and 1: the
  hero is the top mode, no row cut.
- **Apple Discover Identity, 43-entry PID table** Built (`pd_vdm`), not verified. **Check:** Discover Identity against
  an Apple partner names the product from the table.
- **Apple charger readout, lab-only `apple-read` op** Fixed in a2ac534 (host tests red first in e37bc33): armed SVID
  0x05AC mode, directory and string reads; off by default. **Check:** `k2_remote apple-read` and `--json state
  source.apple` with an Apple charger: maker/product/fw/hw/0x90/serial on the Source tab; refused inline, without
  contract or not partner.
- **Link summary: USB speed, Thunderbolt and DisplayPort** Done (`usblink`): `USB`, `TBT`, `TB max`, `DP` rows, web
  "Data link". Verified with a Thunderbolt 3 dock 2026-12-22 (K2 and shell). **Check:** USB4 and USB 2.0 partners, and
  the web row in a browser.
- **UFCS 7-DO handshake and frames** Verified on a Baseus FH22 (2026-11-07): handshake, Ping, Get_Output_Capabilities,
  Request/Accept, Power_Ready, keep-alive, 5/9/11 V; a 20 V 3 A contract on a CUKTECH 10. **Check:** a source that
  sends Refuse, NCK or its own Ping (none seen yet).

## Phone or inline sink

- **Home and Link name the offer in use** (user decision 2026-12-31; replaces the charger's best offer on Home of 2026-12-05).
  A OnePlus 15 inline behind a Baseus 140W held PPS from the 5-11 V 5 A offer (9.90 V 5 A) while most screens said 21 V and 105 W. Built
  (7c60090b, 6d9c8022), **not verified on hardware** (host tests, renders and ARM build only): the V maximum on Home and Trends, the
  `PD CHG/SNK` box (a long range on two lines), a mark on the Link and Link > Charger rows, the Link > Sink line and its `Pwr` row. The
  Charger headline stays the best offer.
  **Check:** that phone and charger: Home reads `11V` in the V cell and `5-11V 5A` over `9.90V 5A`; Link > Charger reads 105W with the bar
  beside `5-11V 5A`; Link > Sink reads `Asks 50W of 55W` and `Pwr 50W`; Trends reads `/11V`. A sink on fixed 9 V: a line under the 9 of its row, `Asks 27W` when it asks 3 A, and `/9V` on Trends.
  A PPS 3.3-21V 3.25A contract: the box reads `3.3-21V` over `3.25A`, then the sink's line. The K2's own contract: a bar on its Link row.
  Unplugged: Home's LAST keeps the box, the Charger page has no mark.

- **A new sink wore the verdict of a deleted one** Fixed on k2/review-1224 (`test_ui_twin`): a save that changed the
  twin, an import and a delete clear that number's verdict. Host tests only. **Check:** prove a sink, Delete twin,
  learn another device: no check on it.
- **Sink sheet says "Ready, EPR" on an SPR contract** (2026-11-25). `Contract::epr` now tracks `EPR_Request` against
  SPR `Request`, and the sink rows gate the EPR flag on it (e96dc4b4, host-tested).
  **Check:** charger with no EPR offers, K2 inline, laptop on 20 V 3.35 A: the sink sheet must not say "Ready, EPR".
- **Lines D+/D- row showed the PD summary** (2026-11-23). The row now shows the D+/D- pair classification with PD left
  out (5f6c7436). Seen correct with a 5 V 3 A dock 2026-12-23.
  **Check:** with an inline phone on PD, as found: the Lines D+/D- row never shows the PD summary.
- **The charger test cannot start on a USB-A port that cuts its output with no load** (2026-11-11, CUKTECH 120W
  USB-A). The quiet window now pauses through cuts (dee4041c) and since 2026-11-15 only a load, a sink Request or a
  foreign contract latch inline (user decision). Start with nothing behind passed on 1.0.0-594.
  **Check:** phone behind the K2 on the CUKTECH USB-A port with a C-to-A cable: START refuses, `latched by load` or
  `sink request`. Also confirm that with nothing behind, `ct_start.py --units qc2,qc3` still starts with no "load
  attached".
- **A refused e-marker read kept the last read's mode and acks** (2026-11-11). Fixed in 472c40f9 (host test
  `test_refused_read_clears_the_last_read`).
  **Check:** with a sink inline or Ra mode on, `k2_remote emarker --json` after a refused read shows `read_mode` none
  and 0 acks.
- **Connection page ("Who's attached") flickers on a steady link** (2026-11-10, user). Rows have fixed slots and
  volatile inputs are debounced 1 s (bd9dd91b). Link Charger tab read right on screenshots with an inline phone
  2026-12-28.
  **Check:** phone inline on a live contract, watch each tab by eye for 30 s: no body repaint flicker; a replug
  repaints once. (The `[CONN] body` log line is gone.)
- **Connection page ("Who's attached"): a no-PD gate** (2026-11-10). One "PD present" verdict per attach gates the
  tabs and Identify (bb0f93d). Verified 2026-12-24 with a PD charger (no "No PD" text).
  **Check:** Pixel to K2 to SSD: the Sink tab shows "No PD from this device" and "offers went unanswered" with power
  level and draw, no placeholder rows. Laptop to K2 to SSD: the same. PD charger alone, then with a phone inline: no
  "No PD" message.
- **An inline latch leaves the far sink on Type-C current: hand the contract back with a Hard Reset** (2026-11-10).
  The K2 now hands the contract back by itself: record removed, Rd dropped, one Hard Reset, then silent (988bc65,
  c347bb3, bbc1a2cd). Seen 2026-12-28 on 1.4.3-500 with HID power: one reset, the phone at 9 V 1.1 s later, then PPS;
  no reset on replug.
  **Check:** a charger test running when the phone is plugged: the run ends on the latch, then exactly one hand-back
  about 2 s after (none if the phone made its own Request). K2 without HID power (PLUS-boot): it comes back as a
  passive plain boot (`pin=0,0,0,0`, no marker). Some phones (OnePlus 15) may stay at 5 V and show "Replug for fast
  charge".
- **Sink Identify inline drops the phone from 9 V to 5 V** Inline Identify is refused, verified on a Pixel (6df54fa).
  Built but unseen: Identify of a phone alone on the K2 (7124847, 18be8bc) and the footer using the K2's own AVS / PPS
  / fixed contract (9106849).
  **Check:** HID-powered K2, phone alone on the bottom port, Sink tab, Identify: VID/PID shown, Black Box shows Rd
  only (never our Rp), Rd released after, VBUS at 5 V only during it; a charger alone is still refused. With the K2 as
  sink on AVS / PPS, the Home footer reads "AVS 12.6V" / "PPS 9V".
- **Inline Identify refusal answers "busy"** (2026-11-10). The inline refusal now answers `pd::Err::Inline` (29aae2f,
  host-tested).
  **Check:** phone inline: `k2_remote.py identify-device` says it is refused because inline, not "busy"; a running
  charger test still says busy.
- **Role-isolated DRP handling on Link (`Charger` vs `Sink`) & standalone `Identify` fixes** (2026-12-14, host tests
  only). No auto wake on a dual-role port, Identify keeps off the Charger view, Ask device is row 0 on a standalone Sink
  tab.
  **Check:** phone alone on the K2, open Link: Charger stays passive (Dual-role, no OTG
  reverse charging); Sink > Ask device: Link and the Sink page show Sink_Capabilities, Role: Dual-role, SVIDs, Charger
  stays clean (no LAST 7W). Then a DRP power bank, Charger > Reset & re-read: Charger shows offers, Sink shows Dual-role
  / Ask to read sink caps, and Sink > Ask device keeps both.
- **Link Settings-controlled wattage smoothing & streamlined active protocol highlight** (2026-12-14, host tests and ARM
  build). Link live power and V/A follow Settings > Smoothing (ctx_.pm, not the 128-sample average); the highlight
  layout was later replaced by section rows (2b4a0159).
  **Check:** plug an inline sink, change Settings > Smoothing (Off -> High): Act watts on Link respond at the same
  cadence as the rail's W readout; focused and unfocused Charger and Sink sections look right in portrait and landscape.
- **String packing pass** (2026-12-09, k2/size-strings; text -1352 B, host panels byte-identical). Sink library list and
  two twin details seen whole 2026-12-23, 1.4.3-292, 48 V K2.
  **Check:** the Device twins Learn and Prove footers, a charger-test Resume stage, and that a [SCRATCH] refusal line
  still names its owner.
- **Web UI `#sink` live Sink PDO loading, standalone `Reset & re-read`, and `Revision` formatting** (2026-12-02,
  k2/integ 815d62ca). The identify command returned 3 Sink PDOs from a Pixel 11 Pro; the page was not tried over live
  WebHID.
  **Check** in Chrome with a phone alone: #sink shows the held sink PDOs without pressing IDENTIFY ("N sink PDOs", PD
  levels grid), revision reads "PD X.Y vA.B", Reset & re-read identifies the device instead of rescanning a charger.
- **Web UI twin learning fixes** Built 2026-12-02: `twin learn` and inline ops in `tools/web/k2proto.js`, SAVE AS TWIN
  flows in `k2.html`; host, Node and headless tests only. **Check:** on a real K2 over WebHID/WebUSB: standalone phone
  -> `#twins` -> `SAVE AS TWIN`; inline charger -> K2 -> laptop -> `#twins` -> `SAVE AS TWIN` (confirm) and `#sink` ->
  `SAVE AS TWIN`. Phase and step progress shows and the saved twin is selected.
- **Shared report renderer, browser history, sharing** Built 2026-11-29 (f3a6a1b1 .. af61b2a5):
  `tools/web/k2report.js` for the dashboard and /r/, history in IndexedDB, share links. Seen 2026-12-23: web #history
  empty state and paste box, card reports render. **Check:** a card filed under the charger in history, the step
  curves and the sweep graphs, and a phone scan of the K2's QR.
- **Web report gaps closed** Built 2026-11-30 (74c6b5c7 .. efc3ee51): card ResultGrid and Notes in the web, PD Spec
  step curves. Seen 2026-12-23: a web card with steps draws the grid. **Check:** a phone scan of the QR (/r/ with a v2
  link with steps) and the live step curves on the PD Spec page.
- **Twin polish** Built 2026-11-26 (`k2/twin-polish`): learn method stored, dim `gets none` / `no charger`, Details
  sink PDO grid. **Check:** re-learn twin 1 by sniff inline: Details and `twin show` say `inline sniff`; with VBUS 0
  the detail shows no `--`; Details grid and scroll in 4 rotations.
- **Twin Details page + device-source state** Built 2026-11-26 (`k2/twin-details`). Seen 2026-12-23: a dual-role dock
  alone shows no charger and no prediction. **Check:** a Pixel alone (no prediction, Learn starts Identify) and a real
  charger.
- **Link > Sink "Save as twin"** Built 2026-11-26 (`k2/twinsave`). Seen 2026-12-02 (1.3.0-776-df715df6): inline
  `action twin-save --confirm` saved Twin 4 `learned: inline asked`; without `--confirm` it is refused. **Check:**
  (charger -> K2 -> laptop) the UI arm toast `Resets the link. Confirm` and re-save `Twin updated`; Back during the
  run (`Stopped. Link reset`, nothing saved); Ask device then Save as twin (no reset). The run sends a Hard Reset
  inline.
- **Inline interrogation** Built (`k2/inline-interrogate`): `pd interrogate --inline`, `twin learn inline`. Hardware
  2026-11-13: a Canon behind a PD charger answered no question and a laptop source Hard Reset within 3 ms (that now
  ends the run). **Check:** re-run both setups and read the `[IQ] ... Q <step>` lines; with a phone behind a bench
  charger, no load, K2 on HID power: (1) `pd interrogate --inline --confirm` prints asked/answered and both contracts;
  (2) `pd_trace.py dump` shows two K2 Hard Resets and the answers; (3) the phone charges again, no reboot; (4) `twin
  learn inline --confirm --name X` saves identity and sink PDOs; (5) the Learn row path ends "Twin learned". Ask
  before the Hard Reset.
- **QR share** Done: records as 1 to 4 QR codes (`K2:<tag><schema>:<base45>`), share view in all rotations, host
  decoder `tools/k2_qr.py`, golden vectors (QR_SHARE.md). **Check:** scan with a phone and measure encode time at QR
  version 10 to 12 on the device.
- **Connection page (`6 LINK`, reworked 2026-11-22) & `7 TOOLS` menu** Built (`k2/link-ui-polish`, follow-ups
  fce4c350, e873a4ef, a4331da9, fdd119a8, bdc9e463). Seen 2026-12-24 (1.4.3-419-30b05689, UGREEN 65W): LAST pill when
  detached, gone after attach, CABLE 3A chip. **Check:** the inline Hard Reset (2-press confirm, refused when
  bus-powered; ask first), an inline phone (no SELF), and the `k2/link-source-tag` follow-ups (stale slices with LAST,
  PD3.x chip).

## Load or battery

- **FC trigger and scan refused after a PD session** (2026-12-10). With only the K2's own PD session on the line, `fc`
  trigger and scan now detach and run the handshake (f6aaf260, cfd9e412). Successful trigger and scan after `pd
  attach` seen 2026-12-23 on the UGREEN 65W and the Anker Nano Neo 65W.
  **Check:** after `pd attach`, with a load on the bottom port, `fc trigger qc2 --volts 9` and `fc scan` must refuse
  with Inline.
- **Battery efficiency recorder** (merged 2026-11-13; spec in `docs/features/BATTERY_RECORDER.md`). Built and
  host-tested, including resume, Continue and the separate-run efficiency line (932a34e7, 104bd71a, a8354d65). Some
  real runs were recorded 2026-11-24/25, with no round-trip efficiency shown.
  **Check:** charge a power bank from the bench charger (Wh in vs the Home Wh counter); same-port round trip into a
  resistive load; warm reboot mid-phase (`[BATT] boot resumed`); power cut mid-phase (`[BATT] boot continued`, totals
  within 10 s); Continue after ending by hand; `battery list` shows 84.0 % with runs 3..5; `stack_free` with the page
  open. Efficiency test: discharge (bank on input, laptop on output) then charge, export with `k2_remote.py --json
  battery read <id>` (only 3 runs are kept).
- **"K2 is hot": an amber warning from the MCU temperature sensor** (2026-12-28; 6675fd22, b8592a17, 747584fb,
  ac77145a). Verified with an injected reading 2026-12-28, 1.4.3-595-22d3dfb3, 48 V K2: 80 C sets it after 4.0 s, 72 C
  keeps it, 60 C clears it. On at 75 C, off below 70 C, 5 readings one second apart; both figures are provisional
  (docs/hardware/K2.md). It only warns, nothing changes on the wire.
  2026-12-31, 1.4.3-849, 48 V K2, 7.1 A for 4.5 minutes (10 A at the start): 41 C to 64 C, still rising by about 2 C a minute.
  **Check:** a load at 5 to 6 A for 20 to 30 min to set the final limit. A really hot K2 has not been seen.
- **A K2 with a dual-role laptop behind it fights the laptop when it is plugged into a charger** (seen 2026-12-30, 48 V K2, 1.4.3-810, ThinkPad 17EF:A5B2 moved from a
  UGREEN 65W to an Anker A120M: 7 Hard Resets and 5 unanswered Requests of ours in 8.9 s). Fixed in 8dc8bc5a: the laptop's GoodCRC to the charger's offer (sink role,
  the offer's MessageID) takes the Rd and Auto-CRC off before our Request leaves. The fight itself was not run again: postponed by the user 2026-12-31, it means
  moving the laptop and its dock. A lone K2 is fine on the Baseus 140W (2026-12-31, 1.4.3-854): 3 attaches and 3 Link resets, a contract each time, no
  `Sink downstream`; Deep 39 pass, 0 fail, same rows as 1.4.3-842.
  **Check:** laptop on the bottom port of a K2 on any PD charger, then the K2 moved to the A120M with the laptop's cable left in: `Sink downstream (inline=0 far sink=2)`
  after the first offer, no Request of ours, no Hard Reset, 20 V for the laptop. The K2 alone, `pd attach` and Reset link three times each, on the OnePlus 120W,
  the NOVOO 100W with an e-marked cable and a Thunderbolt 3 dock: a contract each time, no `Sink downstream`.
- **Inline on a USB-A port under SuperVOOC: the last two looks** (48760d01; the rest verified 2026-12-31, see ROADMAP_DONE). **Check:** a PD charger with a phone
  inline: a Hard Reset still reads "from the source" and is a FAIL in Diag. A nearly full phone on an A-to-C cable: one that draws under 50 mA for 0.5 s with CC1
  under 0.8 V may still read as gone.
- **"Over 10A": the amber line above 10 A for 5 s** (7deee29f). Not seen: the OnePlus 15 stays above 10 A for about 3 s. **Check:** only if such a load comes up by
  itself, do not hold one for the test. "Over 6A" is verified (ROADMAP_DONE).
- **Firmware size: 10.5 KB back by structure** (k2/size-1223, 435d6991..ddf640c2; image 791788 -> 781296 B). Seen
  2026-12-23, 1.4.3-214-2c32dc0e, 48 V K2: pages in 4 rotations, saved twins export identical after 3 reboots, card QR
  decodes; perf-check deltas accepted and baseline re-taken.
  **Check:** a new saved twin and a new battery run survive a reboot.
- **Power guard: bench supply, fuse, charge limit** (2026-12-22, k2/power-guard b11ef989, 61f507ee, a37fec4d, b1447caf,
  03924b49, 81eebec7, 86f7e037; fixes f5b20184, 395f5703). Verified 2026-12-22 to 28 up to 1.4.3-500: PPS/AVS setpoints,
  fuses, limits, lease, reboot, bank behind the K2, the three Tools pages, web card.
  **Check:** the supply under a plain load at 5 A; a load above 50 mA no longer ends the supply (81eebec7); slow
  over-current rule; retry at the held level (b1447caf); energy and charge totals against a meter; tail rule; CC by the
  PPS limit and by the walk-down; a far sink's Request ends the supply as "another-sink" (86f7e037).
- **UI wording and state colours** (2026-12-22, 2509b7e5, k2/ui-rework). Seen on the 36 V K2: DELETE? and SEND? arming,
  headings (1.4.2-1305-30580717); grey dash "no reply" after a Trigger scan (2026-12-23, 1.4.3-254-27daa7c1).
  **Check:** Tools with a load attached; draw more than the contract and see "Act" in the caution chip on Link.
- **One Trigger tool: PD offers and FC modes in one list** (2026-12-05, k2/ui-trigger 9b253950, d073d1cc). Verified
  2026-12-24, 1.4.3-419-30b05689, 48 V K2, UGREEN 65W: PD row and release, Find modes 5 of 7, QC3 9.00 V holding, Back
  releases.
  **Check:** Trigger with a load on the other port.
- **Link page without input signatures (size lever 1 pilot)** (2026-12-04, k2/ui-cells 94b83b49, 95ba711b; host renders
  identical). The Link page now builds its cells every 10 Hz tick.
  **Check:** Link Overview, Charger, Cable and Device places with a PD charger under traffic (a sweep or renegotiation
  storm) and a no-PD charger with a load: no flicker, values update, heartbeat stack_free holds, and the Link main-loop
  pass time ([UI] timings) does not show the extra build.
- **Home 2c and the OK + BACK reboot chord** Built 2026-11-12. Seen 2026-11-12 (Anker IQ4) and 2026-12-23: idle, live,
  LAST, hero cycle and reboot persistence, box 3 rotation, 4 rotations, DROP + SAG on 5/9 V steps. **Check:** PEAK /
  DROP under a live load, the card timing, and the OK + BACK chord (not allowed in the last run; `k2_remote press`
  holds one key, so do it by hand).

## Cables, splitter or wiring

- **Full cable identity read, kept with the saved cable** Built: the read (`k2/cable-full-id`: c443b46f, c3496a89,
  4b2fcfb6, b8b9ea95) and its saving (`k2/cable-record`: 3ad57f11, 82fe4172, a27367af, a5ed9815, 4eb8b538, 08bd156c,
  1a3ec6b0; the user's decision 2026-12-29: kept as clone answers). Host tests with a fake FUSB302 only. **Check:**
  (1) A Thunderbolt 3 or USB4 cable in the bottom port, no charger: `k2_remote.py action emarker`, then `emarker` shows
  its SVIDs and modes; an active cable also shows SOP''. (2) `emarker save`, then `emarker export <id>`: `quirks` and
  `full_read` hold the same SVIDs and mode words; Long OK on the Cable tab, scanned: the page lists them as response
  rows. A cable saved by an earlier build, read and saved again: "Cable updated" (`updated <name> ... with the full
  read`), same number and name. (3) A passive cable without SVIDs: `emarker export <id>` has no `quirks`, saved as
  before. (4) More than eight answers (an active cable with several SVIDs): "Saved. Answers cut: N". (5) With the Baseus
  140W, K2 in its top plug: `pd attach --cable <id>` of the Thunderbolt entry: `[SURVEY] auto read` runs and 28 V is
  listed; `emarker unmatched` has no Discover SVIDs or Modes request (the CHARGER_QUIRKS row on the cable question).
  With a USB4 host on the spoof: it lists the cable's Thunderbolt mode (no such host tried). (6) The attach sniff now
  also drops the last full read (CHARGER_QUIRKS, the source's cable read row): NOVOO 100W with an e-marked cable,
  `pd attach` and Link Reset & re-read x3, an `[EMARK]` line each time and the contract back.
- **Charger test Review: the "PPS 21V on a 20V cable" pill lies over the Tests row** Fixed on k2/fcdark-1224: the top
  pill is 18 rows high and a portrait pass that removes it repaints only its rows. Host tests only. Since 2026-12-31 the pill
  is at the bottom while START has the cursor. **Check:** Review with a 5 A 20V cable and a charger with PPS 21V, 0 and 90 degrees: with
  "Last result" focused only the pill in the first row while it is up, "Tests" whole after it; arm START and wait 3 s: `debug lcd` paint_px goes up by about 10,000 when the pill goes.
- **One 0 mV sample in "Return to 5V" ended the run "source lost"** Fixed in 08492f7b: VBUS has to stay dark 50 ms;
  the injected glitches are verified 2026-12-23 (1.4.3-282, Baseus 140W, 25 pass 0 fail). **Check:** a real unplug
  during "Return to 5V" still ends the run.
- **The PD Spec cable log line printed millivolts as volts ("50000 V")** Fixed in 48fbd4da (`test_ui_pdspec_session`).
  Not verified on hardware. **Check:** a PD Spec run with an e-marked cable logs "... mA ... mV".
- **A port cable stayed armed after its charger left and then blinded the K2** Fixed in 2d83f3e8
  (`test_fusb302_scan`): a port with no VBUS and no Rp for 30 s, or an Ra-level line showing a source for 2 s, drops
  the port cable. Host tests only. **Check:** `pd attach --cable epr-50v` on a charger, unplug it, wait 35 s: the log
  has `dropped: port empty` and `pd status` shows no cable; then a source through a one-wire cable attaches without
  `stop`.
- **A held 5 V contract keeps the lower current after the source raises its offer again** Fixed in b60ed9ad
  (`test_pd_sink`): the K2's own 5 V hold asks its wish again on a new list. Host tests only. **Check:** a source that
  lowers its 5 V current and raises it again while the K2 holds 5 V (a splitter with a second device, seen with an
  Anker 2-way splitter on an IQ4): `pd status` follows the offer both ways.
- **Device twin live proof ended every twin "link reset" on a charger that lists SVID 0x2717, and the prediction
  blamed the cable for a missing AVS level** Fixed in 02690b53, c2ea015c, 17ba5d4f and 0e7f3113; proofs and
  predictions verified 2026-12-23 on the Anker Nano Neo 65W (1.4.3-292). **Check:** the twin page's "asked 30W" and
  "proved 30W" lines; with the 5 A EPR cable on the bottom receptacle, predictions before and after `twin run 4 6 5`
  are identical (EPR 28 V full, PPS 33 W by this charger, EPR AVS), one EPR_Get_Source_Cap after the last attach and
  `[TWIN] live end done` after the list; then the same on the Anker A120M (an AVS twin predicts from the list without
  the chain). Rerun for CHARGER_QUIRKS `chain-reannounce-after-reattach`: the chain still runs outside a proof
  (charger test START on a Xiaomi charger).
- **Cable read stalls the main loop ~684 ms** (2026-12-10). The cable read, CC cycle, pull-down probe and card save
  now run in steps (d97c4253 to 184dc3af, 8d4452d5, e55c87a1, 8a9cecd9, b13f6b18). Seen on hardware: aacd3320 on
  2026-12-10 (UGREEN 65W, cable-read loop max 27 ms, card save worst 121-297 ms) and 1.4.3-214-2c32dc0e on 2026-12-23
  (dock e-marked cable, loop_max 3 ms). Left blocking by decision: the START read of PD Spec and the charger test,
  `emarker learn`, the Link retry's found session (10-150 ms), the pinned CC cycle.
  **Check:** mixsoak cable-read with a chipless cable alone: no `debug loop` pass over 20 ms from the read. Link
  overview with a bare cable read shown: no 410 ms pass every 3 s. ct-light/ct-medium with 64 cards stored:
  `reportcard` worst one pack write (about 120-170 ms), never two; `bbpersist` worst about 70 ms.
- **Phantom CC2 attach with nothing plugged** (2026-12-08). A Rd-less comparator hit is now re-measured with our Rd
  for 5 ms, and a floating line reads as not attached (34c2ac0d, cb5fc81b, bdaea0bd). Seen: nothing plugged gives
  `active_cc 0` (2026-12-08); lone Baseus 140W and a lone dock attach normally (2026-12-23).
  **Check:** a charger plus sink inline with VBUS dark, and the Anker splitter (found under the run's Rd with no
  seek); no phantom CC2 attach.
- **A mid-run re-announce that drops one offer skips every remaining PD row** (2026-11-09). Every mid-run re-announce
  is now settled 1.5 s and re-planned row by row; only voltages no longer offered are "withdrawn by source", and
  revived offers run again (f6884c6, f63637d, c6d45c9). Name of the pattern: `budget-reannounce-mid-run`.
  **Check:** Anker 2-way splitter behind the Baseus 140W, HID-powered K2 with Rd pinned on CC2: `python3
  tools/ct_start.py --units pd --wait 540` (`k2_remote pd release` first if a PD contract is held), second device
  plugged at "Running" and unplugged later. Expect 5/9/15 V pass, withdrawn levels "withdrawn by source", no row ends
  `CapsChanged`, the card shows "rebalanced".
- **A source holding the wrong voltage on the 5 V contract fails the unit as "no reattach"** (2026-11-09). Now
  reported as a wrong voltage on the 5 V contract (77b8fe8), and the START preflight logs `VBUS %d.%d V on a 5 V
  contract (shared bus)` (f074898). Pattern `shared-bus-split`. The live WrongVoltage row is unreachable from START,
  only the replay test covers it.
  **Check:** Anker 2-way splitter behind the Baseus 140W top port, OnePlus on PPS on the other output before START:
  the refusal names the voltage in the log, on screen and in `ct_start.py`, and the card records it; OnePlus
  unplugged: the unit runs.
- **The splitter's sleeping port still needs the Rd pin outside a charger-test START** Opt-in Settings > Wake sleeping
  port woke the port on hardware (f0d79fb, c3f46d1, 14f9d24). START's 5 s VBUS wait and the "Source asleep" idle hint
  followed (53da186, host-tested).
  **Check:** with the splitter port asleep and Wake sleeping port off: the Source tab and bar say "Source asleep:
  START or Refresh wakes it"; `ct_start.py` START waits for VBUS and runs, or names "source looks asleep". Also see
  that the boot scan no longer latches the CC2 bias net first (wake about 3 s late).
- **Charger test: "Cable OFF" says nothing about what it does** (2026-11-10, user). Its list, now behind Review's Spoof row, has
  first row "Off (real cable)", and the Refuse stage says why, with `Start anyway` and `Start, skip spoof` (2030c3b).
  **Check:** screenshots of that list, Review and the Refuse stage (real cable between charger and K2); "Start, skip
  spoof" leaves the stored pick unchanged.
- **Crossed CC through the K2: tell the user to flip a cable** (2026-11-10). A passive detector shows "CROSSED: flip
  one" when VBUS is dark (7d1ae17). Not reproduced that afternoon, so the cause is unproven.
  **Check:** Anker to K2 to Pixel, both orientations of each cable (4 combos): crossed ones show the message within 2
  s, working ones never. A DRP phone alone through an e-marked cable must not read crossed.
- **The sink re-requests a held contract by position on a re-announce** (2026-11-09). The sink now looks the held
  level up by voltage or range and falls back to PDO 1 (1d45a76, host tests).
  **Check:** the splitter re-plan run (entry "A mid-run re-announce that drops one offer"): the black box shows no
  unrequested level.
- **Passive pick on the wrong CC line** (2026-11-09, Anker 2-way splitter behind a Baseus 140W). The Rd now moves to
  the other line when a passive pick gets no Rp (d615f3e). Seen: the seek works with no source and the splitter
  re-read got 4 PDOs; the exact case was not caught.
  **Check:** HID-powered K2, plain boot, splitter on the bottom port with the source on CC1: `k2_remote pd-reread`
  logs `attach CC2`, then `[FUSB302] Rd seek: ... Rd moves to CC1` within ~200 ms, then Source_Capabilities and no
  detach. A charger on the top plug and an inline phone show no `Rd seek` line.
- **Two-K2 multi-port harness** (user 2026-12-17). `tools/k2_rig.py`, `pd detach`, `pd attach --cable`, the `rig.html`
  view and `balance --epr` are verified on two K2s 2026-12-22. `tools/web/k2multi.html` with Find the power split,
  three-unit watch and balance, and the charger diagram are built (3418c31c, 92ef64bd to 441c0a53, 5a025872, b3a4623c,
  2edcad1a).
  **Check:** (1) k2multi on real K2s: second version, cable per port, three ports, Stop while a port holds 28 V, a K2
  lost half way (both read 5 V), T30. (2) Three K2s: `balance --repeats 1 --races 2` covers all, no gap rows. (3)
  `balance` diagram and split rule against a hand repeat with `k2_remote.py`; `--epr` on a charger without EPR reports
  no EPR. (4) `pd detach` in EPR and its refusals (inline, charger test, powered from that port only). (5) `pd attach
  --cable` through a C-to-C cable, with a spoof armed, with `stop` and reboot.
- **HID-cable loop: the loop probe** (user 2026-11-11). Tools > Loop probe, `k2_remote.py loop-probe` (0x57) and the
  LOOP share type are built and host-tested; `docs/features/LOOP_PROBE.md` has steps, readings and limits.
  **Check:** run the hardware test plan in `docs/features/LOOP_PROBE.md`: K2 on a charger, a cable from its PD-bus
  port back into its own HID port, at 5 V.
- **A cable's Ra level beside an open Rp is no longer taken for the CC wire** (2026-12-22, 4d509c06, host-tested).
  **Check:** an e-marked cable with Ra on the other CC line under a 3 A Rp: the K2 attaches on the Rp line and logs no
  "CC override" naming the Ra line; rerun the charger setups that made the ADC cross-check necessary (93db6035: a source
  whose comparator levels tie between an open and a live line). Note: a default-USB Rp seen through a downstream sink
  (about 0.42 V) is no longer named by the cross-check.
- **PID 0 chargers keyed by their list; `cards merge`** (2026-12-13, k2/card-merge 59afe622). Mount grouping and rename
  verified 2026-12-13, 1.4.2-870-14926d66; 2026-12-23 the list showed one row per list with one id.
  **Check:** a Light run through the plain and the 5 A cable each joins its own list (no new card); k2_remote cards
  merge <src> <dst> --confirm puts the other lists into one charger, a same or unknown card and more than 3 lists are
  refused. The expected list layout (one row per charger) may no longer match what the K2 shows.
- **Cable tab hints: one true action per state** (user 2026-12-08; k2/emk-copy; host tests).
  **Check:** Baseus 140W with an e-marked cable, charger dark (K2 passive): the Cable place hint, Read e-marker reads
  it; cable alone in the worn port, BACK during the retry: "Wiggle, or use a charger"; inline listen with no replug: the
  "Replug charger to read" toast.
- **E-marker UI fail clear/toast timing & Orientation-A `Rp/Rd` BMC bias** (2026-12-06, k2/integ). Partly verified
  2026-12-24, 1.4.3-419-30b05689, 48 V K2: the "Failed to read" toast. An orientation 2 cable with no Ra gave "no chip
  found".
  **Check:** an Orientation A cable (Ra on CC2): Read e-marker reads it; after a failed read the stale cable data is
  gone from the Cable page and the toast stays for the full 2 s.
- **Compat: Source + Cable + Sink prediction; Link libraries renamed "Library"** Built 2026-12-02
  (`2d94bce8`..`32f9418e`). Seen 2026-12-23 (1.4.3-214-2c32dc0e, 48 V K2, 5 V 3 A dock): Compat from Tools, pre-filled
  source, auto Result, twin picker, portrait and landscape. **Check:** entry from the Charger, Cable and Sink
  libraries in Tools and from a saved cable (none was saved). Expected: Compat opens with that item filled in and shows the
  verdict once all three are.
- **Every-page UI pass** Built 2026-11-30 (cdcaaef9..37ed464c): Detail pages became toasts, raw ids removed, plain
  headings. Seen 2026-12-02 (1.3.0-776-df715df6): vendor card titles, NOTES, the step toast, Sweep resolution, Home
  role word; 2026-12-23: no hex ids on Cable, PD Spec groups. **Check:** the remaining toasts (b), saved cable detail
  (e) and the armed spoof row with its amber ARMED pill (f).
- **Link overview slices: facts only** Built 2026-11-25 (aac7fbff, 8d71ad4a): slices keep only facts the head and
  chips lack. **Check:** nothing attached reads CHARGER No charger / CABLE Not read VCONN OK, No VBUS / SINK None; a
  chipless cable alone reads 60W PLAIN, 20V 3A; charger + read cable + phone keep their offers, VID/speed and request
  lines; four rotations, no cut text.
- **Bare-cable unplug check on the Link pages** Built 2026-11-25 (`k2/cable-presence`, 7413ff50, af14c45f): a 3 s
  pull-down probe (`fusb302::presence_probe`). **Check:** bare cable, B orientation, read, stay on Link: unplug reads
  LAST within ~6 s; A orientation the same with no VCONN pulse; dimmed: no pulse; 20+ pulses with the cable in leave
  wait/cross and the Charger slice unchanged; a dark phone on the far end gets no pulses; PLUS held during a pulse.
- **E-marker scan re-asks the first variant after a fallback answer** Built 2026-11-25 (7e5d7ca7): row 0 is re-asked
  up to 2x when a fallback row answered. **Check:** scan the flaky 240 W USB4 cable repeatedly: it shows 5A 50V EPR
  USB4 80G (a miss of all three still downgrades); a Baseus 100 W C-to-C still reads (two extra windows, ~160 ms).
- **Cable slice LAST on every past read** Built 2026-11-25 (`k2/cable-last`, bd2924a4, 63005f8d). Seen 2026-12-23:
  after a detach Charger and Cable both read LAST. **Check:** a replug, and a silent cable (failed re-read) reads
  LAST.
- **Cable place grey with LAST after a failed re-read** Built 2026-11-25 (`k2/cable-place-last`, 5c48367e). **Check:**
  a bare cable read, then Read again with it unplugged or silent: "Failed to read", Cable place grey with one LAST
  pill; read again with the cable in: colours and chips back.
- **Lists stop at their ends** Built 2026-11-25 (`k2/cablewrap`, ca4e597d, 6ad1a089). Seen 2026-12-23: Ripple rows
  stop with Up/Dn dim at the ends. **Check:** Cable library with 2 or more saved cables: the ends of the list and of a
  cable's two rows.
- **QA nits of 1.2.0-419** Built 2026-11-25 (`k2/uinits2`), verified on 1.2.0-438 except one part. **Check:** Cable
  library ends stop with Up/Dn dim (needs 2 or more saved cables).
- **Cable place: Read e-marker opens the chip details** Built (`k2/cable-read-merge`). Seen 2026-12-23: no Chip
  details row; a good read lands on the sheet. **Check:** a failed read with a held cable record opens the sheet with
  "Failed to read", and the same inline.
- **The HID-cable loop probe (Tools > Loop probe)** Built and host-tested only (off in the default build). **Check:**
  run the test plan in `LOOP_PROBE.md`.
- **HID-cable loop 5 V lock** Built (`k2/loop-lock`, ARCHITECTURE "HID-cable loop guard"). **Check** at 5 V only,
  never request above 5 V while looped: (1) passive K2 with charger + loop cable logs `[LOOP] lock suspected`, shows
  "HID-cable loop: 5V lock", charger test and PD/legacy triggers refused; (2) PC on HID with USB link OFF then a
  charger: no lock; (3) charger first then PC: no lock; (4) PC + CUKTECH USB-A auto-off port cycling: never a lock;
  (5) PC on HID + charger: `state --json` shows `loop.host` true, `loop.locked` false.
- **Apple cable 6-chunk reader** Done (`pd_engine`), not verified. **Check:** read an Apple cable and see the 6 chunks
  decoded.
- **Spoof quirk table, K2E2 clones, `emarker learn`** Built (`emk_quirk`, `emk_learn`), host tests only. **Check:**
  with a real cable in the bottom port and no charger, `emarker learn` records DI / SVIDs / Modes / vendor commands;
  spoofing the clone replays them.

## Self-powered K2

- **The Link's EPR-cable read did nothing on a K2 the charger powers** Fixed in ea0b3238 (`test_rd_intent`). Host
  tests only. **Check:** UGREEN 65W with no 5 A cable, no load, K2 powered by the charger (PLUS boot, no USB host):
  Link > Charger > `Ask for 5A/EPR offers` (note `As a 5A cable. K2 reboots`): the K2 reboots once, lands on Link with
  either 20 V above 3 A and toast `EPR cable read`, or `Charger kept 3A`, and keeps its Rd (step 2 of the "Ask for
  5A/EPR offers" entry).
- **Connection -> Source -> Refresh kills a self-powered K2** (2026-11-09, user). Refresh now sends Get_Source_Cap on
  a live contract, or cycles CC with a Rescan marker so the K2 comes back with Rd (667bca2, 7f73ddf, 8cdc8c3; host
  tests). The lab shell `pd rescan` still calls `fusb302::rescan()` directly.
  **Check:** self-powered K2 on a Baseus or CUKTECH bottom port, no USB host: Link > Charger > Reset & re-read,
  twice. PD source: `[RESCAN] live contract: Get_Source_Cap` then `refreshed, no CC change`, no reboot, VBUS flat.
  Non-PD source or EPR mode: `bridged cycle: Rescan marker written`, one reboot back on Connection, Source with
  "Rescanned (rebooted)".
- **Planned re-attach counts as a resume** (2026-11-09). The planned re-attach is now counted separately, not as a
  resume (49dacbb, host test).
  **Check:** self-powered CUKTECH 6 A run (PLUS boot, built-in CUKTECH 6A identity): the card shows no resume.
- **Link > Charger: "Ask for 5A/EPR offers" and the CABLE 3A tag on a charger held at 3 A** (user 2026-12-23;
  k2/link-5a, fixes 0a60629e and on k2/twin-1224, k2/small-1224). Host-powered path and the three follow-up faults
  verified 2026-12-23/24, 48 V K2, UGREEN 65W (up to 1.4.3-357-218dde4a).
  **Check:** on a K2 the charger powers (PLUS boot, no USB host), no 5 A cable, no load: Link > Charger shows CABLE 3A,
  the action note reads "As a 5A cable. K2 reboots"; OK: the K2 reboots once, lands on Link with 20 V above 3 A and "EPR
  cable read", or "Charger kept 3A", and keeps its Rd. Also: pd attach, START on Charger test, leave mid-run: the Rd
  goes.
- **Self-powered attached e-marker `AlertBand` reboot warning** (2026-12-07; k2/emk-reboot-alert 1e456155). Host-powered
  half verified 2026-12-07, 1.4.1-16-e0d5122c.
  **Check** (VBUS-only K2, Baseus 140W with an e-marked cable): Read e-marker, the REBOOT CHARGER alert, OK, screen
  dark, hold + until the Cable page is back with the cable read; also the BACK path ("Cancelled").
- **Self-powered boot (PLUS held): the K2 still died on releasing the key with a charger on the bottom port** The
  current code routes both CC switches in every boot mode, gates every Rd carry-over on a pin mark that only a pinned
  boot writes, and resumes a charger run after a power loss; host-tested only. **Check:** procedure T24 in
  `HW_TEST_PROCEDURES.md` first (regression check), then T23; the K2 stays up after the key is released.
- **The reboot-resume of a charger run after an unplanned VBUS loss on a self-powered K2** The comeback marker of
  1e3b67b is built; on 2026-11-07 a host-powered K2 waited forever for stable 5 V. **Check:** on a self-powered K2,
  lose VBUS during a charger run and see the run resume after the reboot.

## A state not made on purpose yet

- **PD Spec: a missing PS_RDY on a setup move is a finding** Fixed in 66b1bcc8: a level Accepted with no PS_RDY fails
  `ps_rdy_time`, `pps_ps_rdy`, `avs_ps_rdy` or `eavs_ps_rdy` with "never" on moves that measure nothing too, when VBUS
  stayed up and the source came back after the K2's Hard Reset. Host tests only; not seen on a charger. **Check:** a
  source that Accepts a level and sends no PS_RDY with VBUS up: that row reads "never" at the level and `source_reset`
  stays 0. On a good charger: full PD Spec, no "never" in these rows; stop one run with Back in the PPS timeout item
  and unplug during another: neither adds one.
- **Trigger blocks the loop 460 ms after `pd detach`** Fixed in 6aa3fc7e: detached by command, a rescan does nothing;
  else the CC cycle runs in steps from the main loop. The refusal is verified (2026-12-23, 1.4.3-254-27daa7c1).
  **Check:** the stepped CC cycle: `pd detach`, `page trigger`, `debug loop` shows no pass over 20 ms; then a Refresh
  that logs `Cycling CC lines` brings the contract back. The dark Thunderbolt 3 dock presents Rd instead, so another
  source is needed.
- **`pd attach` never tries the other CC line** Fixed in 7cbfe761: no Rp on the first line within 5 s moves the Rd to
  the other line once. Host tests only. **Check:** a source where `pd attach` reads no Rp on its first line: the log
  shows the move (`[PD] pd attach: no Rp on CC2, Rd tries CC1`) and the attach on the other line. The 36 V K2 bottom
  receptacle reads CC1 near 0 V, and a port that shuts VBUS off cannot be saved by this.
- **Changes lists "PPS max 11V > 11.1V" for a charger that did not change** Fixed (`test_report_card_delta`): both
  sides allow one stored step. Two Medium runs in a row on the UGREEN 2026-12-25 (1.4.3-492) showed no Changes row,
  but whether the measured top moved was not checked. **Check:** two runs whose saved tops differ by 0.1 V give no
  Changes row.
- **A sink, device or report-card identity with VID 0 still shows zeros** Fixed in 463d292a: VID 0 or FFFF reads
  "none" (a cable's name is "Cable"); twin list verified 2026-12-24 (1.4.3-419-30b05689). **Check:** Sink tab, PD
  trigger identity and the web card with a VID 0 identity (needs a sink or charger that declares VID 0).
- **`pd attach <mv>` from an open Rd stops at 5 V and still answers ok** Fixed in 07eeaaf9 and a later change (exact
  offer asked at once, nearest after 0.5 s, `bad-choice` for 5 V only); verified from a detached port on two chargers
  2026-12-23/24. **Check:** a physical unplug inside the wait (nothing is asked later), a 5 V-only charger
  (`bad-choice`), and a charger that lists again (same-charger-relists case).
- **A Deep plan with every unit can pass the step table** Fixed in a9453430: the plan drops planned skips first, then
  Deep QC3 / UFCS sweep rows, then the newest row; the count goes to the journal, card and tools. Host test
  `test_review_counts_only_rows_that_run`. Not verified on hardware. **Check:** a Deep run with every unit on a
  worst-case offer: a `[CT] plan full` log line per dropped row, `k2_remote cards steps` `dropped`, and Review
  counting only rows that run.
- **Card share dropped the steps silently** Fixed in e207e84f, cf4fb4ca and ac8fbfed (the packer says what it left
  out); verified 2026-12-13 on card 15 (1.4.2-805-626856b2). **Check:** share a card whose link is QR version 12 or 21
  (link record over about 606 B for 21): the caption shows under the code and the code still scans.
- **Journal stage ring, 2026-12-12** Charger-test /jr writes go to 4 pre-erased raw sectors, drained at idle
  (k2/io-speed); verified 2026-12-13 (1.4.2-695-4e80e873, UGREEN 65W) for steps 1, 2 and 4. **Check:** (3) START
  within ~1 s of a finished run shows step chip "Saving last run" (remote view message too) and `[TEST] last run saved
  in N ms` (the idle drain finished before a remote START in 4 tries); (5) power cut mid-run (user's hands, ask
  first): the run resumes like after `k2_remote reboot`.
- **Pills squeezed in landscape** (2026-11-23, user). Pills now draw at native size in rotations 1 and 3 (69cb1bc8,
  ce87a3e4, d6d8f348, 48b14a4a). Chips and V/A/W badges seen whole 2026-12-23 (1.4.3-214-2c32dc0e, landscape 90/270).
  **Check:** the toast erase under low space in landscape: no lost rows or edges, nothing left behind.
- **Both Rd for 0.13 ms at SW_RES** (2026-11-09). Pinned boots use `PD_RESET` only and plain boots open `PC14`/`PC15`
  before `SW_RES` (a605db3, 2026-11-22). Warm boot verified 2026-12-24: SWITCHES0 read back 0x00.
  **Check:** a cold plain boot: `k2_remote bootinfo` notes show no `0x03`.
- **Charger test PD rows should ask the offer's max current** (user 2026-12-18). PD rows ask the offer's maximum
  clamped by the cable, with one retry at 1 A and caution "max current failed" (3d541b4f). Verified 2026-12-22 on a 5
  V 3 A dock and 2026-12-23 on the Baseus 140W up to 28 V 5 A, no load.
  **Check:** the 1 A retry: a source that rejects or resets at max current shows `<A>A failed, 1A ok`, and a row that
  fails at 1 A too keeps its own reason.
- **PD Spec: a source that cuts its output at an offered level is a `source_reset` fail that names the level** Built
  (8954608b): a contract dropped with no Hard Reset, VBUS under vSafe0V and the source back, counts as a cut; a split
  PPS/AVS window claims its bottom from 5 V until the part below runs. Verified 2026-12-28, 1.4.3-584-150982e5, 48 V K2,
  Lenovo C135: report, Results toast, eff 5.0-21.0 V, score 42.
  **Check:** unplug a charger mid-run: "source did not come back" and source_reset passes. Known limits: a source that
  latches off and never returns is not counted; an unplug and replug inside the recovery window counts as a cut.
- **Grade shapes and a dot replace the bolt marks** (user 2026-12-23; f86a30a1). Green dot (full), amber diamond
  (partial), red ring (poor) in Sink library rows; a green dot on the Trigger offer in use. Verified 2026-12-23,
  1.4.3-332-01457371, 48 V K2, UGREEN 65W: dot and ring, focused row included.
  **Check:** the amber diamond on a partially proved or predicted sink (Tools > Sink library): clean edges, also on the
  focused row.
- **Ring 9 -> 7 stops: Ripple and Lines become views** (2026-12-05, k2/ui-views 1fa6faad, b5152c58). Ring walk, views
  and Long Back seen 2026-12-23, 1.4.3-214-2c32dc0e.
  **Check:** a stored old Long Back target (Lines or Ripple, nine-page numbering) migrates at boot and lands on Numbers
  or Graph.
- **One kit text cell (size lever 1, second pilot)** (2026-12-04, k2/ui-cells2 70f06110; host renders identical). PD
  Spec Review and Scan review seen clean 2026-12-23.
  **Check:** the Waiting, Running and Resume cells on the panel. PD Stress (off by default) has no render test.
- **Small-families size pass** (2026-12-04, k2/size-families c956541b..d2ef19cf; renders identical). Seen 2026-12-23,
  1.4.3-214-2c32dc0e: log QR, charger-test view, stores load, pages open.
  **Check:** [HUNT] and [BB] log lines decode correctly.
- **Dense Log and Black Box; a late capture keeps its Source_Capabilities** (2026-12-04, k2/logbb-dense 8fae884d,
  53b4226a, 8295abdb). Log and Link pages seen 2026-12-23; the Black Box list left the K2 (web only).
  **Check:** pd_trace.py capture N --raw on a late capture in a run of repeated Source_Capabilities shows the lead Rx
  frame first.
- **Held offers survive a charger test's closing re-attach** (2026-12-04, k2/link-epr6 53ecbdee). Verified part: two
  first-after-boot Light runs read ready, PD Trigger woke the charger and took 9V.
  **Check:** a real replug within 2 s of a run end still drops the held list (host test only).
- **PD Trigger opens on held offers** (2026-12-04, k2/link-epr4 bee6ce06). Live path seen on Baseus (891); 2026-12-23
  after pd release the Trigger opened with the offers on the first frame.
  **Check:** open Tools Trigger right after a charger test run that leaves the charger dark: offers are listed and the
  charger wakes.
- **Web card decoder `REASONS` sync for `LinesOpen` (54) and `NotBbk` (55)** (2026-12-03, k2/integ 2ccd0241). 24 of 24
  real card payloads decode, incl. a LinesOpen card; cards open in the web with no "damaged" message (2026-12-23).
  **Check:** click through a saved card with reason 54 or 55 over live WebHID in Chrome.
- **Review fixes for `12eb0105..059ed164`** Built 2026-12-03 (`5de57a4e`, `4a778ba9`, `e53356d1`, `48a2b4a1`,
  `62183ec9`, `78f0131e`): NACK recovery, mW offer compare, Long Back remap, PD3.x chip, Compat on kit parts, signed
  bounds. Seen 2026-12-23 (1.4.3-214-2c32dc0e, 48 V K2): the Link chip and Compat and Twins in both orientations.
  **Check:** NACK recovery, the Long Back remap from 1.3.0 (old Battery target opens Tools, Log, K2), a saved
  cable's rows (none was saved), Last result > Delete.
- **Link live-row compat mark** Built 2026-12-01 (857b6584 and follow-ups): 5 px compat bar and tint on the live row
  (`live_compat` in ui_match). Seen 2026-12-02 (1.3.0-776-df715df6): green bar and tint legible on live PPS Charger
  and Sink rows, focused too; bar width approved by the user; stale greys with LAST. **Check:** amber (a 65W laptop on
  a 45W charger, or a Wait) and red (mismatch bit, Reject or no contract).
- **Firmware data for the rich web view** Built 2026-11-29 (84eed514). Seen 2026-11-30 (1.3.0-689 and -699): tagged
  frozen captures on PD hold steps, 0x71 polls with 0 lost, GET_PDOS PDP tail, SVOOC ceiling. **Check:** a forced fail
  of a PD hold step still saves its capture (ops 6/7, at most 4); a protocol sniff starts over a held capture.
- **Diag copy pass** Built 2026-11-28 (315f53c6): every Diag finding line reworded. Seen 2026-12-23: the Diag page
  with a neutral "VDM repeats" finding, Home word, `diagnose` healthy. **Check:** a warning finding reads right on the
  Diag page and Home.
- **PD Spec: caps by revision, one card per charger, true fail counts, "Last result"** Built (`k2/pdspec-caps`:
  1cbbdcdf 8daf7643 fcfa1b62 2a4fc9b4). Seen 2026-12-23 (1.4.3-214-2c32dc0e): after reboots the Review "Last result"
  row names "TBTDOCK 15W N4". **Check:** OK opens that card's PD SPEC section and BACK returns; delete the card (the
  row then goes if no other card has a section).
- **PD Spec: settle window and list-change stop** Built 2026-11-29 (c08dcf40, 53800923): 1 s unchanged list before
  planning, a changed list stops the run with a trailer in the blob. Seen 2026-12-23 (UGREEN 65W, 3 runs): AVS rows,
  Hard Reset and Detach items, no false "source list changed". **Check:** replug the charger to another PDO list
  mid-run on the same port: ends "source list changed" and `pd-spec result` prints both lists. Xiaomi 55 W bank: no
  stop, one `caps settle` line per window.
- **Cards screenshot speed** Built 2026-11-26 (`k2/cards-shot`): the list caches its visible rows, captures use 40
  six-row strips. Seen 2026-12-23 with 4 cards: list 0.68 s, open card 0.75 s. **Check:** screenshot of the list with
  about 27 cards.
- **No marker gap** Built 2026-11-26 (`k2/no-marker-gap`): unmarked lists start text at x8, marked ones at x28. Seen
  2026-12-23 in 4 rotations. **Check:** the Ra guard refusal list, and a marker appearing or going while scrolling.
- **Charger results card in the Results grid** Built 2026-11-26 (e6e81b60): an open card draws the charger test's
  ResultGrid. Seen 2026-12-23: card 3 in portrait with NOTES, PD SPEC and long OK share. **Check:** 4 rotations of a
  card with PPS and a failed level.
- **Storage layout 750 KB app + packed stores, twin on** Built 2026-11-26 (6fdd52b3, 40bd5864, bdb21ce1, 45deec47,
  758104d8, d62dc1bd, a0f06634). Seen 2026-12-02 and 2026-12-23: storage on, `fs check` ok after reboots, cards and
  cables kept. **Check:** `fs scrub`, the failed-step capture, and battery `/bt/live.rec` resume.
- **UI audit fixes + DECISIONS** Built 2026-11-26 (`k2/uikit`): unit spacing, one name per tool, dim words for empty
  fields, new K2 header. Seen 2026-12-23: Link overview, Home idle, K2 header, rail, Numbers and Lines in 4 rotations.
  **Check:** Home with nothing plugged, and live with a box attention dot.
- **Icons native + stable rail + 4-char titles** Built (`k2/icons-rail`). Seen 2026-12-23: Home, Tools and rail pages
  in 4 rotations, title and PC-link icon at the bezel ends, no cut text. **Check:** the "none" and "power" icons.
- **PD Spec Check** Built (`k2/pd-spec-check`, now Tools > PD Spec, `docs/features/PD_SPEC_CHECK.md`). Seen
  2026-12-23: two runs agree, no reboot, ended at 5 V, `no PPS, no AVS` note and PPS skips. **Check:** BACK mid-run on
  a long enough run, a K2 powered by the charger is refused, Results and Detail in all four rotations.
- **Fault handler with `[FAULT]` log** Built (`k2::fault`), not verified. **Check:** provoke a fault on a K2 and read
  the `[FAULT]` lines.
- **Diagnosis on screen: Tools > PD diagnosis, Home row 1 `Diag <word>`, Who's attached Source footer** Done
  (`diag_screen`, `ui_diagnosis`, `home_model`), row says not verified. **Check:** produce a warning finding and read
  it on Home, the Diagnosis page and the Source footer.
- **Charger test arms before non-5 V steps, keeps the capture of a failed step** Done (`ui_charger_test`,
  `transcap_store`; debug ring since bdb21ce1, newest 8 indexed). **Check:** a failed PD hold step keeps its capture.
- **Freeze at every PD hold start (CT, PD Spec), last capture kept until the next arm, 38 B status** Done (84eed514),
  row says not verified. Seen 2026-11-30 per the fw-data entry: tagged frozen captures on hold steps, 0x71 polls with
  0 lost. **Check:** a failed step and a sniff over a held capture.

## Eyes on the panel

- **Page switches 30 % under the 240 MHz build** Faster page painting (da604f1d and the seven perf commits after it,
  a587cfbc); times verified 2026-12-23 (1.4.3-254-27daa7c1). **Check:** the panel itself. Look at it after switches in
  every rotation, with a key held, and after dim, off and wake (a screenshot renders again, so it cannot show this).
  Key presses and bounds are in docs/research/ARCH_REWORK.md.
- **UI audit fixes + decisions** Built and walked on 1.3.0-128-30febc99 (2375b46e..30febc99, 2026-11-26). **Check:**
  not verified because no PD contract was seen after the flash: the Link chip row as dim text, and E-MARKER volts
  first (needs an e-marker cable).
- **Results keeps the down arrow lit on the last row** Fixed and seen on screenshots 2026-12-25 (1.4.3-500-d0499d46,
  UGREEN 65W). An arrow going dim or lit now repaints only its 45 px, which a screenshot cannot show. **Check:** on
  the panel: Results first row has Up grey, last row has Dn grey, on every list.
- **A chevron or an edit box lost a piece to the row's old text** Fixed on k2/review-1224 (`test_kit`): every old part
  is wiped before a new one is painted. Host tests only. **Check:** on the panel, a row with no tail and text into the
  last columns that then gets a chevron or an open value shows both whole.
- **A row's tail kept its old colours when only the unit colours changed** Fixed on k2/review-1224 (`test_kit`): the
  tail hash now includes `tail_units`. Host tests only. **Check:** on the panel, the twin's Details rows repaint when
  only the unit colours change.
- **A row repainted in place left single lines of old pixels** Fixed on k2/review-1224 (`test_ui_row_fuzz`: 0 of
  4,000). Screenshots of Log and PD diagnosis at 90 and 270 degrees were clean on 1.4.3-392; the panel was not looked
  at. **Check:** Log and PD diagnosis in landscape while findings change: no lines of old text between the rows.
- **A PD Spec run of one family replaces the saved full run** Decided 2026-12-28: keep the full run; fixed in
  c2b8d5df, verified 2026-12-28 (1.4.3-512-c49a583d, Baseus 140W: "Full run kept" in `pd-spec status` and the log,
  card still reads the full run). **Check:** the Results footer shows "Full run kept"; on a charger with no card a
  Transitions-only run is saved; a full run afterwards replaces or counts as before.
- **A row under a toast was painted over the pill, and the toast's close repainted the whole page** Fixed in 0a659480
  (`test_ui_toast_erase`). Host tests only. **Check:** Link > Charger with the strip at the top and at the side, `pd
  rescan`: the pill stays whole while rows change under it; when it goes only its band changes, no blink elsewhere and
  no blank "Mfr" row. Then a toast on Settings, Tools, Library and PD Spec, a top toast (Cards, OK on a unit), and the
  charger test's Review and Running toasts.
- **LOG stamp cross glitched** (2026-11-23, user). A 12 px mark now uses the icon table's glyph and smaller marks
  sample symmetrically (37ce915a; host tests).
  **Check:** Log place, the stamp's X in 4 rotations.
- **PC-link socket icon too dim on the rail** (2026-11-23, user). Icon brightened from `kInk3` to `kInk2` and rail and
  icon pinned to the bezel in all rotations (0e99a1f0; host tests).
  **Check:** plug into a dumb charger or PC power port (Power state) in all 4 rotations: the socket icon is readable
  to the eye and rail and icon stay at the physical bezel ends.
- **Black band left over the page after a toast** (2026-11-23, user). Fixed in 3ce05955; since 0a659480 (2026-12-23) a
  pill that goes paints its own rectangle only (see the entry "A row under a toast").
  **Check:** by eye, not by screenshot: Read charger on the Charger tab in two rotations (strip at top and bottom): no
  black band, no lingering pill, no visible flash.
- **Backlight brightness** Built 2026-11-18: PB7 as TMR4_CH2 PWM (pin map inferred), Settings > Display > Brightness
  in 10 % steps, `k2_remote.py power`.
  **Check:** each step visibly different (and changes the K2's own draw on a meter), no flicker on a phone camera, no
  audible whine.
- **Screen timeout (powersave)** Built 2026-11-18: `k2::idle` Active, Dim (60 s), Off (300 s), stops at Dim with VBUS
  present, settings for brightness, Dim after and Screen off after (host-tested).
  **Check:** each timeout value observed, the wake press does nothing else (START is never pressed by it), a running
  charger test only dims.
- **Second redraw pass: unchanged pixels sent again** (user 2026-12-23; built on k2/redraw2). Partly verified
  2026-12-24, 1.4.3-379-04192c27, 48 V K2: after fast presses lists, a card and PD Spec Results equal a fresh open, Home
  equals a re-entry. A screenshot draws afresh, so stale panel pixels need an eye.
  **Check:** by eye, portrait and landscape: walk Tools, K2, Library, Sink library and Trigger lists with fast presses:
  no old note, tail or mark beside a new one, the open row's ground is whole; Setup > Test level, OK, +/-: no line of
  the old box above or below the new one; Home with a load for a minute, then a toast: no stale digit, bar or trend
  column.
- **Pages sent most of their LCD bytes for pixels that had not changed** (user 2026-12-23; built on k2/redraw, 043d4f01
  and 383b889f; host tests with byte budgets in tests/test_ui_redraw.cpp).
  **Check:** by eye, portrait and landscape: Sink library > a saved sink > Prove live (arm, run, result): no line or box
  blinks, only the changing numbers move; Home to Numbers, Lines, Ripple, Link, Trigger with a contract, Battery with a
  status pill: no stale digit, rule or text left after values change, a view switches or a toast closes.
- **PD Spec Running & Results UI enrichment (`5aade2bc`, cherry-picked from `d72f9247`)** (2026-12-14). Results half
  verified 2026-12-15 (1.4.2-926-a0b3d9d9, Baseus 140W) and again 2026-12-23 on two chargers.
  **Check:** the Running screen by eye, portrait and landscape, on a PD+PPS/AVS charger (Tools -> PD Spec): step ladder,
  target chip, phase and limit line, mV tail on the 48 px VBUS, min/set/max bounds with live Δ error, check verdict
  chips.
- **Shared column/rect streaming API + 2-bit AA 12x12 icons** (2026-12-06, k2/integ; gfx_stream_col, gfx_clip_rect,
  anti-aliased icons; the Bolt icon has since been removed).
  **Check:** on the K2 LCD: ripple and graphs columns stream smoothly; the Check, Socket and Glass/Sand (PC link) icons
  look right.
- **PD Spec caps wording** Built (`k2/pdspec-needs`, ce98b538): "max I want #" reads "needs #"; an unmeasured claim
  line reads "needs ?A" by design. Seen 2026-12-23 (1.4.3-292, Anker Nano Neo 65W): the report reads "needs 3A".
  **Check:** the same wording in the on-screen toast.
- **Running UI port** Built (`k2/running-ui-port`, a35caba4 + 1e462126): solid fills for plain Home rows. Seen
  2026-12-23: Home and landscape Home draw with no torn rows in screenshots. **Check:** the sweep trend and the FCP /
  UFCS chip in Running, and look at the panel by eye.
- **Twin UI flicker fix, unproved compat icons, `packstore` twin migration, Saved Reports header fix & `K2_NET` gate
  removal** Built 2026-11-27 (`78c8c8ca`, `a56c0587`). Seen 2026-11-27 (1.3.0-227): both twins migrated, screenshots
  showed no flicker; 2026-12-23: Sink library shows red, green and red-and-yellow icons. **Check:** look at the Twin
  List and Detail panel by eye for flicker.
- **Twins > Learn wakes a sleeping charger** Built 2026-11-29 (`k2/nav-fixes`, 4e105a00). Seen 2026-12-23 (1.4.3-292,
  Anker Nano Neo 65W): Learn from device on a dark charger wakes it (VBUS 5.19 V, 7 PDOs). **Check:** the footer
  "Charger asleep. Waking" shows (it was not in screenshots 0.2 to 1 s after OK).
- **Home layout reorg** Built (`62cb5898`, `7c17e4d8`), host-tested; 3b9df499 verified on a K2. **Check:** all 4
  rotations, `PD CHG/SNK` PPS fit, the 3 s cyan fade, `Settings > Home boxes` reboot persistence, the DROP fallback
  and both radio pickers (the PD limit picker needs a `K2_PDLIMIT=1` build).

## Any K2, no special setup

- **One page each for Charger, Cable and Sink on Link** Built 2026-12-31 (c904fe8d, f2df10f5; host tests, renders and the ARM build), not verified on hardware.
  The page replaces Actions, the full sheet and the Log: actions on top, every fact below, one row per question with its answer. Scan protocols, PD Spec, Spoof
  and the libraries open from Tools only. Image 2868 B smaller on the merged tree.
  **Check:**
  - A PD charger alone: Link, OK, OK opens Charger with the offers and the marked one in view. PLUS goes past the actions, the list takes the whole page, OK or
    MINUS at its top returns, BACK goes to Link. The question rows end with `Read`, and a charger that refuses one reads `not supported`, not `not asked`.
  - A charger and a phone inline: opening each of the three pages sends nothing (no new line in the log). Reset & re-read asks a second press and VBUS stays up on
    the first. The Sink page shows the request and its state without scrolling.
  - A cable read before: the Cable page shows it at once. Read e-marker ends on the same page, a failed read too.
  - The offers change while the cursor is on an action (a hot charger, or a second device on a two-port one): the cursor stays on that action.
  - Unplugged: LAST on the pages. A sleeping charger: the page says that Reset & re-read wakes it. A K2 the charger powers: the note of the 5A/EPR ask names the reboot.
  - Such a K2 after Reset & re-read or the 5A/EPR ask: it reboots once and opens Charger on the facts with `Rescanned (rebooted)`; OK pressed at once
    only brings the actions back.
  - `k2_remote page source`, `cable`, `sink`, `pd`, `emarker` and `identify` open the three pages. `stack_free` in the heartbeat after a walk over all three.

- **Fewer screens: Cable library in Tools, Compat on one page, one last stop on a charger card** (2026-12-31, k2/library-pages
  f8e60b8b, 42e88121, 7d682d1e; host tests and ARM build, not verified on hardware). Image 684 B smaller.
  **Check:** one saved cable, one charger card with a PD list, one without and one sink twin.
  - Tools: Charger library, Cable library and Sink library stand right under the charger tools. Cable library opens the list
    (`CBL LIB`); `k2_remote page cables` opens the same page.
  - A cable: seven facts, then Compat and Delete cable, nothing scrolls. OK on Delete cable shows `DELETE?`; +, - or Back only
    disarms, 5 s disarm too; a second OK deletes, the list shows and the toast says "Cable deleted".
  - A charger card, down past the last row: Compat and the Delete cell on one page, Compat focused, + goes to Delete.
  - Compat from each of the three: the item is filled in, the band asks for the missing one, one Back leaves. With a verdict: OK
    on Cable, another cable, OK: the verdict changes and the cursor stays on Cable.
  - A card without a PD list: "No saved PD list" on the Source row, `SCAN CHARGER FIRST` in the band.

- **Ring overlay, new ring order, USB rows on the K2 page** Built 2026-12-31 (f39591da, d55fc563, 4631468d, f856893d; host tests, renders and the ARM build), not verified on hardware.
  PLUS / MINUS in the ring name the next page in a box, the page opens after 0.7 s or with OK. Order: Home, Link, Numbers, Graph, K2, Log, Tools.
  The USB Link page is gone (`page usblink` opens the first USB row), Wake port is back from Scan setup, Share log is a row. Scan setup is the first row of the K2 page.
  **Check:** quick presses from Home to Tools: the box follows each press, the page underneath stays live, one page paint at the end; 0.7 s feels neither slow nor
  rushed. OK enters the named page, BACK cancels with no rest of the box on the panel, in all four rotations. During a fast-charge release to 5 V the box on Link says
  why and goes after 2 s. A toast beside the box stays readable. The display off, then PLUS: only the wake, no box. `press plus` returns with the page open,
  `press plus --no-wait` then `--json state` gives `ring_target`. K2 page: OK twice on the box after a boot opens Scan setup and changes
  nothing; quick PLUS presses from the first row leave no half row. HID and WebUSB off and on with a replug, Wake port on wakes a sleeping charger, Boot info and
  Share log show a QR code a phone reads. `stack_free` in the heartbeat after a walk of the ring.
- **Scan protocols opens on Review** Built 2026-12-31 (481bf564), part of the screen consolidation: two OK presses repeat the last test,
  and Tests, Depth and Spoof open from Review rows instead of coming first. Not verified on hardware; host tests and ARM build only.
  **Check:**
  - After a reboot the page opens on START with `All tests`, the stored level and the stored cable (`EPR 50V 5A` when none was picked).
  - Each of the three rows opens its list on the pick in force. A pick comes back on START, BACK on the row, and BACK on Review leaves.
  - START still takes two presses, and a load or a cable on the plug still refuses it.
  - "Last result" reads `In memory` after a run and opens its Results; after a reboot `Saved`, and opens the card.
  - With no VBUS the status pill is at the bottom, and jumps to the top when "Last result" has the cursor. No old pixels stay behind, 0 and 90 degrees.
  - `ui_walk.py` completes 8 rounds, and `ct_start.py` runs a Light test with the same summary as before.
- **Spoof and Cards: an extra full repaint differs from the panel after a key move** Fixed in 7d1e9ec0: the Cards list
  thumb stopped one move behind the cursor (host test `test_ui_capture`). **Check:** Charger library with more cards
  than fit, walk to the end and back: the thumb ends at the bottom and at the top without a further key.
- **The "No offer" label touches the strip edge** Fixed on k2/deep-separate (2026-12-15): the collapsed row reads
  "None" on K2 and web. Not verified on hardware. **Check:** card N22 and Results: the focused "None" row does not
  touch the 3 px focus bar.
- **The shell lists a Screenshot setting the K2 no longer has, and the Vendor modes note names tests that do not run**
  Fixed in 75c5cbed; the Screenshot line is verified gone 2026-12-24 (1.4.3-429-464ddb7d). **Check:** Charger test >
  Vendor modes focused reads "OPPO, OnePlus, vivo"; with `settings set legacy_units on` it reads "Huawei, Samsung,
  OPPO, vivo".
- **Home screen fonts stretched or squeezed in landscape** (2026-11-09, user). Home text now streams at native pixel
  size in landscape (1ab56e3, host tests).
  **Check:** screenshots of Home in all four rotations: text the same size and shape.
- **UI logic and density** (2026-12-22, 7a1f7bd5, 7e1f8301, 185be356, e88107a9, k2/ui-logic). Changed screens seen on
  the 36 V K2 2026-12-22 and the 48 V K2 2026-12-23 (1.4.3-214-2c32dc0e).
  **Check:** step every check and OK for limit and count (no OK was pressed in card views that hold Delete), and a live
  Validate PD Spec run on its own Results page. Do not delete a saved card while doing it.
- **PD Spec runs saved with the card** (2026-12-09, k2/pdspec-persist, k2/pdspec-seen 30a7385c). The result blob is kept
  in /rc/NNNN.psc for the 4 newest cards; a same re-run only bumps a seen count. Saving, reading after reboot and "Same
  as saved run x2" verified (2026-12-09; 2026-12-23, 1.4.3-214-2c32dc0e).
  **Check:** after a repeat, Tools > Cards > the card > PD SPEC reads "Seen 2x, last <1m ago", after a reboot "last 1
  boot ago"; pd-spec result --card N and the web PD Spec page show the same count.
- **`delay_us()`/`delay_ms()` in real time** (2026-12-07; bf8227e6 and c1e91904). Delays wait on the DWT cycle counter.
  Seen 2026-12-23, 1.4.3-214-2c32dc0e, 48 V K2: bootinfo, HID after 3 reboots, e-marker attached and wake-sniff reads,
  charger test.
  **Check:** cold boot LCD, standalone e-marker read, DFU, and the Baseus charger.
- **UX walk 2026-12-05 fixes** (k2/ux-1205; 6cafa909, fb24ac40, ecc341e2, 66d8e607, d1f166e7, f94f7e48, 3ea251ae,
  3d704efa). Cable actions seen 2026-12-23, 1.4.3-214-2c32dc0e.
  **Check:** the Tools order (Charger library next to Sink library) and that a 5V 3A device twin on a 65 W charger is
  rated green (the mark is now a green dot).
- **K2 page merge + kit value editor** (2026-12-05, k2/ui-k2page 77ed88ea, 7cb1a2a2, a13ac16e). Seen 2026-12-23,
  1.4.3-214-2c32dc0e: the K2 page in 4 rotations, value editor, Reset boxes, log share QR.
  **Check:** K2 page > Scrub storage shows its toast.
- **Card identity probe + cards set-id** Built 2026-11-26 (`k2/card-vid`). Seen 2026-12-23: log `[PROBE] card id
  vid=042B pid=0211 pdp=15W mfr=TBTDOCK`, card 4 auto name followed. **Check:** `cards set-id` (it changes a card).
- **k2sh host terminal and shell escape fix** Built 2026-11-25 (`k2/k2sh`, `tools/k2sh.py`). Seen 2026-12-23: `state`,
  `watch -n 1 state`, `!diag` work. **Check:** behaviour of a running `k2sh` across a replug.
- **PC-link icon** Built (`k2/shell-toast`, `core/pc_link.hpp`). Seen 2026-12-02 and 2026-12-23: shell hourglass after
  `page home`, then host monitor, on Home and rail, both orientations. **Check:** unplugged shows no icon; `ct_start`
  to the end of a run; also known: the HID-cable loop shows power and pages that hide the strip get no icon.
- **Ripple capture on PA1** Built (`k2::adc`, `capture`), not verified. **Check:** capture ripple with a charger
  attached and see a plausible trace.
- **Boot-info (what a key-mode boot decided, readable after the fact)** Built: remote `bootinfo` (0x35), LCD QR
  screen, SWITCHES0 read back, K2B1 text and BootInfo QR when PLUS / OK is held 3 s from plug-in (`bootinfo`,
  `bootscreen`), host-tested. **Check:** hold PLUS or OK from plug-in: the screen and `k2_remote bootinfo` agree.
- **Idle power: backlight PWM (PB7), Active -> Dim -> Off** Built, host-tested: VBUS stops at Dim, panel sleep, low
  AHB clock in Off, Settings > Display, remote 0x37. **Check:** a brightness step changes the K2's own draw on a meter
  (PB7 timer mapping is inferred); Off with nothing attached falls well under the warm 0.52 W; USB and `k2_remote`
  answer after the low clock; the wake press does nothing else.
- **Vendor database: 271 USB-IF-verified VIDs** Built: one packed table for firmware, web and `report_card.py`
  (09d0020d, 0b770bd4, 91866fc4, 42233d9f, 541881ea, ad8e3fc3), host tests only. **Check:** read the Identify card,
  the Source, Sink and Cable heads and the Charger Test card on the K2: vendor names in capitals, cut and capped as
  designed.
- **Lab EEPROM dump, `K2_EEPROM_READ`** Built: `k2_remote debug eeprom probe` and `dump --out FILE [--size N]` (read
  only), plus lab-only `cal-clear --expect HEX24 --yes` (`K2_EEPROM_CAL_CLEAR=0`). Host tests only. **Check:** confirm
  the board's EEPROM bus and width with probe and dump (prints 0x000..0x0FF and 0x400..0x40F).
- **Ring and slots kept over a warm reset** Built (`pdtrace::Retained`), not verified. **Check:** remote `reboot`, OK
  + Back 3 s, `debug fault` and power-off: the ring and slots survive warm resets as a Reboot capture and clear on
  power-on; `[BB] noinit:` at boot, `k2_remote blackbox noinit`.
- **Diagnosis: ranked Fail / Warn / Info findings per attach session** Done (`pd_trace.py diagnose`, Cmd 0x72, shell
  `diag`), row says not verified. **Check:** run `diag` / `diagnose` after an attach and check the findings.
- **~1 kHz VBUS + CC1/CC2 ring (1.92 s) with PD markers, power monitor fast mode** Done (`transcap`), row says not
  verified. **Check:** capture a PD voltage step and read VBUS, CC and PD markers.
- **Remote 0x71, `k2_remote.py transcap`, `pd_trace.py transition`** Done, not verified. **Check:** `k2_remote.py
  transcap` and `pd_trace.py transition` (CSV, PNG) after a capture.

## Desktop Chrome, GitHub and host tools

- **A stopped run recorded the row in progress as FAIL "cancelled"** Fixed in 23f91829: the row is skipped
  "cancelled"; verified on the K2 2026-12-23 (1.4.3-332-01457371, UGREEN 65W). **Check:** the web page reads skip, not
  fail, for a run stopped in a legacy row.
- **Validate PD Spec alone keeps no full run** Fixed in 58bd0be3 (every card with a section keeps its run), seen on
  the K2 and shell 2026-12-23 (1.4.3-292: a PD Spec run with no charger test made card 7 and kept its run). **Check:**
  the web shows that run too.
- **Web Disconnect does not stick** (2026-12-10). Disconnect now calls `forget()`, saves the choice per origin
  (localStorage `k2.disconnected`) and nothing reopens the K2 until Connect (07a0ff2e, e9f60c1a; host-tested).
  **Check:** Chrome on the K2, Disconnect, unplug and replug: no reconnect, the message "Disconnected. Press Connect
  to use the K2." shows, `k2_remote ping` works. Reload: still off. Connect: the chooser, then connected.
- **Each K2 has its own USB serial** (user 2026-12-28). Built (9a88ad8b, 6436d768, c12aca55, 52222882, 42e0fe85,
  25c2c280): 8 hex digits, CRC-32 of the MCU unique ID; Net mode MAC 02:4B plus the serial; --k2 <serial> in every tool.
  Verified 2026-12-28, 1.4.3-578-b879d944, 48 V K2: same serial in k2_select.py list, ping, info, flasher and K2 page,
  after reboot and reflash.
  **Check:** the dashboard shows the same serial; move the K2 to another USB port and --k2 <serial> finds it; with a
  K2_NET=1 build the host's interface MAC ends in the serial.
- **Web charger-test results card: one K2-style grid, click a cell for the step's evidence** (2026-12-18, web only,
  tools/web/k2.html; d561bc31). Seen 2026-12-23, 1.4.3-214-2c32dc0e: the card shows Publish / Refresh results / Debug
  fold and draws the grid for a stopped run.
  **Check:** click a cell: the evidence panel opens under the grid (protocol and target, Request / Measured / Window /
  Mode, reason, K2-style units), stays over poll redraws, a second click closes it.
- **Charger database: Deep runs only** (user 2026-12-08; k2/deep-only-db a7d18eef, eddf4820; no firmware change). Only
  Deep cards of PD chargers are publishable; export, validate, preview, Publish and make site refuse others.
  **Check** on GitHub: an Add charger issue with a Light card file gets the refusal preview; Publish on a Light card is
  greyed with the reason.
- **Charger-test Results PD first** (user decision 2026-12-10; k2/results-order f0681e2f, 1cdb9b2e). Verified 2026-12-23
  on the K2 (1.4.3-254-27daa7c1, UGREEN 65W Deep run): order, Steps per line and card order.
  **Check:** the web report in a desktop browser lists the same order (USB PD, QC2, QC2B, QC3, QC3B, QC3+, UFCS, FCP,
  SCP, AFC, Xiaomi, VOOC, VIVO).
- **Change events over the remote link** (2026-12-10, k2/push-events 845149ef, 1cf6b4f9, 20a5a704, 4cbde85e, e239d15a).
  Seen 2026-12-23, 1.4.3-214-2c32dc0e, 48 V K2: arm, settings and contract events, off, lease expiry.
  **Check:** over WebUSB k2.html logs "[web] change events on", and a K2-side rename updates the web library.
- **Web Running panel follows the deep sweep** (user 2026-12-08; k2/web-sweep-live ff41644a). The 0x0B record carries
  the sweep percent and setpoint; now.sweep seen mid-sweep 2026-12-23 on two chargers (SCP, the only sweep the charger
  test has now).
  **Check:** the web page in a browser during a Deep run with a sweep: the Phase percent and setpoint track the K2's
  phase line within a 1 s poll, and Step matches the K2's row label.
- **Web charger-test Results grid and step table layout** (2026-12-08; k2/web-ct-layout; web only, browser tests pass).
  **Check:** the FH22 Deep run on the dashboard at phone and desktop width: no boxes in the grid, UFCS and SCP wrap
  lines inside their unit, no label touching a rule; step values on one line, details under their step, no "none".
- **Charger library page redesign; saved PD Spec run; no idle refresh** (2026-12-10; k2/library-redesign 797eccfd,
  f2d15918, 1a285cae, 7455d614). Seen 2026-12-23, 1.4.3-214-2c32dc0e: idle 60 s no DOM change; a card's web PD Spec
  summary matches pd-spec result --card.
  **Check:** a run updates its library row once; a 13-card store renders and reads once per connection.
- **Chargers page `/chargers/`** (df8533d2, 8f211405..97d691f6; follow-ups k2/site-review). Built: per-charger JSON,
  export tools, Publish through an "Add charger" issue, site pages; a real Baseus export is in the fixtures.
  **Check** on GitHub: the labels charger-submission and approved exist and github-actions can push to main; publish one
  card end to end from the dashboard; open an issue from the form with a label photo (the user-attachments download is
  untested against GitHub); two lists of one charger show on /chargers/.
- **Charger submission fixes from issue #5** (2026-12-09; k2/issue-form3; node and pytest green).
  **Check** on GitHub: bot texts say "card 1", never "#<n>"; the same brand and model number under another name goes
  into the published folder under the published name; the number under another brand is refused; Other ports preselects
  "No".
- **Add charger form: plain fields, prefill, packed file, Publish on the test page** (2026-12-09; k2/issue-form2
  3368ca49, fa405be1, f281f068, 503afb7b).
  **Check** on GitHub, logged in: the form render (textarea, dropdown, records) after Publish from the dashboard; the
  logged-in Cookie stays under about 1.9 KB so the link (URL_MAX 4500) still loads; the bot rebuilds the same file from
  the link records.
- **Chargers site: ports, list setups, duplicates, tally copy** (user 2026-12-08; k2/charger-identity 6a9ee5d4,
  91a16b25, 19284861, a3f89d43, 7bc9e448, a586abb7).
  **Check** on GitHub: open an Add charger issue twice with the same file: the second is labelled duplicate, approving
  commits nothing and keeps it open; edit a note and the label goes.
- **Web badge scope follows the K2 split** (2026-12-04, k2/web-badge-scope). Card list badges and Cable built-ins (EPR
  50V 5A) seen 2026-12-23.
  **Check** on the web over live WebHID: a saved EPR cable record shows the EPR badge and the right rating key (flag +
  50 V + 5 A).
- **Light-run chip/summary parity, EPR PDP wattage parity (`140W`), and non-blocking Spoof reads** (2026-12-03,
  k2/integ; cf4c93d5 reverted the spoof auto-read part). The K2 Charger header seen 2026-12-23 (140W with the EPR
  identity, 63W with an unread cable).
  **Check** the web pages in a browser: Light-run advertised PD/PPS/AVS roll up green, "light run: not asked" has no
  strikethrough, Link/Charger wattage follows the K2, the cable, card and spoof reads each load.
- **Web UI Spoof list built-in cable profiles (`EPR 50V 5A`, `Xiaomi 6A`, `OnePlus 100W`)** (2026-12-03, k2/integ). The
  web Cable page lists the three built-ins (seen 2026-12-23).
  **Check** over live WebHID: SPOOF is enabled and works for a built-in (press it); RENAME and DELETE are disabled.
- **Web UI `#charger` `ResultGrid` Offers with voltage chips and current brackets** (2026-12-03, k2/integ b3bc2c49). The
  5 V chip with its 3 A bracket seen 2026-12-23.
  **Check:** the web Charger Offers with a multi-level list: voltage chips, current and wattage brackets, the active
  contract in green.
- **Web UI `#test` on-demand single step-curve inspector** (2026-12-03, k2/integ b162f5dc). The web step grid seen
  2026-12-23; no curves with one 5 V step.
  **Check:** click a chip of a run with curves: one "Step curve" card opens with a Close button; curves are hidden by
  default.
- **Web UI K2-parity Sweep step, `#battery` controls, and `#k2` FS Check/Scrub** (2026-12-03, k2/integ c00d30c9). The
  buttons and the Sweep step select seen 2026-12-23, none pressed.
  **Check** on the web: press FS CHECK and FS SCRUB (scrub rewrites the user's stores, ask first), and START CHARGE /
  START DISCHARGE, END PHASE, NEXT PHASE, FINISH RUN on Battery.
- **Web UI tactile button styling for interactive navigation/list rows and `.k-slice` cards** (2026-12-03, k2/integ
  46251034). Framed buttons and rows seen in screenshots 2026-12-23.
  **Check:** the hover and pressed looks on Settings, Twins, Link, Tools and Charger pages in Chrome.
- **Web UI unified balanced `.k-sec` multi-band layout across all menus** (2026-12-03, k2/integ 2bc0426c). Balanced
  cards at 1280 px seen 2026-12-23.
  **Check:** the layout at phone width.
- **Web UI balanced `#charger` multi-band layout and full-width `Offer details`** (2026-12-03, k2/integ ca3d5d07). Seen
  at 1280 px 2026-12-23.
  **Check:** #charger in desktop Chrome over live WebHID, and the layout under 700 px.
- **Web UI Anodized Lab Instrument redesign, zero hover fan-out, and clickable row notes** (2026-12-03, k2/integ). Seen
  2026-12-23 over the bridge in headless Chrome only.
  **Check:** the pages over live WebHID in desktop Chrome: clicking a row note triggers the row, no height shift on
  #tools hover.
- **Web UI dense `#numbers`, `#graph` Y/X scales, and balanced `#charger` columns** (2026-12-03, k2/integ). #numbers and
  #graph render from live values (seen 2026-12-23, 1.4.3-214-2c32dc0e).
  **Check:** the Y/X ticks and gridlines on #graph and #home's Trend chart against a changing signal, over live WebHID.
- **Web UI compact step box, `Req limit` label, and `Reset & re-read` refresh** (2026-12-02, k2/integ 87e04cad).
  **Check** over live WebHID: the step box shows Measured with Window in one row, one Wire row (wraps at 420 px), "Req
  limit"; no "Failed steps:" list; Reset & re-read (Hard Reset, ask first if inline) refreshes PDOs, match and identity
  after about 1.5 s with a footer note.
- **Web UI polish: button/input separation, open `<details>` preservation, and `#sink` PD levels / `SAVE AS TWIN`
  fixes**
  (2026-12-02, k2/integ 6b5a8259).
  **Check** over live WebHID: buttons stand apart from inputs; "Every step with its evidence" stays open across polls;
  #sink shows the PD levels grid, SAVE AS TWIN works after a standalone identify, PD Trigger / FC Trigger are shown.
- **Web UI `#test` plan-read freeze, step curves, sweep graphs, and Tools/Ring parity** (2026-12-02, k2/integ 09245dd8;
  44/44 real test rows decode). Web run results load over the bridge (seen 2026-12-23).
  **Check** in desktop Chrome over WebHID: a full web-started test reads the whole plan, step curves get final verdicts,
  Trigger labels do not overlap the curve, sweep graphs and Tools/Ring order look right.
- **Web dashboard mirrors the K2 ring** Built 2026-11-29 (d7a60f48, 5819d2fc): the web layout follows the K2 rail.
  Seen 2026-12-23: 18 routes render from a real K2 over the bridge with no page errors. **Check:** a real WebHID
  session in desktop Chrome.
- **Web dashboard page bodies follow the lab** Built 2026-11-29 (7287da6a, af30c00e, c9872d69). Seen 2026-12-23: web
  Settings values equal the K2's for every row. **Check:** press Reboot and DFU in the web (armed actions; not pressed
  yet).
- **Web dashboard Terminal page** Built 2026-11-25 (`k2/webterm`, `tools/web/k2term.js`). Seen 2026-12-23 over the
  bridge: `state`, `help`, Up recall. **Check:** real WebHID / WebUSB, and Android.
- **WebHID dashboard in Chrome (Linux hidraw path tested with the Python tools only)** **Check:** open the WebHID
  dashboard in desktop Chrome with a real K2.
- **WebUSB transport (vendor interface, `K2_WEBUSB=1`)** Built: firmware, `k2_usb.py` (pyusb), `k2proto.js` and
  dashboard, now on by default with HID. Android Chrome via OTG verified by the user 2026-11-29 (1.3.0-590).
  **Check:** desktop Chrome on Linux (udev rule), Windows WinUSB binding, ZLP-tolerant reads, DFU_ENTER over the
  vendor pipe.
- **Web Download per capture and of the live ring** Built (214f8876): web buttons, `k2_remote blackbox save N|live
  --out F`, `blackbox decode F`, `pd_trace.py decode|diagnose`. **Check:** web Log > Black Box captures, Download on a
  row and Download live ring, then `k2_remote.py blackbox decode` each; `blackbox save 0 --out f.json` decodes the
  same.

## Selftest, lab or feature build

- **The OPPO lab probe's host pass does not compile** The host pass builds again (94bf5672). **Check:** the ARM
  `K2_OPPO_PROBE=1` build compiles.
- **`/api/frame` runs GUARD supply-set without `confirm=1`** Fixed in 91105561 (host and web tests). Not verified on
  hardware. **Check:** on a K2_NET build, `/api/frame` with a GUARD supply-set and no `confirm=1` is refused, with it
  accepted.
- **`lab load` blocks the main loop for the whole pulse** By design for the plain form. `lab load DUTY MS --confirm
  --live` now starts the pulse and returns, with the same limits and SysTick cut-off. Not verified on hardware.
  **Check:** run the `--live` form.
- **Made-up twins for the two-K2 rig: `twin import` and `tools/twin_make.py`** (user 2026-12-21; k2/twin-import
  a34acc3f, ac7323b3, c3710c04). Cmd::Twin IMPORT is in K2_TWIN_IMPORT=1 builds only. Seen 2026-12-23,
  1.4.3-214-2c32dc0e, 48 V K2: made-up twins list and export, a malformed import is refused.
  **Check:** a real twin import or twin run. Warning: an accepted import adds a twin that may not be deleted.
- **Selftest pd_codec / pd_sink / sweep_sum slower on 1.3.0-1120** (2026-12-05, k2/perf-regress; static analysis; fixed
  with K2_HOT / link.ld pins). pd_sink's delta was only partly explained.
  **Check:** make perf-check on a K2_SELFTEST=1 image.
- **Remote + shell size pass, no visible change** (2026-12-04, k2/size-remote 954e3c8e..127046d5; outputs byte-identical
  on the host). Seen 2026-12-23, 1.4.3-214-2c32dc0e: info, state, memory, identity --json.
  **Check:** one lab line on a K2_LAB image.
- **Remote handler length checks from one table** (2026-12-09, k2/size-remote 437a4bba; replies identical on the host).
  Seen 2026-12-23, 1.4.3-214-2c32dc0e: info, state, memory, help, twin list, watch loop.
  **Check:** fc vooc (it drives D+/D-) and a lab line on a K2_LAB image.
- **UI pages size pass** (2026-12-04, k2/size-pages 1d81a230..012281af; host renders identical). Diag, Memory, Lines,
  Trigger, Graphs, Ripple, Twin, Cards, Home drew normally 2026-12-23.
  **Check:** the Cable R and PD Stress pages in their builds.
- **Web parity: the web is a superset of the K2** Built 2026-11-30 (c04dafb7 .. 90a6494e): card names, OEM line, step
  windows, Twins, PD Limit and Battery pages. Seen 2026-12-23: web Twins with a dock matches `twin show 1`. **Check:**
  the PD Limit page with a 27 W limit (the limiter is off in the default build, `K2_PDLIMIT=0`) and the Battery page
  during a battery run.
- **Profile-ranked zero-wait placement, plan C** Built (`k2/zw-place` `cabf49d6`): `tools/zw_hot.txt` places the hot
  block and fill. Seen 2026-12-13 on UGREEN 65W, Baseus 140W and OnePlus 120W: no verdict worse, no reboot (charger
  PPS row `pps_ps_rdy` varied). **Check:** PD Stress (a `K2_PDSTRESS` build) and inline dpsniff, not exercised on plan
  C.
- **QA nits of 1.2.0-370** Built 2026-11-25 (`k2/uinits`: 54eded74 .. 61309791). Seen 2026-12-23: Log keeps its row,
  share QR screenshot 1.87 s. **Check:** `pd status` shows the inline contract as "(observed inline)" and the Black
  Box record under a PD limit (needs a `K2_PDLIMIT=1` build).
- **No row icons on Tools and Settings** Built 2026-11-24 (`k2/ui-noicons`). Seen 2026-12-23: Tools, Settings and Scan
  setup in 4 rotations, no leftover pixels. **Check:** the PD limit picker rows in a `K2_PDLIMIT=1` build.

## Factory wipe, another firmware or a Hard Reset (ask the user first)

- **USB Link defaults to HID+WebUSB on a fresh K2** (user 2026-12-21; k2/usb-default-on e64275ce, host tests only).
  **Check:** factory-wipe a spare K2 (ask first), reboot: k2_select.py list shows HID and the WebUSB interface, Settings
  > USB Link shows both on; turn both off, replug, it stays off.
- **Web flasher: back to the original firmware with its stored data** (2026-12-18, 25e7959f, e71ac9e8, b11379ae; node
  tests only).
  **Check** (wipes the cards, user OK first): web flash of the original firmware from the pre-layout backup ZIP: log "N
  sectors written back, 0 refused", it boots with its e-marker library; then web flash of Open-K2: log "erased the file
  system first (89 sectors)", the K2 boots onto a formatted volume.
- **Store files read past an erased block; flasher wipes the volume over the original firmware** (k2/card-bad-record,
  2026-12-08; host tests). The store skips 0xFF runs; scrub rewrites damaged files; flash over the original firmware
  erases 0x080CB000..0x080F7800 first.
  **Check:** on a K2 with a damaged volume (the recorded card 1 case): cards list shows the card with steps and PD Spec,
  fs check 1 bad, fs scrub gives 0 bad, still there after a reboot. On the next original-firmware round trip (ask
  first): flash prints the wipe line and the K2 boots onto a formatted volume.
- **No silent ignores in k2_remote, the flasher and the dashboard** (2026-12-08; k2/card-bad-record 6954e5bc, 7c668340,
  965c7ba1; host tests).
  **Check:** factory-wipe --confirm prints "confirmed: the K2 is the bootloader" (ask before wiping); k2_remote.py
  reboot prints "confirmed: the K2 is the app"; k2_flasher.py reboot prints "Confirmed: the K2 left the bootloader"; a
  command with the K2 in DFU exits 3; the dashboard on a K2 in DFU shows the DFU banner.
- **UI consistency audit fixes** Built 2026-11-29 (2e580086..a8c98d1c): "top port" wording, absent-value words, plan
  counts, VBUS decode. Seen 2026-12-23 (1.4.3-214-2c32dc0e): Diag poll gap, Review counts 10/10/43. **Check:** Cable
  and Sink "Reset & re-read" notes (it sends a Hard Reset, ask before an inline one), the OnePlus cable labels, and
  the ID row without identity (reads `n/a` or `no PD`).
- **PD Spec share link, held-OK "Share" hint, warm-start cable** Built (19c46cd1, ad01411d, 17cd8f28). Seen 2026-12-23
  (1.4.3-214-2c32dc0e): held OK shows "Share", long OK opens the QR, link 1S decodes, OK switches to the K2:PDS1
  frame. **Check:** START on an attached source with a cable spoof picked (EPR, 5 A or vendor) re-attaches so the
  charger reads the presented cable, and the result records it (would Hard Reset, ask first if inline).
