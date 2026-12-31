# Roadmap

What is left to do. Finished work is not here:

- [ROADMAP_CHECKS.md](ROADMAP_CHECKS.md): built, waiting for a look on real hardware, grouped by the charger, cable or setup it needs.
- [ROADMAP_DONE.md](ROADMAP_DONE.md): finished, one line each with its commit and date.
- Before 2026-12-29 this file also held the finished work: `git show 02a6dc5f:docs/ROADMAP.md` has the full text of every entry.

Rules:

- New bugs go at the top of "Current bugs", newest first, with date, firmware version, setup and numbers.
- When the code is merged and only a hardware check is left, move the entry to ROADMAP_CHECKS.md with a **Check:** part (steps and expected result).
- When it has been seen working on a real K2 (date, version, setup), or needs no hardware check, reduce it to one line in ROADMAP_DONE.md. A passing host test is not hardware verification.
- How to test: [HW_TEST_PROCEDURES.md](dev/HW_TEST_PROCEDURES.md). Charger behaviour: [CHARGER_QUIRKS.md](features/CHARGER_QUIRKS.md).

## Next up, in order

1. Hardware checks by the setup that is on the desk (ROADMAP_CHECKS.md). The largest groups need a legacy fast-charge charger, a phone inline, an EPR charger, and cables.
2. Decisions for the user, below: each one blocks a small piece of work.
3. Current bugs that can be worked on without new hardware: `pps_ps_rdy` hidden on a setup move, and the `pps_settle` regression since the faster meter.
4. A 5 to 6 A load for 20 to 30 minutes, for the final "K2 is hot" limit.
5. SCP high power under load (20 V 5 A, 11 V 6 A), after 1.5.0.

## Decisions for the user

- **Charger test speed: half is reached at every level, more needs a choice** 2026-12-30, 48 V K2, 1.4.3-793-0137d312, Baseus 140W top port, START
  to the last unit, every row the same as on 1.4.3-649 in 19 of 19 runs of this build. Huawei/Samsung off: Light 15.1 -> 5.8 s (-61 %), Medium
  64.9 -> 29.3 s (-55 %), Deep 95.7 -> 45.3 s (-53 %). On: Light 22.7 -> 11.1 s (-51 %), Medium 84.2 -> 42.0 s (-50 %), Deep 157.9 -> 73.2 s (-54 %).
  Seen on one charger only, the others are in ROADMAP_CHECKS.md. Estimates for more:
  - PD before the vendor modes, on START's contract (order decided 2026-11-06): about 2.7 s on every level with Huawei/Samsung on.
  - The 3 A cable read behind the PD rows, not in front (decided 2026-12-15): about 1.2 s of Deep. A power loss at 20 or 28 V then
    costs the Cable row its None and 3 A cells.
  - A 200 mV UFCS sweep in Deep instead of 100 mV: about 3 s of Deep.
- **Image size: more needs a choice** 2026-12-30: 796500 B, 1504 B less than 1.4.3-649 (803152 B before the assembly outliner). Trial builds
  from before the outliner, each without one thing: the `lab` commands -2712 B, the UFCS tuner and its 5 V probe -1568 B, the SuperVOOC no-load trigger
  -1176 B, the QR test command -920 B. All four can go behind `K2_DIAG_CMDS=1`, like the CC probe and the flash bench (about -6.4 KB together). The web
  does not use them; some checks (`lab sniff`, `ufcs`) would need that build. Further: `std::clamp` by value (-376 B).
- **Opening Link does not wake a dark dock that toggles roles** 2026-12-23, 48 V K2, 1.4.3-254-27daa7c1, released
  Thunderbolt 3 dock: opening Link twice did not wake it; Trigger woke it in 0.3 s and Refresh on Link does too. Since
  2026-12-14 `conn::wake_candidate()` leaves a dual-role port out on purpose, so a phone is not made to charge the K2
  (read from the code, not traced). **Left:** Trigger has no such rule; decide whether it should.
- **PD Spec: OK on a Lists row (before the last) and Review's "Last result" landed on the Charger library list, not on
  the run's card** Fixed in 5abd9ad4 and 5e602809, verified 2026-12-20 and 2026-12-23. The fix changed the Library: it
  now shows one row per list of a charger (`Store::numbers_with_lists`, lead first), not one per charger; a user-named
  multi-list card reads `<name> N<no>`. **Left:** user to confirm that product change (the item asks for it and
  records no answer).
- **littlefs second pass: stale-half pre-erase, 12 fetch slots, 2026-12-19** Built in b068ea0d and 4508a934; verified
  2026-12-19 (36 V K2, Baseus 140W) for the pre-erase, PD Spec saves and reboots. **Left:** user question: `kMaxRuns`
  4 and `kMaxSpecCards` 8 mean one START that ends in 5 lists replaces most of the kept runs and sections of other
  chargers. **Check:** step 4, a `k2_remote memory` walk for `used_blocks` cycles after boot against the 2026-12-12
  figure.
- **PD Spec cable arming, self-powered K2** (2026-11-29). Host-powered is done (17cd8f28). A charger-powered K2 keeps
  today's start: no re-attach, cable rules off, a refused Ra mode logged.
  **Left:** decide: leave as is, blink and land on Review, or add a run resume.
- **PD Spec: decide the self-powered K2 with a spoof picked** (2026-12-08; user: keep A for now, decide later). A
  re-attach would reboot it. A) run without the cable with toast `Spoof not shown` and status reason bits (current);
  B) refuse START; C) switch the pick to Off and say so (`K2 on charger: cable Off`).
  **Left:** user decision.
- **Charger-test gaps: lists to 9 A, OEM offers above 5 A, maker cable lanes, the vendor question in the test, Variable
  / Battery offers**
  (2026-12-28; 00e722d9, 804553d3, 8490798c, 64bfd89f, 1199a1d5, 0cf5e781). Built; partly verified 2026-12-28,
  1.4.3-578-b879d944, Lenovo C135 (6.75 A list, PD Spec and Medium runs, three card lanes).
  **Left:** open choices: with the default cable identity (Ra up) the test does not ask the Motorola / Richtek question
  (kept, the attach's own read asks outside the test); offers the answer unlocks get no rows in that run. Soft_Reset
  send and Accept times are stamped but nothing reads them.
  Not seen: Xiaomi 6 A charger with the built-in Xiaomi 6A identity (6 A modes run); Motorola or Richtek charger, Cable
  Off (one [PD] SVID 22B8: or 29CF: line after the identity probe, no Request before it ends); currents above 6.75 A
  (C140 / C170 not available); a Variable or Battery offer (row passes anywhere in the range).
- **Faster legacy units (legacy-detect plan P1 P2 P3 P5 P6 P7 P12, Q6 = C)** (2026-12-08; k2/legacy-fast 459275fe,
  79d924f2, bbd29f95, 9f82b30f, 71e46048, 7bb8bae2, 79d79799). Built; FH22 USB-A A/B 2026-12-08 -19 % time with
  identical summaries.
  **Left:** each item is a coordinator decision, user to confirm. Seen 2026-12-23: Class A read 1.52 s, 2.16 s (joined)
  and 3.8 s (own session) against "within ~1.5 s".
  Hardware still open: 10-run A/B on FH22 (no new fail/skip); Baseus 140W USB-C and TOPADRE USB-A soak without verdict
  flips; OnePlus 120W / PD-only brick with VOOC: "no VBUS with OPPO cable" about 2 s in; Anker IQ4 passes every legacy
  unit; a QC3 Class B charger climbs 5 to 20 V in one QC3B row, then 12 / 5 V. Watch: the OnePlus PD-silent output-off
  may stop a run "source lost".
- **UI consistency round 2** Built 2026-11-29 (9dcfba6a .. 9bc3cf3e): mastheads, "Sink" wording, S = skip, entered
  Lines and Numbers, delete as an ActionCell. Seen 2026-12-23: mastheads in 4 rotations, Numbers/Lines enter and BACK.
  Not done: (4) the focused PD Spec row's full-name note (ResultGrid has no note slot; open question to the user).
  **Left:** decide (4); check the two-press delete in Charger results (OK arms, OK confirms).
- **PD spec: 3 A cable ceiling on the EPR 5 A wants** Built (`k2/pdspec-cable3a`): a 100 W source with only 3 A offers
  on a cable with no 5 A e-marker no longer fails `pdp_epr` `20V fixed want 5A`. Seen 2026-12-23 (Baseus 140W, which
  lists 28 V 5 A in EPR): no 20V 5A fail; `--cable 3a` fails `pdp_epr` "5A over cable limit" at PDO 8. **Left:**
  decide whether the 9 V Prog bar should stay a fail on a Managed port; check the expected `pdp_epr` pass and
  `pdp_pps` 9 V Prog fail on a source whose every offer is 3 A.
- **SCP 20 V current while the cable is unread** The K2 caps SCP 20 V at 2.25 A. Idea, undecided: a "charger's own cable, 5 A" cable
  choice. **Left:** user decision.

## Current bugs

- **UFCS: a charger that accepts a level and never says it is ready fails the row** 2026-12-31, Anker A120M, 1.4.3-840, 1 of 639 runs (Light): Request 5 V,
  Accept 6 ms later, our ACK, then no Power_Ready in 600 ms and no other frame; VBUS stood at 5.17 V, then the charger restarted its port. The row reads
  "voltage not reached at 5.17 V". The K2's frames and their timing match a good run. **Left:** one new handshake and Request before the row fails, and
  words that fit (no ready answer).
- **QC3 deep sweep: "overvoltage" at 5.4 V** 2026-12-31, Anker A120M, 1.4.3-840, 1 of 128 Deep runs: one pulse from 5.2 V read 5603 mV, the limit was 5600.
  This charger sometimes shows one pulse as two steps and settles back. The limit now has one step and 100 mV of room. **Check:** Deep on the A120M,
  100 or more runs without an overvoltage in the sweep.
- **The Charger page lists the old offers after a power cut** 2026-12-30, 48 V K2, 1.4.3-834, UGREEN 65W, ThinkPad inline: the charger went from
  20 V 3.25 A to 20 V 2.5 A, the header said `50W, up to 65W` and Used `20V 2.5A`, but the rows kept `20V 3.25A` and `5-21V 3A` (now 2.35 A), and
  `match` still said 3250 mA. `HeldOffers::capture_settled` kept the list with the most power on purpose. **Fixed** (0af630d5), **not verified** (host tests with the
  raw words of that cut, renders and ARM build only): the rows, `match` and the other readers follow the list offered now after 800 ms. An EPR list is hidden
  while the SPR offers are not the ones it was read with (`not asked`), but stays when only the K2's own cable identity changed (the last attach of a
  charger test, behind a legacy unit). `PEAK` and `Now offering` are gone from Link.
  **Check:** the UGREEN 65W under a load until it cuts: rows `20V 2.5A` and `5-21V 2.35A`, `match` have_ma 2500 and src_max_w 50; the full list again when the
  power is back. A Hard Reset inline: the rows do not flicker. Baseus 140W, 5 A identity, units pd,scp: after the run the 28 V row is still there, beside a 3 A list.
- **A K2 with a dual-role laptop behind it fights the laptop when it is plugged into a charger** 2026-12-30, 48 V K2, 1.4.3-810, ThinkPad (17EF:A5B2)
  on the bottom port, K2 moved from the UGREEN 65W to an Anker A120M with the laptop's cable left in: off the charger the laptop became the source (5 V, 15 W)
  and the K2 its sink, with a contract and the attach questions. On the A120M the K2 kept its Rd and answered the offers beside the laptop: 7 Hard Resets
  from the source and 5 Requests of ours without GoodCRC in 8.9 s, VBUS pulsing at 1 s, until a far Request was heard ("Sink downstream"). Then
  20 V 3.25 A for the laptop as normal. A K2 that is attached before the laptop is plugged in does not fight. **Left:** see the far sink from the first Hard Reset
  behind an unanswered Request, when the source before was the device behind the K2.
- **A K2 detached by `pd detach` stays deaf when it goes inline** 2026-12-30, 48 V K2, 1.4.3-810, UGREEN 65W and a ThinkPad: the detach keeps the CC path
  open until `pd attach`, and that is refused inline. The laptop took 20 V 2.8 A, `state` said `inline` (by the load) with `pd_valid` false and
  `source-never-offered`, and no PD message was logged. Laptop off, `pd attach`, laptop on: contract and offers read. **Left:** close the path
  for listening (no Rd) once a far sink is seen while detached; the CC switches must not disturb the contract that runs.
- **PD_REREAD ops 1 and 10 ran into a charger test** (2026-12-30): now Busy while a run or tool owns the ports, as the header says.
  **Check:** `source-info --read` during a Medium run answers Busy and the run ends as without it.
- **The `K2_LAB=1` image does not fit** 2026-12-30, main be5e88fe: 4372 B over (`make gate K2_LAB=1` and `make hard-gate` fail on it). The shell and the
  lab words cost about 25 KB, so by the sizes 1.4.3-649 was too big for it already. **Left:** leave Device twins out of that image, as the
  self-test image does.
- **perf-check compares with the baseline of 1.4.3-482** 2026-12-30, 48 V K2: with the hot list refreshed the checks read, against 1.4.3-649:
  `pd_codec` 27856 cycles (-9.9 %), `pd_sink` 45101 (-6.9 %), `result_rows` -12.0 %, `fc_proto` -12.4 %, `sweep_sum` -11.8 %, `fmt_line` -5.7 %,
  `adc_poll` +4.3 % (182 cycles), `fc_classify` +2.2 %, `ufcs_codec` +1.2 %, `power_calc` +1.1 %. The same instruction counts
  as on 1.4.3-649; the extra comes in steps of about 184 cycles, one 32 B line read past the zero-wait window: in `ufcs_codec` and `power_calc` a table
  now lies across two lines, `one_euro` runs one more line of its check body, `fc_classify` reads one more line of the check's own vectors (about 400
  of its 581 cycles are not explained by that), `adc_poll` is one step with no extra line found. 8 B alignment of `bucket`, `raw_to_ma`, `adc::poll`
  and `frame_crc` changed none of them. `lfs_read` follows the state of the file
  system: 54159 and 86067 cycles on the same image. **Left:** a new baseline.
- **A spoofed SOP' identity reply is lost on one I2C NACK, so an EPR entry fails** 2026-12-15, Baseus 140W, Deep with
  EPR 50V 5A spoof: one `[EMK] SOP' identity reply ... FAILED`, a NAK on the FIFO write (3 of 373 replies). Retry
  (2e3c03a9) and then a back-off (k2/sop-retry2: 300 us, then 600 us, three NAKs give up, log `[FUSB302] SOP' TX FIFO
  write NAK`) are built; the back-off is not verified on hardware. The cause of the NAKs is not known: 4 of 7 fell
  within 1 ms of a received Soft_Reset; on builds from cf40b653 2.3/h against 0.11/h before (2 events). I2C speed
  stays (user 2026-12-15). A change touches the CHARGER_QUIRKS conflict rows (Request within 24-30 ms; the SOP'
  Discover Identity must reach the cable). 2026-12-29 (1.4.3-605): 4 Deep runs with
  the spoof, no `FAILED`, `nack=0`. **Left:** count FUSB `nack=` deltas over the next Deep runs and revisit the
  margin if the rate stays high. **Check:** repeated Baseus 140W Deep runs with the spoof show no `identity reply ...
  FAILED`, every EPR entry ends in EPR caps; OnePlus 120W `pd attach` + Link Reset & re-read x3 and NOVOO 100W +
  e-marked cable `[EMARK]` unchanged.
- **Charger-test Results version and Charger header hero follow Link** The Results headline and Charger header are
  fixed and seen 2026-12-04 (5ed052e7, cbaec1eb; 1.3.0-888, Baseus 140W). **Left:** the card, `ct_start.py` /
  `k2_remote` summaries and the web still derived PD3.0 for a run that only heard the EPR list (the card had no
  EPR-list bit; Evidence flags were full).
- **`emarker spoof status` unanswered once after a fast-charge scan** Open unexplained event, about 1 in 20,000
  commands: one reply missing within 1 s, the next one answered. Seen 2026-12-24 (soak test 45), 2026-12-25
  (1.4.3-492, a `ping`, K2 idle at 5 V, loop gaps 4 ms, no queue drop), 2026-12-28 (1.4.3-500, 36 V K2, Baseus 140W,
  one PD Spec status poll about 165 s in; worst loop gap 5 ms, no restart). Both early cases were the first reads
  after a longer tool run. 200,000 pings over one link and 25,000 with a new link each time lost none. **Left:**
  explain it.
- **A flash entry lost the K2 from USB** 2026-12-22, 36 V K2 behind three hubs, `flash --auto-dfu`, once: the app
  detached, the kernel said `connect-debounce failed`, the bootloader never enumerated. Nothing was erased (backup had
  not started); needs a replug. 12 minutes earlier a backup read failed with `Read chunk length 24 != expected 40` and
  passed on retry. Not diagnosed; 95e30ab8 covers a bootloader that did enumerate, not this. **Left:** a second
  occurrence with the kernel log.
- **Medium charger test: QC3 9 V "voltage not reached at 5.10 V" once on the NOVOO 100W** 2026-12-19, mixed soak seed
  1221, 1.4.2-1175, 36 V K2: 1 of 12 QC3 runs. No race found in the K2 code (2026-12-24): the charger never entered
  QC3 (VBUS stayed at 5.10 V, not 5.00 to 5.02 V), so pulses could not move it; a second fresh handshake failed the
  same way; FCP and AFC had ended "unsupported" on that attach; the next attach was normal. **Left:** find out on the
  charger whether a unit that finds FCP silent and VBUS at 5.10 V recovers with a new attach before QC3, and only then
  add a rule. Repeat Medium QC3 on the NOVOO and read D+/D- around the step.
- **The VOOC family's PD-silent attach acks the caps when the OPPO identity is on** VOOC units no longer wear the
  OnePlus identity (d8c9bfc8, babff112), verified 2026-12-29 on the OnePlus 120W (1.4.3-605-babff112). FUSB302
  AUTO_CRC is one bit for every SOP type, so an emulated cable cannot answer SOP' without also GoodCRCing the caps;
  the two ways out (Request the caps, or switch Auto-CRC around the cable question) change what goes on the wire and
  need a rerun of the CHARGER_QUIRKS conflict rows. **Left:** an identity the user armed in Tools stays armed through
  every Legacy unit, VOOC included, and would ack a PD source's caps the same way.
- **CDC port re-enumerated during a perf_gate run, no reboot** 2026-12-15, 1.4.2-933-cf40b653 selftest image, no
  charger: the CDC came back as `/dev/ttyACM1` without a K2 reset (uptime continuous) while `tools/perf_gate.py` had
  `/dev/ttyACM0` open; a `k2_stream record` of another session may have held the port (not checked). Not reproduced in
  more than 12 later perf_gate runs. The perf_gate hang is fixed (aac4886b). **Left:** the re-enumeration is not
  explained.
- **FH22 140W PD Spec: EPR entry varies run to run** (2026-12-09, not investigated). The charger enters EPR on some
  runs and not on others, and the verdicts vary (30P/7F vs 32P/5F). Because of it the "same as saved run" dedupe is
  not hit on hardware. 2026-12-29 (1.4.3-605, EPR 50V 5A identity): every run entered EPR (3 full PD Spec, 4 Deep runs).
  **Left:** if it comes back, find out why EPR entry varies.
- **Standalone e-marker reads fail (`SOP' RETRYFAIL`) on several `Ra`-on-`CC2` cables despite a GPIO/register sequence
  verified on hardware** (2026-12-06). Seen with INJOINIC 240W, Hagibis 240W, White Baseus 240W, Canon USB 3.2 and
  CONVPOWER 240W alone on `action emarker`; the same cable answers when the charger powers VCONN through the
  passthrough. Tried without success: Rp 80/180/330 uA, Rd on the TX line, PB15 boost, PB13 high, 300 ms VCONN wait.
  VCONN was 3.04 V on CC2. Working theory: the K2's VCONN arrives too low through the PC14/PC15 switch; misses are
  mostly the worn bottom receptacle's contact (JOINSOON read on try 53 while wiggled). A retry that keeps reading
  ("Reading. Wiggle cable", BACK stops) is built (d494eca9) and read JOINSOON and CONVPOWER on 76b88944; two bugs
  found there were fixed after. A charger plugged in during a retry is not noticed until BACK. Details in
  `docs/hardware/PORTS.md`.
  **Left:** logic analyzer or scope capture on CC1/CC2 during a read that works and one that fails. Then verify the
  retry fixes: JOINSOON 240W alone in the bottom port, Read cable, wiggle, keys stay live; re-test CONVPOWER.
- **OnePlus 15 inline, 2026-11-29** (Baseus 140W, K2 top plug, EPR cable, OP15 with a dead battery). The Baseus sent
  Hard Resets when the phone asked for PPS 8.7 V 5 A, then held VBUS off until a replug. The later missing SOP' query
  was the worn bottom receptacle CC contact. Three fixes are in 21f92a36 (loop guard Hard Reset inline, spoof Auto-CRC
  before the inline latch, crossed-CC hint): the spoof fix is verified on 1.3.0-612; the loop guard was not
  re-triggered and the crossed hint not reproducible.
  **Left:** explain the FUSB I2C counter jump (nackfail 0 to 184) at the first attach.
- **UI QA leftovers 2026-11-26** (1.3.0-128). After a flash mid-contract the Link page said the source never offered
  PD at 19.7 V and `pd-rescan` did not recover the caps. The wording is now "No PD offers seen" (e96dc4b4,
  host-tested). The grey rail title cells stay by user decision (2026-12-13).
  **Left:** recover the caps with `pd-rescan`. Also check the new wording on a K2.
- **Unexplained software reset on 1.2.0-438** (2026-11-25, K2 on USB only). The K2 reset (flags 0x14000000, cause SW)
  around `press ok` on Saved cables during a remote walk; a repeat did not reset. Cause unknown. The fault report now
  survives the reset and prints at the next boot as `[BOOT] the last reset was a CPU fault:` (verified 2026-12-24,
  1.4.3-379 and 380). SW reset flags without that line mean the reboot chord, remote `reboot` or DFU.
  **Left:** watched: keep a recording running during QA walks and read the boot log after a recurrence.
- **A Done battery run was measuring again, unasked** (2026-11-25, run 6). Ended by the end rule, then found resumed
  with 2 gaps and +888 s. It fits a `reopen()` (Continue) plus a cold-boot resume, or two reopens. Two hazards are
  fixed and verified 2026-12-24 (parked cursor taking the next OK pair 25998a55; warm checkpoint of a Done run
  resuming fdfa74db).
  **Left:** find which press or command reopened it: that record's `gap_s` and last curve points (`battery read 6
  --json`), or the `[BATT]` log of a recurrence.
- **Inline sniffer misses frames, Diag latches on them** (2026-11-24; Baseus 140W to cable to K2 to OnePlus 15, PPS up
  to 9.5 V 5 A). Misses were mostly charger-side frames (about 36 of 520 vs 8 of 235 phone messages), not CPU: the
  FUSB302 did not decode the far end's frame. With the K2 at the charger end it latched CC2 and saw no PD at all.
  Built: the receiver moves to the other CC line when VBUS is up and nothing decodes (d5972123, 5841d8a5, not
  verified), Diag counts a capture gap instead of NoAccept / NoPsRdy / NoGoodCrc (a6dbe27a, 4d8e5f90, not verified),
  the trace stamp clamp is fixed (283a9661, verified 2026-12-24). On 2026-12-28 (UGREEN 65W, phone on PPS near 9 V,
  2.3 A) 66 Requests had no miss.
  **Left:** test K2 at the charger with the cable behind it (both plug flips at both ends must decode PPS Requests; if
  nothing on either line, suspect the receiver setup) and a phone above 3 A. For misses: scope or second sniffer on CC
  at the K2.
- **Inline: the charger's 5 A offer varies per attach** (2026-11-24, Baseus 140W, cable between it and the K2). 7 caps
  lists offered 3 A and 10 offered 20 V 5 A / PPS 5 A with no change of cable; the phone took 5 A every time it was
  offered.
  **Left:** find the cause. First suspect: the charger's cable read through the passive K2 path.
- **PPS collapses on the splitter at no load (`pps-off-at-no-load`, suspected)** (2026-11-10). Anker 2-way splitter
  behind the Baseus 140W: every PPS Request is Accepted, then VBUS falls to about 2 V at 0 mA with no PS_RDY; an
  OnePlus 15 on the same port charges on PPS. Ruled out: the RDO contents, identity, the contract it starts from. The
  row now ends as skip "needs load" (96a798d). A lab `pd request N ... --over-load` for a passive far sink exists
  (e38c42c, 2a010ae), neither checked on hardware.
  **Left:** find the cause: splitter to K2 to the USB light (~390 mA), `pd-reread --pin 2 --no-run`, then `pd request
  6 --mv 5500 --ma 2000 --confirm --over-load`. Holds: no load is the trigger (and the rule may be narrowed).
  Collapses: look at what else the phone does (Request timing).
- **After that release the whole PD run failed "no PD after re-attach" at 5.10 V** (2026-11-10, UGREEN Nexode Air 65W
  top plug). After re-read, abort, `pd release`, `pd-reread --pin 0 --no-run`: 0 pass / 25 fail, VBUS 5.10 V the whole
  run, the source never saw the re-attach (VBUS never dropped). Cause unknown (checked 2026-12-23).
  **Left:** run the same lab sequence on a K2, then a clean replug run to decide whether the K2 was left in a bad
  state.
- **Stale Rd marker** (2026-11-09). A bare unplug after a self-powered run left `/rd.rec` and the next plain boot
  showed Rd. Host-powered boots never read the marker, and a `.noinit` SRAM canary now guards a cold boot (6fe5019,
  host tests). A hub-powered boot without HID stays covered only by the downstream gates and the foreign-evidence
  latch.
  **Left:** measure whether the canary survives the comeback's ~165 ms dark (else use a boot counter): (a) CUKTECH 6 A
  planned re-attach still comes back with Rd from the first instruction; (b) unplug after a self-powered run, wait 10
  s, plug into HID only: `k2_remote bootinfo` shows no Rd (no PDWN bits).
- **Self-powered source loss at the legacy -> PD boundary** (2026-11-09, Apple PD 2.0, step 16/49 on 091e80e). VBUS
  went away and the run stopped until a replug; cause unproven. Since 1e3b67b a self-powered run comes back by itself.
  **Left:** arm a trigger-frozen Black Box capture on VBUS loss (`pd_trace.py captures`), re-run the Apple charger
  self-powered, read what the K2 sent in the last 500 ms; then fix or add a CHARGER_QUIRKS pattern.
- **PD Spec hardware fixes** Built 2026-11-28 (7fe65936 1174ed29 78bea90a 0d10be48 8f8c46c4): cable-refused run,
  remote START as device START, unplug frees the line. Not reproduced: a warm `--cable vendor:2` run that stopped
  "VBUS over the limit" before the Hard Reset family; a stop now logs `[PDSPEC] overV site= ph= vbus= limit= cable=`.
  **Left:** watch for it; check on the Xiaomi 55 W bank `pd-spec start --confirm --cable vendor:2` warm (top port),
  `--cable epr` with the real EPR cable (bottom port), and a contract after an unplug mid-run and replug without a
  reboot.
- **A direct large PPS step-down of a running contract: 21 V to 13 V aborts at the +10 % overvoltage guard**
  (`HW_TEST_PROCEDURES.md`, T02; seen 2026-11-02). 2026-12-23: does not reproduce on the Baseus 140W, UGREEN 65W or
  Anker 65W, including a Trigger page PPS edit 20.00 to 12.98 V; the chargers that aborted are not here. **Left:**
  watch for it; check the on-device Trigger steps and the bottom port.
- **Pixel replug behaviour after Identify** Listed as not verified; `HW_TEST_PROCEDURES.md` says the same (PID 4EE1).
  Area: `pd_link`, `pd_identify`. **Left:** replug a Pixel after Identify and record what happens.

## Features to build or finish

- **PD chargers are asked every question that returns information** (2026-12-30, k2/source-info; built, not verified on hardware). PD 3,
  the K2's own contract, never inline, one try each, behind the questions asked before; image +2484 B.
  - Every attach that asks Get_Source_Cap_Extended: Get_Source_Info (maximum, present and reported power, DPS) and Get_Status.
  - An Alert of the charger is logged by type and answered with one Get_Status, at most one a second; only logged during a charger
    test, PD Spec, PD Stress or a twin run.
  - A Medium or Deep charger test and `k2_remote source-info --read` also ask Get_Battery_Cap and Get_Battery_Status (first battery, only when the
    charger reports one), Get_Country_Codes and Get_Country_Info (first code).
  - `k2_remote source-info` [`--json`] shows each question as answered, no answer, not supported, rejected or not asked.
  - Web Charger page, "Charger answers" (2026-12-30, k2/msg-web; built, not verified on a real K2): power now and maximum, DPS yes / no / not
    reported, what limits it; then every PD and UFCS question with its outcome, fields and raw bytes. ASK AGAIN has the K2 ask everything
    (off while a sink is inline or the K2 is asking, refused while a test or tool runs, each with the reason). The page reads the K2 when the attach or an
    answer changes (three requests), never on a timer; with the firmware log off it can miss an Alert's new Status: READ ANSWERS reads it.
    Not on the page, no remote command carries them: PPS_Status, Manufacturer_Info, the source's Revision, the raw extended capabilities.
  The K2 pages: next entry. Security_Request (GET_DIGESTS) is not sent: its bytes are in the USB Type-C Authentication specification, not in USB PD.
  **Anker A120M, 48 V K2, 1.4.3-810, 2026-12-30:** Get_Source_Info is Not_Supported, before and after its vendor exchange, so its DPS flag
  cannot be read; Get_Status answers (no temperature, power status 0x02 = limited by the cable's current, 0x00 with the 5 A spoof), Get_Revision
  says PD 3.2, Get_Country_Codes is Not_Supported. 24 Light STARTs: no Hard Reset. Light 12.6 to 13.0 s and Medium 53.5 and 59.7 s, before
  12.2 to 14.4 and 55.3 to 56.6; same rows, but for its 4.5 V PPS step, which fails at random on every build (13 of 31 runs on 1.4.3-649,
  8 of 36 on 1.4.3-794, a pass at 1 A counted too).
  **Baseus 140W (2717:0000), 48 V K2, 1.4.3-810, 2026-12-30:** Get_Source_Info and Get_Country_Codes are Not_Supported, Get_Status answers without a
  temperature. 4 Light, 3 Medium, 2 Deep: the same rows and verdicts as before the new messages, 5.8 (first 7.4), 28.9 to 29.4 and 45.3 s.
  **UGREEN 65W (2FE6:0000), the same K2 and day:** the first charger here that answers Get_Source_Info: maximum 65 W, present 65 W, managed port,
  DPS yes, SIDO2 maximum 60 W and guaranteed 40 W, the same with a 3 A and a 5 A cable; no temperature in Status; its UFCS temperatures stay at 25 C.
  3 Light, 2 Medium, 1 Deep: every row passes, 9.9 to 11.0, 33.6 to 34.4 and 51.5 s. A ThinkPad through the K2 at 46 to 52 W for 39 minutes: no
  smaller list, no Alert, no reset.
  **A real cut, UGREEN 65W, 1.4.3-834, 2026-12-30:** a ThinkPad inline at 60 W for 20 minutes, the charger warm from an hour before it. Then one new list, no Alert,
  no reset: 20 V 3.25 A to 2.5 A, PPS 21 V 3 A to 2.35 A, the rest as before; Accept 12 ms and PS_RDY 60 ms after it. The header showed `50W, up to 65W`.
  The laptop went on at 2.63 to 2.77 A on its 2.5 A contract, Home flagged it as over. Its dock left the USB bus 40 ms after the PS_RDY, so the log line and the
  pop-up have no recorded proof. The Anker A120M: 22 minutes at 51 W, no cut.
  **Check:** a PD 2.0 charger, a power bank with a battery count; the pop-up and its log line at a cut; the power
  coming back while the K2 saw the cut on the same attach.
  **The same evening, the K2 alone on the still warm UGREEN:** Source_Info max 65, present 50, the page `50W, up to 65W`, `DPS`, `Power 50W of 65W`. It had held
  50 W for the 17 minutes at 55 W after the cut. About 7 minutes after the laptop came off it sent a new list by itself (20 V 3 A, PPS 21 V 3 A, no Alert), then
  Source_Info present 65; the header went to `63W`. No "back" line: this attach began with the cut, so it saw no fall.
  Web: open Charger with the A120M attached: Power not supported, Status "Limited by the cable's current" (gone with the 5 A spoof), the same
  as `source-info` and `ufcs info`; ASK AGAIN keeps the contract; inline the button is off; a charger test on the page's own poll is not slower.
  Record the log, attach, `source-info`, then `source-info --read`: every question ends as one of the five, no Hard Reset, the contract stays. A120M: 24
  charger-test STARTs without `Hard reset received`, and under a load that heats it one `[PD] Alert from the source` line with one
  `[PD] Status` behind it and `limited_by` set. Light, Medium and Deep before and after on one charger: the same rows, verdicts and levels.
- **The charger's answers on the K2 pages, and the power-cut pop-up** (2026-12-30, k2/msg-pages). Built, **not verified** (host tests and renders
  only), image +3192 B. No message is sent for it.
  - Charger header `45W, up to 65W` while the power now is below the maximum; `DPS` at the right of that row only when Source_Info carries the flag; a `Limit` row
    (`45W, hot`, `45W, shared`, `45W, low input`, `cable 3A`) only with a reason. Details: one row per answered item, PD and UFCS. Log: one row per
    question asked (answered, no answer, not supported, refused). A charger without these answers shows the same pixels as before.
  - `pd::PowerCut` (host-tested) follows Source_Info's present power, the best fixed level of the list, and the limit bits of Status within one
    attach. A list that changes within 3 s of the attach, a vendor exchange, a Refresh or a change of the K2's cable identity is the new
    normal; charger test, PD Spec, PD Stress and twin runs start it over. PPS and AVS changes never count. A Status or Source_Info heard first during the cut (the K2 only listens to a laptop and its charger),
    a dual-role device's own source list and an EPR list with a missed chunk do not disturb it.
  - Pop-up `Charger cut to 45W: hot` (no reason when none is known) once per attach and level, and one `[PD] charger power cut` line; the
    return of the power is logged only.
  **Check:** A120M under a load until it cuts: one pop-up, one log line, header and Limit row; cooled down, both go without a second pop-up.
  The same charger: Scan protocols, spoof on and off, a charger test, a re-attach: no pop-up. A shared-port charger with a second device
  plugged in: `Charger cut to`. Baseus 140W, UGREEN 65W: the pages look as before. Heartbeat `stack_free` as before.
- **UFCS: every question a sink may ask** (d687f9c6, 5aa2532b, 5e84c091; moved behind the rows in a72ea16d, 16f9776e, 00a130cd). Get_Source_Info, Get_Device_Info,
  Get_Cable_Info, Get_Error_Info, Config_Watchdog (1000 ms, the default) and Verify_Request (random, not checked), each once, only when the
  UFCS unit's rows are done and the source is back at 5 V, before the exit. Medium: the four information ones. Deep: all six. Light: none.
  A session held by hand or by `fc trigger` asks nothing by itself: `k2_remote.py ufcs info --ask` (the four), `--more` (all). 20 ms of quiet
  before each. One `[UFCS]` line per answer; `k2_remote.py --json ufcs info` tells answered, accepted, refused, no-answer, cut and not-asked
  apart. A run that ends (stop, load, loop) asks nothing more and sends the Exit at once (d92c5f72). A question in the air at a session's end
  is closed as cut; answers of an earlier charger are not given out (a831c437). Time added: Medium 0.17 s answered or refused, 0.44 s silent; Deep 0.24 to 1.25 s (host model).
  **Hardware, Anker A120M, 2026-12-30, the build that asked during the rows:** about 34 sessions, one Light run lost its UFCS row: 1 ms
  behind our ACK of Source_Information we sent Get_Device_Info; the source ACKed it, sent `AA460903AD` three times (its last message again
  without length and payload, CRC good), then Soft_Reset. The K2 ended the session at once as "no response" and cut VBUS for 1.4 s: a fault
  of its own (a72ea16d), also possible without a question. 18 sessions without questions the same day had no failure. In 4 sessions
  Get_Source_Info or Get_Error_Info got no answer, no harm. Deep: Config_Watchdog accepted, Verify_Request refused "not supported",
  exit acked after 4 ms.
  **The build that asks behind the rows, A120M, 48 V K2, 1.4.3-840, night of 2026-12-30:** 639 runs in 13 hours (256 Light, 255 Medium, 128 Deep), no
  restart. All 383 Medium and Deep runs kept every UFCS and QC2 row; Source, Device and Error_Information answered in all, Get_Cable_Info refused; Deep:
  Config_Watchdog accepted, Verify_Request refused. One Light run lost its UFCS row, with no question in it (see Current bugs). The A120M part is verified.
  Not sent: Detect_Cable_Info, Start_Cable_Detect, End_Cable_Detect (the reference does not show that the session and the output stay as
  they are), Sink_Information and its extended form (answers, not questions), Test Request (a test mode).
  **Check:** Baseus FH22 or 140W: the same rows and verdicts as before; Source_Information within 100 mV of the meter. `fc trigger ufcs --volts 5`, then
  `ufcs info --ask` and `--more`: the session holds.
  The K2 pages and the web Charger page show them (see the entries above). Get_Cable_Info goes to the source's address; the reference names the cable chip.
- **Cable resistance with the WITRN CT003 load** (`k2/cable-kelvin`). Built, not verified on the page itself. Numbers > Lines
  recognises the load by its 5 ohm and shows `Cable 91mOhm V55 G36` (total, VBUS leg, GND leg) in the Result row; after the
  button the value stays 8 s in grey under `Last`. The same from `k2_remote.py cable-r` and the web Lines page. No menu,
  no grade, no drive on any line; remote 0x50 stays retired. Wiring and safety: `docs/hardware/K2.md` section 7.
  Bench 2026-12-30, 48 V K2 (INA237), 5 V supply, state readings before the page existed:
  80 Gbps cable 58 and 58.6 mOhm; Anker 240 W 1.5 m 91 mOhm, with the CT003 plug turned over 89.7 and 89.8 mOhm (GND
  leg 32-36). (VBUS - D+) / I was 4.93 to 4.95 ohm each time. The far-end tap is on CC2, turned over on CC1; the other CC
  line then floats near 1.45 V.
  **Check:** (1) Lines open, press the button for 5-10 s with each cable, both ways round: the row matches the numbers
  above within 2 mOhm, no value in the first half second, then `Last`. (2) A poor cable and A-to-C cables: none measured
  yet. (3) A phone at 5 V about 1 A inline: never `Cable`. (4) A known resistor or a four-wire meter as the reference.
  **Known limits:** D+ from 450 to 750 mV is refused (a phone's 0.6 V looks the same), so a cable of about 440 to 750 mOhm
  shows no value. The split leaves in the CC line's idle offset (0-2 mV, so up to 2 mOhm).

- **SCP high power under load** (after 1.5.0): 20 V 5 A and 11 V 6 A with the user's cable and load kit.
- **PD Spec: check keys, result matrix, new checks** (user 2026-12-10). Keys, ids, the v7 record with the matrix and
  the web page by key are built and verified 2026-12-11 (cd92814d, 77dd1be5, aa4dc646, 89472e6e). Step size,
  direction, offer consistency after resets and the PDP checks exist as P35, P55, R50/R80 and C20-C50.
  **Left:** (5) the K2 matrix view (Results opens on a dot matrix, 3-character keys by PDO columns, a footer naming
  the cell), the K2 Results still shows the check grid. New checks: Type-C Rp current vs the 5 V offer; a 10-20 s hold
  for drift; Get_Status and Get_Source_Cap_Extended answered in time or Not_Supported; Soft Reset at a raised level
  (Accept, offers again, no VBUS drop); an invalid request gets a Reject.
- **PD Spec self-powered: survive the reset and resume the skipped checks** (2026-11-29, user: "We'll need run resume
  later"). A charger-powered K2 skips the Hard Reset, Detach, keep-alive and warm START cable re-attach checks because
  cutting VBUS reboots it.
  **Left:** save run state to flash before the cut, come back through boot, finish the cut check and resume the rest
  (PD Stress reboot budget and resume is the pattern, `docs/features/PD_SPEC_CHECK.md`).
- **Ripple viewer, on the K2 and on the web page** (user 2026-11-11: both views, fast and slow time scales). The
  fast-scale web card and shell are built (14fad2fc, 9b73416d), partly verified 2026-12-24 (ripple page at 9/15/20 V,
  PA1 23-52 mVpp; ripple-cal refused with "VBUS moved only 3 mV"; web card not tried).
  **Left:** slow scales (10 ms to 10 s, INA226 VBUS in `power::fast_begin` mode) are not built: fast mode changes the
  setup the PD judgements read and freezes the current, so it needs a hardware proof first. Check the web card. The
  PA1 factor is still open.
- **Low-power level API and lab op** (from the experiment ladder). Wanted: a `k2::lowpower` module with `enter(Level)`
  / `leave()` restoring clocks, peripheral clocks, FUSB302 POWER, INA226, LCD and USB; `k2_remote power-level N
  [--hold S]` and `--steps`; per level document what still works, marked derived or measured. Uses to pick from:
  power-bank auto-off tests, duty-cycled logging, standby. Not for riding through a VBUS dark.
  **Left:** build it. Check: `make gate`; each level entered and left 3 times with the meter reading the measured
  table (+-10 %), USB and display back, PD contract held where claimed.

  Measured draw on the HID port at 5 V (inline meter, 2026-11-09):
  - Level 0, full speed (240 MHz), panel on: 0.58 W (~114 mA)
  - Level 1, panel off: 0.38 W
  - Level 2, HCLK /512 on the PLL: 0.076 W
  - Level 3, HICK /512, PLL and HEXT off: 0.053 W
  - Level 4, peripheral clocks off too: 0.051 W
  - Level 5, FUSB302 POWER=0x01 and INA226 power-down too: 0.038 W (~7.5 mA)
- **Who's attached: one survey owner, run on Refresh** (decided 2026-11-09 user: active queries only on Refresh;
  exceptions: the once-per-attach Discover SVIDs and, since 2026-11-23, the auto read). Built: pd::Survey and Details
  page (98bd8e9, 2930f1b, c9b9de5, 50a2078), auto read on attach (k2/auto-read; partly verified 2026-12-24,
  1.4.3-419-30b05689, 48 V K2, UGREEN 65W), wake on the Charger overview (k2/wake-page, k2/wake-any; dual-role ports are
  no longer auto-woken, see the role-isolated DRP item).
  **Left:** the Cable field only checks the sniffed e-marker, no VCONN read. The auto read may be refused during the
  wake's own re-read ([SURVEY] wire refused).
  Hardware, survey: Baseus 140W, CUKTECH 10, Apple, HID connected: no TX before Refresh; every row Got or a named status
  after it; one message in flight, no VBUS dark; a Xiaomi 6 A chain still completes. Auto read: load behind stops it; a
  charger test started mid-read aborts it.
  Wake: after a K2 reboot with a PD charger asleep on the top port, open the Charger overview: one Waking charger, one
  read. Baseus 100W bank idle: wakes, 6 PDOs; empty port: one toast, no repeated Rd; no second toast after the ~30 s
  release; replug within 15 s: one more wake; Reset & re-read on a K2-owned contract with the bank: Hard Reset (ask
  first if inline), wake within ~2 s.
- **Ripple: calibrate PA1, then show it** (the capture works; its scale is unknown). Seen 2026-11-09, HID power only:
  512 samples, mid-scale ~2056 counts, floor 44-47 counts p-p at every rate. That included mux settling (-33 / +16
  counts); the page now skips four samples and calls 10 counts the floor. The noise without settling is still
  unmeasured.
  Built: calibration tool k2_remote.py ripple-cal, procedure T31 in docs/dev/HW_TEST_PROCEDURES.md (9b73416d,
  host-tested on simulated signals), and the stats module and page. The page says "PA1" in pin millivolts until
  calibrated.
  **Left:** run T31 on the TOPADRE 65W at 20 V unloaded (burst-mode-ripple-at-20v), then on a second level. Step 4: a
  ripple figure per fixed PDO row in the charger test, taken after the level settles, in journal and card as information
  (no pass/fail until a threshold is agreed).
  Validate: TOPADRE 20 V p-p within 20 % of the INA's swing, HID-only reads "PA1 < floor", a charger-test card shows a
  ripple figure per fixed PDO.
- **More vendor protocols: Motorola, Richtek, QC3.5, vendor names** (555bc5fb, ea0546ca, 3d9af525, 0502605e, review
  fixes a4a8473d, 355d8a9e, 5baf6dc7, 1cd33a23, 35d14a48). Built; the no-vendor path verified 2026-12-24,
  1.4.3-457-8c11ffec, 48 V K2, UGREEN 65W. No charger listing 0x22B8 or 0x29CF, and no QC3.5 charger, has been on the
  bench.
  **Left:** OPPO probe (lab build): the 0x22D9801F form of the login header is in oppo::Config but no command selects
  it.
  Hardware: Motorola 68 W or 125 W charger: one [PD] SVID 22B8 line, rating on the Link page, 5 V held; with the key,
  login ok and the new list. Richtek: [PD] SVID 29CF: login ok and the new list. QC3.5: lab command qc3+ tier confirm
  (after qc3 set 6000 confirm) names its power.
- **Device twins model SPR AVS, EPR fixed and EPR AVS, plus an AVS-after-PPS caution** (user 2026-12-21; k2/twin-avs-epr
  bd27a198..b678706b, review fixes to efd047b8). Built, record v5; partly verified 2026-12-24, 1.4.3-419-30b05689, 48 V
  K2 (AVS after PPS note).
  **Left:** no passive EPR sink-caps sniff; Compat takes no lone AVS Request for a sink stand-in; the K2 shows the
  caution on the detail page only.
  Two-K2 and EPR hardware (charger with PPS, SPR AVS, EPR on K2-A inline, K2-B at the end, 5 A / 50 V cable; record both
  with k2_stream record --k2 <id>; docs/features/DEVICE_TWIN.md 5 and 10 C): twin show lists EPR PDOs; twin run N
  --confirm Granted, EPR entered first, 5 V back; above the ceiling (36 V INA226, 48 V INA237) Skipped; no EPR level on
  a 3 A or unread cable; twin learn sniff stores the Request and kind; no reboot. Identify alone on a 140 W laptop:
  stores EPR words, chunk request within 15 ms of chunk 0.
- **Charger-test Results without notes** (2026-12-10, k2/results-order 7429aada, 30b89e5a; host tests). Built: K2
  Results keep only SOURCE rebalanced and SV cap; a handover reboot shows "Rebooted in the handover" in red on Results,
  card head and web report.
  **Left:** the web dashboard's live Results summary has no handover outcome in its results reply but the dark charger
  (041d85b3), so no warning for a handover reboot until the card is saved.
  Hardware: a Deep run on an OnePlus or Huawei charger shows no QC/OEM/OPPO/SCP rows on Results or the saved card,
  k2_remote still reports them; a resumed run whose handover took the K2 down past its budget shows the red line.
  "Handover fault" is not reachable (no runner path sets it).
- **PD Spec rule checks per PD revision R2.0-R3.3** (2026-12-09, k2/pdspec-revs; docs/features/PD_SPEC_RULES.md). Built
  with the revision claim line; Baseus 140W "Claim R3.2" seen 2026-12-23, 1.4.3-254-27daa7c1, 36 V K2.
  **Left:** the EPR AVS maximum voltage against the top EPR fixed PDO (R3.2 3.2.5.3) is not judged (noted as later).
  Hardware: a run on an R3.0 / R3.1 charger (Anker IQ3), a header-only charger (no Revision answer), an EPR charger
  answering R3.0 or not at all: the Results claim line and Claim row toast; a stored header-only card reads its strict
  bits as notes and matches the web page.
- **One charger, several PDO lists: results tagged by list, START warns on a change** Built 2026-11-29
  (`k2/card-lists`, 76bb1c05 .. e71d9105): a card is a group of up to 3 lists per charger id, START warns on a changed
  list, Delete removes one list. Seen 2026-12-23: `cards list` shows every list, the web one lead row. Listed open:
  non-lead lists' results cannot be opened on the device or in the web; a charger that never gives its id gets no
  warning; an OEM spoof is compared only with its own last list, or the plain one. **Left:** decide or build those;
  check on K2 a second load on the other port (two lists, Notes), the START warning (Cancel, Start anyway) and delete
  of one list.
- **Tools > PD Spec: its own tool, off the Deep preset** Built 2026-11-28 (52816df8 .. 09d8bde1, cleanup eb580505
  eafa7cc4 8057e39d). Seen 2026-12-23 (UGREEN 65W): Review, run to 5 V with no reboot, 72 checks, cell detail, PD SPEC
  card section, `stack_free` 3200. Noted then: provisional picks for the user to review (R3.3 rules in Caps, Lab
  family names, no Families page, grouping B, min / elapsed / max for keep-alive and reset rows, Notes as Noted
  cells); follow-ups: `ShareRecord::kBuffer` could shrink, per-check detail and a Caps / group sub-screen, the Running
  ladder, CC / D+ cells on Waiting, a Pending / Unverified count. **Left:** user review of the picks and what remains
  of the follow-ups; check on K2 the waiting screen and that a self-powered K2 reads START dim.
- **Research docs: re-check decoded values (2026-11-28, user)** `docs/research/` notes carry values decoded by older,
  buggy decoders. Example: oneplus-22d9.md read the OPPO cable VDO 0x80082A40 as 30 V, but max VBUS 01b is deprecated
  and means 20 V, so 20 V 5 A. **Left:** re-decode every raw value in the notes with the current decoders and fix the
  prose.
- **Draw protocol: damage boxes** Built (`k2/draw-protocol`, 2bbd1d70..59c33604): fields, Home qty digits and
  `kit::Ladder` send only changed pixels (-9.5 % px in scripted runs). Listed next, in order: rail slots, Home zoned
  cells, ListView row diff, charger-test Running fields, coverage-aware erase on page switch, landscape. **Left:**
  those steps; check that Home, Detail and a Running Deep run show no stale glyph fragments.
- **OPPO VOOC / Warp** Stays "needs load": the PA8 burst was reproduced (`k2::load`), up to 489 mA at 5 V
  (2026-12-22), but the adapter clock is missing. **Left:** a rising-edge clock input on PB0/EXTI0 (PA7 and PB0 both
  floating), and a passive phone sniff (`lab sniff arm`, `tools/vooc_edges.py`); not verified.

## Ideas

- **QC4 / QC4+ / QC5 detection by what the charger answers** (2026-12-23, user question). Now: a label only, from the Discover Identity VID 0x05C6 plus a PPS
  range (`report_card::qc_label`); a certified charger that reports its maker's own VID never gets it. Public charger-chip notes (NXP AN12139 and the
  TEA19051BT data sheet) define QC4 as PD 3.0 + PPS + QC4 VDMs and QC4+ as that plus QC2 and QC3; the VDMs let the sink read the connector and adapter
  temperatures. Steps: (1) look for SVID 0x05C6 in the Discover SVIDs answer too (assumed, not confirmed, that a QC4 charger lists it; the run notes it since 804553d3; the card bit and the QC4 / QC4+ split are not done), keep it on the card like OPPO's
  (`kSrcOppoSvid`), and say QC4+ only when QC2 / QC3 answered as well; (2) capture a Snapdragon phone inline on a certified QC4+ charger to get the VDM header and commands (nothing
  sent by the K2); (3) then ask for the temperatures ourselves, never inline. Without a charger that answers, "likely" at most. Needs: a certified QC4+ / QC5 charger, a Snapdragon phone.
- **Charger profiler** (HV) Step through every advertised PDO, record settling time, steady-state voltage error and ripple (PA1
  capture), return to 5 V, show a pass / warn / fail card per PDO. The charger test and PD Spec cover most of this.
- **Flash levers not taken yet**: in the assembly outliner, shared epilogues that move `sp` (about 400 B) and literal loads in a piece
  (about 100 B): both would weaken what the link's check can prove. Taken
  2026-12-29 (-224 B): the digit loops share `dec_digits` / `hex4` (-176 B), `Recorder`'s constructor is one copy (-48 B).
  Nothing to take in `LinesPage::paint_verdict`, the lambdas of `Fs::list` and `packstore::Store::each` and
  `Ui::build_menu` / `build_base`: each inlined piece is there once. `Fuse` and `Frozen` are cleared or copied in one
  place each. Measured and dropped: a helper for the Fact rows' `begin` calls in `result_layout` (-16 B),
  `sra-max-scalarization-size-Osize` 32 / 128 on the cold objects (+316 / +188 B), `gfx_text` with packed arguments
  (+312 B). The clears left in `EngineState` are one `memset` call each.
- **A shorter `make gate`** The two gates were split and cut in k2/gate-diet ([dev/TESTING.md](dev/TESTING.md#the-two-gates)):
  quick -54 %, full -34 % in instructions from cold, with the sanitizer pass on the wide sweeps. Left alone: the serial LTO link, the second link of a cold build, the slowest
  browser files. Coverage gap: a seeded-fault run left `pdspec/engine.cpp` (up/down cells, keep-alive phase) and the
  `dpsniff.cpp` start guard with faults no test catches.
- **SCP rows at the reported current, Huawei 100W (user Q3 b, 2026-12-17)** The 10 V 45W and 11 V 44.6W rows are built
  and verified 2026-12-19 (1.4.2-1149-115a305f). Which SCP register names the power limit is unknown: 0x90/0x91 read
  F8 00 on this unit and an equal pair 0x94-0x99 on the other SCP chargers on record (CUKTECH, UGREEN 65W, Baseus
  140W, Anker IQ4, TOPADRE); no decode fits all of them and the 100 W label, so nothing is read from them. **Left:**
  find the register.
- **Screenshots as a lighter format** (later, user 2026-12-05). Screenshots are always allowed now.
  **Left:** revisit the capture as a lighter format (ASCII or run-length text frames instead of images) for the shell,
  logs and QA diffs.
- **Cable-identity relay, inline** (2026-11-29, user: "for later"). The Xiaomi 55W bank (VID 2B01) raises PPS 5-11 V
  from 3 A to 5 A on the cable identity alone. An opt-in inline mode would keep the K2 answering SOP' while a phone
  negotiates with the charger. Open points: a second e-marker collides; 5 A needs a 5 A cable; whether the K2 passes
  VCONN; it breaks the inline do-not-disturb rule (opt-in with warning).
  **Left:** first step: K2 on the bank's top port, Xiaomi 6A spoof armed, OnePlus on a non-e-marked cable, low
  current: does the phone see and request the 5 A offer?
- **Firmware size: 3.1 KB back after the Motorola, Richtek and OPPO chains** (k2/size2-1224, fd549367..0d9bb39e;
  verified 2026-12-25, 1.4.3-482-5bf16675, 48 V K2, UGREEN 65W: 625 of 625 mixed tests).
  **Left:** unmeasured lever: std::clamp<int> is a call with three references at 25 sites; by value it is a few
  instructions.
  Still to verify: a PD request and a Hard Reset (ask first if inline), a Xiaomi and a Motorola login, a QC trigger, a
  PD Spec run, the cable list, the e-marker page, the charger test's Results; make perf-check.
- **Flash store timing, bench, interrupts during the wait, zero-wait CRCs** (2026-12-12, k2/io-speed ad9d58a9, a18e2e73,
  1e9fd8fb, d984a035, ae6f5c38, a83942a4, f32a6617). Built: erase/program timing in debug lcd, debug flash bench-half /
  bench-word / irq (off at boot), CRC tables in zero-wait. Partly verified 2026-12-24, 1.4.3-419-30b05689: debug lcd
  erases 18, erase_ms 561, prog_ms 53, lost_ms 530.
  **Left:** run the M1, M3, M4, M5 measurements of docs/research/io-speedups.md section 9 (needs a K2_DIAG_CMDS=1 build
  since 2026-12-29: `debug flash` is not in the shipping image; record with k2_stream first; bench-word last, once; M4 only if tools/isr_bank2_scan.py prints no hits). They decide whether to take word
  programming and interrupts during erase.
- **Backlight strobe alarm** Listed as not built: PA8 is the test load and the backlight is the PB7 PWM. **Left:**
  decide whether to build it on the PB7 PWM or drop the row.
- **"PD Compat." toggle** Planned, not built. **Left:** decide what it should do, or drop it.
- **Apple battery level and model, charger serial** Planned (`pd_vdm`). **Left:** not built.
- **WebHID timeline viewer** Planned. **Left:** not built.

## Parked

The PD Limiter (`K2_PDLIMIT=1`, user decision 2026-12-13) and PD Stress (`K2_PDSTRESS=1`) are not in the default build.

- **PD Limit: open items** (2026-11-26). The PD Limiter is parked and gated out of the default build (`K2_PDLIMIT=0`,
  user decision 2026-12-13). Fixes in bcf3b23e: Cut choice persists (verified 1.3.0-211); landscape strike-through,
  Confirm + Cut layout and the armed log label are host-tested only.
  **Left:** (a) `k2_remote` rotation setter; (b) under a 15 V limit the laptop holds 15.13 V at 0 mA, no hint on
  screen; (e) Black Box grouping unchecked. Also check the host-tested fixes on a K2.
- **PD limiter at 5 V: the sink re-requests every ~207 ms** (2026-11-25). PD Limiter is parked and gated out of the
  default build (`K2_PDLIMIT=0`, user decision 2026-12-13). Only the 5 V limit loops, with a laptop; a camera battery
  charger held a 5 V limit. Traces suggest the sink's own policy on a 15 W vSafe5V-only list, not our fault.
  **Left:** compare the charger's raw PDO1 bits with ours (the trace prints only decoded flags).
- **PD limiter gives up when the sink requests a 0 mA object** (2026-11-24, 100 W charger to K2 to power bank). PD
  Limiter is parked and gated out of the default build (`K2_PDLIMIT=0`, user decision 2026-12-13). The forged list now
  ends before the first object over the limit (44fd2cd3, ca9ccdd2; host tests only).
  **Left:** why this sink prefers 20 V / 0 A over 15 V; check the fix on a K2 with a limiter build.
- **PD limiter follow-ups** (2026-11-24, review, not fixed). Limiter parked and gated out of the default build
  (`K2_PDLIMIT=0`, user decision 2026-12-13). (a) A Negotiating or Pending timeout falls back to Armed silently while
  the sink runs an unlimited contract until the next real list. (b) The 20-list budget `kLimMaxInjections` spans
  replugs, so a long session ends the limit ("too many lists"). (c) After a give-up nothing on the UI says Off is
  needed. (d) A warm K2 reset while the sink holds a forged list forgets it (RAM only), so only a replug helps. (e)
  Shell off does not report a reset it could not send (read the `[UI] link reset` log line).
  **Left:** all five, if the limiter comes back.
- **PD limit pick did not apply on a live contract** (2026-11-23, Anker 100W to K2 to phone). A level picked with the
  phone already in a contract needed a replug. Fixed in k2/pd-limit-fixes (reset first, unseeded arm, sniffer cleared
  on detach), host tests only; cause not proven. PD Limiter is parked (`K2_PDLIMIT=0`, 2026-12-13).
  **Check:** on a limiter build, arm 15 W from the picker with the phone attached, OK twice: it applies without a
  replug.
- **PD Stress "softreset" unplugs the charger** (2026-11-12, Xiaomi 20K bank). The sink's soft-reset wait now counts
  as in flight, so the TX goes out and Rd stays (bcc533f9, host-tested). The PD Stress build passes the gate since
  d0629093.
  **Check:** on a `K2_PDSTRESS=1` build, run the softreset sequence on the Xiaomi 20K bank: VBUS stays up, and the
  Black Box shows the Soft_Reset TX and the new caps.
- **PD Stress did not release Rd at its end** (open since before 2026-11-11). Every end of a run now releases through
  `PdStressSession::on_finish` (`set_run_owner(false)`, `rd_for_run(false)`). On hardware 2026-11-12 (1.0.0-651) still
  broken for a run started from a pd-reread: the re-read's Rd is a sink operation (`[REREAD] attach taken over`), so
  `rd_for_run(false)` does nothing and Rd stays 30 s at 5 V until `[PD] Contract released`.
  **Left:** release the taken-over Rd at run end. Check: `k2_remote pd-reread`, start a PD Stress run, finish one and
  cancel one; CC1/CC2 show no K2 Rd and the log has `[PD] Run start over: Rd off`. Needs a `K2_PDSTRESS=1` build.
- **Tools menu updates, PD Limit 4-step wizard & Black Box reader compaction** Built 2026-11-25
  (`k2/pd-limit-wizard`). Seen 2026-12-23: Tools order and labels in 4 rotations (the Black Box page was later
  removed; PD Limit is off in the default build). **Check:** the PD Limit wizard in a `K2_PDLIMIT=1` build.
- **PD limit: voltage, then its current** Built 2026-11-24 (`k2/ui-noicons`, limfix 7013ecd1, cb187260, ea4fa660).
  Seen 2026-11-24 (077dd1d9, 100 W inline, `k2_remote pd-limit`): each voltage forged the list and the sink
  re-requested inside it. **Check:** the UI picker on a `K2_PDLIMIT=1` build (65 W, 100 W PPS, SPR AVS; arm 15V/3.25A,
  check the forged list and Request); `pd-limit off` sends the inline Hard Reset while a forged list is held (limfix;
  ask before it).
- **PD limiter** Built (`k2/pd-limiter` and limfix): `k2_remote.py pd-limit`, per-tech limits, `/lim.rec` comeback;
  parked out of the default build (`K2_PDLIMIT=0`, 2026-12-13, user decision). The 2026-11-23 hardware test failed and
  the fix was not re-tested. **Check:** in a `K2_PDLIMIT=1` build: (1) bus-powered inline Fixed/PPS/AVS cap triggers
  Hard Reset, survives the VBUS cut via `/lim.rec`, clamps on re-attach (`[LIM] comeback boot`); (2) a self-powered K2
  scrubs `/lim.rec` after 5 s; (3) PPS 5-11 V and SPR AVS 15 V/20 V caps clamp Requests; (4) `active_caps()` still
  reports the charger's list. Ask before the Hard Reset.
- **PD Stress page** Built (`k2/pdstress-ui`, off in the default build). Seen 2026-11-12 (Anker IQ4): checks (1)-(8)
  pass, no reboot; (9) host-covered. **Left:** `k2_remote pd-stress saved` (needs new remote ops); UI notes to review:
  Rej / Wait, Out of band, Reboots column shows no values; Results paints `0 issues` amber; Save/Discard focus lands
  in the empty label column; a P1 cancelled at 12 of 16 transitions reads `clean`; the Tools row on a passive K2 reads
  `NO PD` in red.

## Removed or decided against

- **224 KB SRAM through the EOPB0 option byte** (decided against 2026-12-13, user): no option byte is ever
  written; flash access protection shares the block. The memory study found placement, not window size, limits speed
  (docs/hardware/K2.md section 5, docs/research/hw-memory.md).
- **K2 DRIVE mass storage** (1.4, 9b037db8; user: never used). The USB Link modes lose Drive; a stored Drive mode
  boots as HID + shell and the record is rewritten. The saved log stays reachable: `k2_remote.py store read-log`
  (STORE op 8) and the web K2 page's SAVED LOG button (6482ddb5).
- **Cable R, the passive cable resistance meter** (1.4, a9d57286; user: drop). Page, Kelvin mode, remote CABLE_R 0x50
  (reserved, answers UnknownCmd), web panel, the rail R estimate (slot shows PK A now), the Connection R chip and the
  two-point Home drop (DROP is sag-only). The e-marker read stays. The CT003 load reading above is separate and new.
