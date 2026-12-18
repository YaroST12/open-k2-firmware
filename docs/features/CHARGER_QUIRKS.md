# Charger quirks log

Evidence log of how real chargers behave where a strict sink trips over them, and what the firmware does about each pattern.

Updated 2026-12-13: prose pass. 2026-12-15: PD constraints table; Guard column (checked by `tools/check_quirk_guards.py` in `make gate`). 2026-12-15: the Deep step walk and its guard cells are back (Sweep step setting restored); coarse PPS steps fail PD Spec P35. 2026-12-15: `extra-apdo-on-get-source-cap`. 2026-12-16: `pps-withdrawn-after-timeout`, Baseus Blade H1 HD 20K bank. 2026-12-17: `qc3plus-steps-per-burst`, `no-load-output-floor`, Huawei 100W USB-C and USB-A. 2026-12-17: `ra-on-the-cable-cc`, Xiaomi 120W USB-A; its handling (the identity dropped for the run)

This is a log of evidence, not a quirks table. The firmware recognises **behaviour patterns** at runtime (like a real
USB sink would) and never keys a fix on VID:PID. Each entry names the pattern, the evidence and what changed (if
anything). Add to it whenever a run needs a retry, a reset or a workaround. Each entry states the evidence it rests on: date, build, setup and the measured values.

Patterns so far (names used below):

| Pattern | What the source does | Current handling | Guard |
|---|---|---|---|
| `slow-vbus-ramp` | VBUS takes > 0.6 s to reach vSafe5V after Rd appears. **Not seen on any charger so far**: the C135 reading of 2026-11-03 was the 128-sample VBUS average (~2.5 s) lagging a real step. The C135 switches VBUS on ~190 ms after Rd | START waits for VBUS (5 s, 10 s attached), then for the Source_Capabilities (below). Source_Capabilities prove VBUS, so the PD engine sends Request PDO 1 on the caps with no VBUS gate (`start_request_blockers`). The wait loop calls `fusb302::attach_scan()` because it never returns to `poll()`. Black Box marks `start-request` and `start-wait` show what happened | `tests/test_pd_ccmode.cpp: start_vbus_wait_is_ready_on_arrival_and_times_out, start_requests_pdo1_once_without_a_vbus_gate`; `tests/test_fusb302_scan.cpp: test_start_wait_loop_attaches_and_requests_without_poll`; rerun: Lenovo C135, charger-test START |
| `late-source-caps` | Source_Capabilities arrive a few hundred ms after VBUS (C135: ~670 ms after Rd; spec tTypeCSinkWaitCap 310-620 ms) | START keeps waiting after VBUS is up until the caps are valid, or until 2 s of PD silence after VBUS up (a non-PD source then proceeds without caps) (`pd::VbusWait`, `kStartCapsWaitMs`). The confirmation proposal is taken after the wait, so the caps are in it | `tests/test_pd_ccmode.cpp: start_vbus_wait_holds_for_late_caps`; rerun: Lenovo C135, charger-test START |
| `silent-sink-output-off` | Switches its output off (VBUS to 0 and staying there) when the sink stays PD-silent in a Legacy attach. Only a PD attach brings it back (GaN3 65W) | Legacy units are skipped as `PdOnly` ("PD only (output off)"), the K2 re-attaches in PD mode and the Pd unit runs. Host-tested, not yet on hardware | `tests/test_charger_test.cpp: test_silent_sink_output_off_skips_legacy_units_and_runs_pd`; rerun: GaN3 65W, charger test with QC2 + PD |
| `oppo-identity-no-vbus` | With the K2's OPPO cable identity on (Ra mode), Rp shows but VBUS stays under vSafe5V min (a PD port that will not power that cable; reasoned from the 20 s "blocked by PD" waits, no capture yet) | The VOOC family's attach ends after 2 s of Rp with VBUS under 4.75 V (`kOppoNoVbusMs`). The family's rows skip `NoVbusOppo` "no VBUS with OPPO cable" (cell "no VBUS"), with no Rd-cycle retry on that attach (coordinator decision 2026-12-08, host-tested, not verified on hardware) | `tests/test_charger_test.cpp: test_oppo_identity_without_vbus_skips_the_vooc_family_at_once` |
| `ra-on-the-cable-cc` | A cable carries the source's one CC wire (a USB-A port's A-to-C cable, or a C-to-C cable on the bottom receptacle). Wire on CC1: the Ra mode puts its Ra on it and its Rd on the dead CC2, the source sees an Ra and no Rd and never offers. Every attach scan reads the Rp over the Ra on CC1 and nothing on CC2 (`sw=3:1/- -> none`); VBUS stays up when the port latched on at an earlier attach. Xiaomi 120W USB-A, 2026-12-17: every Ra-mode PD unit failed "no PD after re-attach". Wire on CC2: the source cannot see the Ra (no VCONN pin through a cable), so the identity reaches nobody | The driver names it once per arming (`fusb302::ra_one_wire`): CC1 after `emkra::kUnderRaMs` (500 ms) of scans with the Rp on CC1 alone (`[EMKRA] source on CC1 under the Ra`); CC2 when attached there with the ADC's CC1 under 40 mV for 500 ms, judged on fresh readings only (`[EMKRA] source on CC2`). A CC1 that read alive once under the arming (a plug: Baseus 140W top plug reads 552 mV) is never judged one-wire. The driver changes nothing on the lines. The charger test (user 2026-12-17) then drops the identity for the run: Ra, forced line and spoof off, the run's Rd stays, the attach wait starts again on the live wire (`[TEST] SPOOF off: one-wire cable on CC<n>`). No later unit arms it again (Pd, VOOC's OnePlus identity, the Deep cable check: `CableSkip::OneWire`; a cable check read under way ends with that word). Limits come from the source's list with the cable unread; modes the 0x2717 chain unlocked run at their offered level. Card: guard `one-wire`, not spoofed, "one-wire, not readable"; header "SPOOF off: one-wire cable". A pinned self-powered K2 only logs a warning. The START guard (`raguard::classify`) cannot judge it once VBUS is up | `tests/test_fusb302_scan.cpp: test_a_one_cc_cable_on_the_ra_line_is_named_once_and_nothing_moves, test_a_one_cc_cable_on_the_rd_line_is_named_on_cc2, test_a_direct_plug_is_never_a_one_wire_cable, test_a_plug_whose_cc1_goes_quiet_is_not_a_one_wire_cable, test_a_one_cc_cable_attaches_on_cc1_once_the_identity_is_off, test_a_level_from_before_the_arming_does_not_veto_cc2, test_the_identity_off_on_cc2_keeps_the_attach`; `tests/test_ui_charger_test.cpp: test_a_one_wire_cable_drops_the_identity_for_the_run`; `tests/test_charger_test.cpp: test_a_one_wire_cable_restarts_the_pd_attach_wait, test_mi_mode_over_a_one_wire_cable_runs_at_the_offered_level, test_a_one_wire_cable_ends_the_cable_check_read`; rerun: Xiaomi 120W USB-A + its cable in both orientations with the EPR and the Xiaomi 6A identity; Baseus 140W C port with the EPR identity (top plug: the identity stays) |
| `silent-sink-reset` | Hard-resets when the sink stops GoodCRC-ing its Source_Capabilities | The sink re-requests PDO1 automatically after a hard reset. START acts as a sink while waiting (`pd::VbusWait` holds the START wait while the sink negotiates, see `double-request-on-start` and `acked-caps-without-request`) | `tests/test_pd_sink.cpp: hard_reset_flags_a_resume_and_pdo1_restores_5v`; `tests/test_fusb302_scan.cpp: test_held_trigger_still_resumes_after_a_source_hard_reset`; `tests/test_pd_ccmode.cpp: start_vbus_wait_holds_while_the_start_request_is_in_flight`; rerun: Lenovo C135, charger-test START |
| `double-request-on-start` | Not a charger quirk: two K2 requesters on the same caps. UGREEN X865, 2026-11-04: the START's Request id 0 was pending (TXSENT) when the START wait ended, the run preview refused, `rd_for_run(false)` released the sink and `begin_abort` sent Request id 1 12 ms later. Result: TX timeout, sink aborting, two Accept/PS_RDY pairs, "START did not start a run" | Pd mode has exactly one owner of the Request. `pd::VbusWait` holds the START wait while the sink is Requesting/Transition/Aborting (`kStartContractWaitMs`, 3 s bound), and `Sink::release` with a PDO 1 Request in flight only clears `held` and sends nothing | `tests/test_pd_ccmode.cpp: start_vbus_wait_holds_while_the_start_request_is_in_flight`; `tests/test_pd_sink.cpp: release_with_pdo1_in_flight_sends_nothing`; rerun: UGREEN X865, charger-test START with a refused preview |
| `avs-after-skedb` | Lists its SPR AVS APDO (0xE...) only after the sink answered its Get_Sink_Cap_Extended with a Sink_Capabilities_Extended that declares AVS + PPS. After the first caps and our Request, the source sends Get_Sink_Cap, then Get_Sink_Cap_Extended on its own (6 ms after our Sink_Capabilities), and re-sends Source_Capabilities with the extra PDO ~15 ms after our SKEDB. Silence or Not_Supported leaves the list one PDO short | The Pd-mode sink answers Get_Sink_Cap with Sink_Capabilities and Get_Sink_Cap_Extended with a spec SKEDB, Sink Modes 0x23 (bit 5 AVS, bit 0 PPS, bit 1 VBUS powered), the default (`pd::SinkCapExtMode::Skedb`). The longer list arrives ~350 ms after the first one, so the PD rows are re-planned from the list in hand when the 5 V contract settles | `tests/test_pd_sink.cpp: skedb_declares_avs_and_pps, get_sink_cap_ext_is_answered_with_the_skedb_by_default, skedb_answer_is_one_chunk, caps_after_skedb_marks_a_reannounce`; `tests/test_charger_test.cpp: test_pd_plan_follows_a_list_that_grows_during_the_attach`; rerun: UGREEN X865, charger test PD (SPR AVS row listed) |
| `no-psrdy-on-downstep` | Accepts a lower PPS voltage with no load but never sends PS_RDY (VBUS drains ~2 V/s) | PPS/AVS steps go upward first. A down-step counts as ready once VBUS is at or below the target band (no Hard Reset). VBUS stuck high still times out at 4 s | `tests/test_pd_sink.cpp: pps_downstep_without_ps_rdy_is_ready_once_vbus_settles, pps_downstep_stuck_high_still_hard_resets`; upward-first order: none, no runner code or test found; rerun: Lenovo C135, PPS 3.3 V from 5 V |
| `reannounce-after-reset` | Re-sends an identical Source_Capabilities after a hard reset | The run continues on identical PDO words | `tests/test_charger_test.cpp: test_reannounced_identical_caps_are_not_a_change`; rerun: Lenovo C135, charger test PD rows |
| `src-reset-after-pps` | Sends unsolicited caps then a Hard Reset after a few PPS low-voltage steps, and may then stay dark | The sink rides through via auto re-request. A source that is dark is "source lost" (not "offers changed"): the row fails and the run waits up to 10 s (`kRecoverMs`) for it: a source back in time is followed, one still dark ends the run as source lost. Root cause unknown | `tests/test_charger_test.cpp: test_dark_source_that_returns_is_not_a_change, test_dark_source_that_never_returns_is_source_lost`; rerun: Baseus 140W, charger test PPS rows |
| `latch-off-low-pps` | Accepts a PPS/AVS step below 5 V (C135: 3.3 V) at no load, stops regulating, and VBUS decays to 0, with no PS_RDY and no Hard Reset. Either it latches until a mains replug (C135 on 09f8571) or it **cuts and recovers**: the source returns by itself ~3.3 s after the cut with its own Hard Reset when the sink does not send one (C135 on 474449f, Black Box capture) | The run schedules every programmable step below 5 V LAST of the entire run (after the legacy groups, with a PD re-attach: Rd off, VBUS dark, Rd on, caps, PDO 1; no caps = rows fail "no PD after re-attach"). If VBUS is dark and does not return within 10 s, the row fails as "source shut off (needs replug)" and the run ends Done (not Stopped). Nothing is skipped that could still run. A row cut below 85 % of its target is recorded "VBUS cut, source recovered" (`Reason::CutRecovered`) and not retried. The runner waits for valid caps (bounded, `kCapsReturnMs`) before the next PD row, so a source that comes back is not mistaken for a latched one | `tests/test_charger_test.cpp: test_low_programmable_rows_are_planned_last, test_latch_off_at_the_low_step_ends_done_with_a_reason, test_cut_that_recovers_on_its_own_is_recorded_as_such, test_latch_off_that_returns_is_not_shut_off`; rerun: Lenovo C135, charger test with PPS 3.3 V |
| `usb-a-cuts-on-low-dpdm` | A USB-A port drops VBUS to ~2-2.5 V for ~4 s when D+/D- are held near 0 V for about a second or more (SCP detect, VOOC listen, VIVO). Brief lows (FCP, AFC, QC handshakes) do not trigger it. An A-to-C cable's Rp is fed from VBUS, so CC vanishes with the output and returns (a new attach session) ~80 ms after VBUS is back at 5 V. CUKTECH 120W USB-A, 2026-11-07, VOOC row | The row fails as "source lost", and Releasing waits for vSafe5V (`recover_`). A new attach session within `kSagAdoptMs` (5 s) of that recovery is adopted in the next Baseline/legacy row when VBUS is at vSafe5V. It is waited for (bounded) while VBUS is 1 V up to there, and still ends the run as Lost under 1 V or past the window. PD units are not covered | `tests/test_charger_test.cpp: test_usb_a_midrow_session_opens_the_adopt_window, test_usb_a_sag_dip_under_1v_inside_the_window_waits, test_usb_a_sag_tail_with_dead_or_low_vbus_is_still_lost`; rerun: CUKTECH 120W USB-A, charger test FCP + VOOC |
| `auto-off-no-load` | Output switches off, or falls back to plain 5 V with no negotiation, when no current is drawn (power banks). USB-A case: the port idles at ~2.3 V (PPCJB-10A0 A1). USB-C case: VBUS 5.14 V and Rp up within ~1 s of Rd, but no Source_Capabilities, D+/D- shorted (DCP), no legacy handshake, and the output goes off after ~25 s (Qoovi 20W 10k) | None in firmware (the K2 draws ~0 mA). Test with the bank's trickle/low-current mode on, else park until a load is available | none: no firmware handling (the K2 draws ~0 mA); a load is needed |
| `usb-a-no-load-auto-off` | A USB-A port, K2 HID-powered so nothing draws current: VBUS ~3-6 s at 5.1 V, then cut below 4 V for ~0.5-1 s, repeated, with no PD. The Rp behind an A-to-C cable is fed from VBUS, so its CC level sweeps the sink band as VBUS collapses (CUKTECH 10 GaN 120W A port) | `pd::Link`: a cut (VBUS < 4.75 V within 3 s of being up) is neither proof nor evidence of a sink. The inline quiet window pauses through it, a far Rd counts only while VBUS is up, and clearing waits 2 s after a pause. Current and Requests still latch. Charger test (2026-11-15): a legacy row that would fail on a 5 V-only cut (VBUS under 3 V for 0.2-2 s, back at vSafe5V) is asked again (up to three times, each after a clean comeback). A row whose last retry is cut too reads Skip "port cuts without load", and a real failure keeps failing (`docs/features/CHARGER_TEST_FLOW.md`). The 5 V gates see the cut too (2026-11-16): a reading of 1-4.75 V is a fall, not a stuck port. So the first Baseline, the START preflight (`ct_start.py`, the UI confirmation) and the Releasing window wait for the comeback (up to the retry count), and the cut's first falling sample no longer ends the run in "5V release failed". VBUS stuck above the release level, or not back within the window, still stops. Host-tested (`tests/test_pd_link.cpp`, `tests/test_charger_test.cpp`: the first cut in every 100 ms of the first 2 s), hardware check pending | `tests/test_pd_link.cpp: test_an_auto_off_port_clears_a_held_latch, test_a_far_rd_with_vbus_up_through_the_cuts_never_latches, test_after_a_cut_the_sink_gets_time_to_show_itself`; `tests/test_charger_test.cpp: test_cut_in_the_row_then_a_clean_retry_passes, test_every_retry_cut_is_a_skip_not_a_fail, test_a_cut_in_the_first_baseline_waits_for_the_comeback, test_a_baseline_dip_that_does_not_come_back_still_stops`; rerun: CUKTECH 120W USB-A, K2 on HID power, charger test QC2 |
| `usb-a-sink-probe-pulse` | A USB-A port with no sink pulses VBUS: ~140 ms at 5.14 V, then ~190 ms down to ~0.35 V, a ~330 ms period, with no PD and an Rp on the cable's one CC wire. Any Rd holds VBUS at 5.14 V (Xiaomi 120W A port, 2026-12-17). A reading every ~300 ms aliases it to ~1.5 s up, ~1.6 s down. Home repaints at every flip | `pd::VbusPulse` (`k2/pd/vbus_pulse.hpp`, fed every UI tick): 3 falls from 4.5 V or more to under 1 V, each within 1.2 s of the last, latch the train; 1.5 s with no fall ends it (`[PWR] VBUS pulses with no sink` / `over`). The slow auto-off cut (`usb-a-no-load-auto-off`, 3-6 s) stays outside. While latched, the START (also PD Spec and the resume) presents Rd and waits on any phase, with no VCONN e-marker scan. The Review confirm window keeps one VBUS state through the flips: on 1.4.2-1109 it closed at each flip, every OK opened it again, and `ct_start` got no run and no reason. Review shows `Port pulses. START wakes it` in place of a flickering `no source`. A spoofed cable identity on a latched train opens the START's cable warning (band `USB-A port`, "USB-A has no e-marker. The spoof won't apply.", footer `Skip spoof on USB-A`; choices `Start anyway` / `Start, skip spoof`) before anything is armed, and logs `[TEST] spoof refused: VBUS pulses, a USB-A port (N ms period)`; `ct_start` exits 6 with that line (`--cable off` runs). `Start anyway` records a cable reading overruled; the one-wire fallback (`ra-on-the-cable-cc`) stays the backstop. Home holds one Idle screen while latched (rows `Port pulses` / Diag `No sink`, CC and D+/D- boxes `n/a`, no `NO VBUS` pill): on the host, 0 px over 10 periods of the measured train (924,804 px before). A confirm window that a changed reading closes logs `[TEST] confirm refused: the reading changed (slot N)`. Host-tested, hardware check pending | `tests/test_vbus_pulse.cpp: the_measured_train_latches_within_a_second_and_holds, the_slow_auto_off_cut_is_not_a_train, unplugs_and_replugs_are_not_a_train`; `tests/test_pd_ccmode.cpp: start_scan_only_on_a_dead_line`; `tests/test_ui_charger_test.cpp: test_start_on_a_pulsing_port_presents_rd, test_spoof_on_a_pulsing_port_warns`; `tests/test_home_model.cpp: test_pulsing_port_mode`; `tests/test_ui_perf.cpp: test_pulsing_port_paints`; `tests/test_ct_start.py: test_a_pulsing_usb_a_port_names_itself_on_the_guard_refusal`; rerun: Xiaomi 120W USB-A port, K2 passive (no `pd attach`), `ct_start --level medium` |
| `output-capped-below-advertised` | A PPS / AVS range advertises a top it cannot deliver with no load: the output climbs, then holds at one level (Baseus FH22: ~19.4 V of a 21 V PPS; on the FH22 the mechanism is `pps-folds-to-fixed-20v`, not a ramp that stalls, superseded 2026-11-10). The Accept and PS_RDY arrive, the contract is live, and VBUS never enters the band | The step is recorded Fail with `Reason::Capped` ("capped below target", `measured_mv` = the ceiling) instead of a plain timeout, and the chain goes on (the lower levels already passed; later ranges and rows still run). Capped = VBUS above 5.5 V and steady (within 1 %, at least 100 mV) for 5 s (`kCappedPlateauMs`), or equal within 1 % to the highest level a passed PD row measured. The Results chip reads amber (Partial) and its footer says "caps 19.4V of 21V". The Detail page reads CAPPED and "Reached 3.3-19.4V of 21V" | `tests/test_charger_test.cpp: test_capped_pps_top_is_recorded_and_the_chain_goes_on, test_a_capped_row_does_not_wait_the_full_timeout, test_a_pps_stuck_at_5v_is_a_timeout_not_capped`; rerun: Baseus FH22 100W, charger test PPS rows |
| `pps-folds-to-fixed-20v` | Any programmable request of 20 V or more (PPS 20-21 V, also fixed 20 V) lands on the source's fixed-20 V setpoint below 20 V. The highest level it delivers sits just under 20 V (Baseus FH22, 2026-11-10, aebb430: PPS 19.95 V -> 19.86 V peak, >= 20.0 V -> 19.42 V; Accept + PS_RDY and a 21 V contract every time) | Same as `output-capped-below-advertised`: the 21 V rows end `Capped` (19.42 V of 21 V), and fixed 20 V passes inside +-5 %. The verdict hides the ~19.86 V peak. Since 2026-11-16 the deep sweep shows it: the sweep row (PPS and SPR AVS) and the fixed PPS / AVS rows on the folded side read **CAUTION** ("folds to 19.4V above 19.9V"), the kit's partial verdict, counted like Capped, neither pass nor fail (FH22, 1.0.2-128: PDO7 AVS 9-20 V peak 19815 mV at 19900 mV, fold 19418 mV from 20000 mV; the same on PDO6 PPS; the fixed "spr-avs 20000 mV -> 19428 mV" row). Detection is by signature, not VID:PID: the charger-test deep sweep and the PD Spec SPT.6 sweeps (`prog_track.hpp`) report the first request where the settled level drops by more than 50 mV on a move up (fold) or the request-to-level offset jumps by more than 150 mV (track break): "folds back to 19.40 V from 20.0 V" | `tests/test_charger_test.cpp: test_a_fold_the_sweep_finds_is_a_caution_on_the_apdos_rows, test_a_fold_never_softens_a_capped_row, test_sweep_depth_200_catches_the_fh22_fold_and_locates_it, test_an_overshoot_at_a_20mv_point_is_not_a_fold`; rerun: Baseus FH22 100W, Deep charger test PPS sweep |
| `early-ps-rdy` | PS_RDY arrives long before VBUS is in the requested band: the output is still slewing for over a second (Baseus FH22, 2026-11-10: a 15 -> 19 V step read `ready` at 14.3 V) | Rows wait for VBUS in the band, not for PS_RDY alone. A lab sweep or step walk must wait for VBUS to settle, not for `ready`. Since 2026-11-11 the row also notes it: PS_RDY with VBUS outside the row's band sets `TimingFlag::PsRdyOutOfBand` (`[CT] ps_rdy` log line, `evidence.ps_rdy` in the remote status). No verdict reads it. Host-tested, hardware check pending | `tests/test_charger_test.cpp: test_ps_rdy_out_of_band_is_noted_and_never_judged, test_ps_rdy_late_is_noted_and_never_judged`; rerun: Baseus FH22 100W, charger test 15 -&gt; 19 V PPS |
| `late-ps-rdy-small-pps-step` | On a small PPS step (100 or 500 mV) VBUS is inside vPpsNew within 2-9 ms of the Accept, but PS_RDY comes 29.7-32.8 ms after it (worst per pass), past tPpsSrcTransSmall (25 ms) plus the K2's 2 ms wire allowance. 20 mV steps peak at 22.0-25.5 ms, inside it. Slams (3.3 <-> 11 V) send PS_RDY at 92-102 ms, inside tPpsSrcTransLarge. Anker IQ4, 2026-11-15, PD Spec Check: judged then at the bare 25 ms, 20 and 23 fails of 248 moves; PD Stress `ppssteps` saw PS_RDY up to 45 ms. UGREEN Nexode Air 65 W, 2026-12-09, 970a5ed1: only the 500 mV steps miss, 23 of 24 and 61 of 64 moves on its two PPS APDOs, worst 31.4 ms; 100 mV steps peak at 25.0-25.1 ms, 20 mV at 22.6-23.4 ms; its AVS steps stay inside their limit | None needed in the charger test (rows wait for VBUS in the band, not PS_RDY). The PD Spec Check notes it in `pps_rdy_spec` (P61) since 2026-12-12, and `pps_ps_rdy` (P60) follows the compliance test's 325 ms + 2 ms on small steps (earlier runs failed P60). **Confirmed by the PD trace** (2026-11-15, e9e4cd73, full run score 24, `pps_ps_rdy` 12 fails, worst 32.7 ms): of 254 PPS Accept-to-PS_RDY intervals timed from the received frames (median 19.3 ms, p90 25.7 ms), 15 stay over 27 ms after subtracting the poll latency bound (at most 2.8 ms), the worst small steps 53-58 ms. The K2 times from the Accept, under 1 ms before the GoodCRC edge the spec uses, so the reading is conservative. The fold check (`pps_track`) passes clean on the same run (worst 1 mV against a 70 mV limit) | `tests/test_pdspec_engine.cpp: pps_ps_rdy_wire_allowance`; rerun: Anker IQ4, PD Spec Check PPS |
| `pps-output-creep` | PPS output creeps up 20-36 mV for ~2 s after each small step: one level held 13039..13075 mV, the next 13063..13079, and so on (13.00 -> 13.10 V in 20 mV Requests, 2026-11-10; Accept + PS_RDY every time). Single 20 mV steps are not resolvable (a move reads from <= 0 to ~+36 mV), but the 5-step total is (~95 mV) | The step walk is judged by total + trend (`Runner::walk_step`): the 5-step total must be 100 +- 20 mV and the least-squares slope over the six levels 10..30 mV/step. Only a single move of 40 mV or more (coarse rounding) fails at once. The per-step "move <= 0" rule once failed a good source "steps ignored". Each level is the mean of the last `kWalkSteadyWindowMs` of samples (2026-11-11), not one sample. The walk passed on hardware 2026-11-10 (CUKTECH C1, IQ4; ROADMAP). The window mean is host-tested, hardware check pending | `tests/test_charger_test.cpp: test_pps_step_walk_passes_a_drifting_source, test_pps_step_walk_passes_a_noisy_step_and_fails_a_short_sum, test_pps_step_walk_cautions_when_steps_are_ignored, test_walk_steady_mean`; rerun: CUKTECH C1, Deep charger test step walk |
| `burst-mode-ripple-at-20v` | PD fixed row above 5 V is in contract (Accept, PS_RDY) but VBUS swings tens of percent at no load (TOPADRE brick, 20 V row: 18.39-20.70 V at 20 Hz, 22 % of samples outside +-5 %) | The row is judged on a running mean of VBUS (`VbusMean`, 250 ms time constant, `kBandTauMs`), and the mean is the recorded value. One sample beyond 15 % of the level fails at once. OverCap / CableLimit still read the raw sample. Per-charger section below | `tests/test_charger_test.cpp: test_fixed_band_judges_a_burst_mode_ripple_on_its_mean, test_fixed_band_still_fails_a_steady_low_or_high_level, test_fixed_band_keeps_the_per_sample_overvoltage_guards`; rerun: TOPADRE 65W, charger test 20 V row |
| `qc3-coarse-step` | QC3 continuous-mode step differs from 200 mV, and overshoot trips protection | Closed-loop stepping (QC3 and QC3+, host-tested; QC3 verified on the Baseus 140W 2026-11-04, see its entry). After every batch the engine waits until VBUS is stable (3 samples within 50 mV, plus a quiet stretch; 500 ms without movement ends the wait). The last two QC3 steps go out as single pulses, the aim is target - 100 mV, the pass band is -300/+150 mV, and a level above the expected pulse count plus one step is `Overvoltage`. After any QC session both lines sit at 0 V for 500 ms before the next detection. Still needs a per-pulse trace (gap versus pulse width) on the Baseus. Every batch leaves a Black Box `qc3-batch` mark | `tests/test_fc_engine.cpp: qc3_coarse_step_chargers, qc3_waits_for_a_stable_vbus_near_the_target, qc3_last_steps_are_single_pulses, qc3_open_loop_bound_aborts_a_runaway`; `tests/test_qc.cpp: test_pass_band_is_asymmetric`; rerun: Baseus 140W, charger test QC3 |
| `hard-reset-on-late-request` | Source sends a Hard Reset when the sink's Request is not on the wire within its SenderResponseTimer after the caps (Baseus 140W: ~30 ms; C135 allows ~57 ms) | The sink's receive and answer path (`fusb302::service()`) has to run about as often as the main loop. The START wait ran it every ~56 ms (20 ms delay + a 30 ms power read) and now runs it on a 1 ms step (`kStartWaitStepMs`). A Hard Reset that reaches the K2 as a bare INTERRUPTA bit (the read right after a packet, or a TX wait loop) is latched (`hr_latched`) and handled on the next `service()` pass, so it can no longer be swallowed (2026-11-04) | `tests/test_fusb302_scan.cpp: test_start_wait_loop_attaches_and_requests_without_poll, test_hard_reset_latched_by_the_post_packet_read_is_handled, test_hard_reset_seen_while_waiting_for_txsent_ends_the_wait`; rerun: Baseus 140W, charger-test START, no `Hard reset received` |
| `qc3plus-down-needs-wide-pulse` | A QC3+ source follows 40 us up pulses but ignores 40 us down pulses: 50+50+35 down pulses leave VBUS flat to the millivolt and the row ends "no response" (Xiaomi 20K, 2026-11-07). A down pulse of 40, 100 or 150 us (also 40 us with a 500 us gap) changes nothing, and 175 and 200 us step it down | QC3+ down pulses are held 250 us (`qc::kQc3PlusDownPulseUs`), and up pulses stay 40 us. Host-tested (`tests/test_qc.cpp`). The handling keys on the signature, not VID: a source whose down steps still do not move at 250 us fails the row as before | `tests/test_qc.cpp: test_qc3plus_down_pulse_is_wider_than_up`; rerun: Xiaomi 20K bank, charger test QC3+ |
| `chunked-only-extended` | Does not advertise "Unchunked Extended Messages Supported": answers an unchunked extended message (EPR_KeepAlive) with Not_Supported, then Hard Resets the EPR contract (Baseus 140W) | Every extended message the sink sends carries the Chunked bit (ext header 0x8002 for Extended_Control). No per-charger table | `tests/test_pd_sink.cpp: epr_keepalive_is_a_chunked_extended_control`; rerun: Baseus 140W, EPR 28 V held past two keep-alives |
| `epr-entry-hard-reset` | EPR entry completes (Enter_Succeeded, EPR_Source_Capabilities chunk 0) but the source never sends chunk 1 and Hard Resets 66-85 ms after our chunk-1 request. VBUS sags 5 V to about 3 V for ~1.3 s, and the SPR list is back ~1.5 s after the reset (Baseus 140W) | A source Hard Reset during EPR entry is not a verdict: the sink waits for re-attach and the SPR contract to settle (2 s, plus 2 s per retry) and retries the EPR row at most 2 times. The row says "passed on retry N". A partial (chunk 0 only) list never counts as "offers changed" | `tests/test_charger_test.cpp: test_epr_row_cut_by_a_source_hard_reset_passes_on_retry, test_baseline_epr_entry_cut_by_a_source_hard_reset_is_retried`; rerun: Baseus 140W + EPR cable, charger test EPR rows |
| `reject-then-reduced-list` | After a Reject of our deliberate over-offer probe (6 A PPS hunt) the source re-announces a shorter list: no PPS APDO, PDO1 without the EPR bit (Baseus 140W) | The over-offer probe is gone: the 6 A hunt rows were removed in dab50005 (2026-11-18), and the Xiaomi unit asks only levels the list advertises (`auth-raises-offer`). A list announced after any other Reject is a re-announce like the rest (`budget-reannounce-mid-run`). What stays: the next row that needs a fresh EPR entry waits `kRejectSettleMs` (1.5 s) after a Reject before renegotiating | `tests/test_charger_test.cpp: test_epr_entry_waits_after_a_rejected_row` |
| `epr-exit-returns-spr-list` | EPR_Mode Exit is followed by a fresh SPR Source_Capabilities (no EPR PDOs) | EPR rows stay valid while the SPR list offers EPR; the sink re-enters EPR on the next EPR request | `tests/test_charger_test.cpp: test_rows_survive_the_exit_to_the_spr_list` |
| `placeholder-vid` | Reports VID/PID FFFF:FFFF | treated as no identity | `tests/test_pd_probe.cpp: test_resolve_vid_pid_helper` |
| `pd2-ama-identity` | Dock identity uses the PD 2.0 Alternate Mode Adapter product type | AMA VDO parsed for USB speed | `tests/test_usb_link.cpp: test_cable_clamp` |
| `proprietary-power-path` | Higher power only over a proprietary cable/connector (e.g. Lenovo slim tip), not over PD | none; note on card | none: outside PD; nothing in firmware |
| `needs-load` | Protocol handshake only completes with current flowing (VOOC/SVOOC). For VOOC this is unproven: the engine's `NoAnswer` (once "needs load") means "never clocked after both wakes" (also seen on non-VOOC chargers), and in the 2026-11-11 no-phone run the 120 W brick clocked a frame with no load at all (OnePlus section) | Reported as "no answer to either wake, unloaded", a skip | `tests/test_charger_test.cpp: test_vooc_family_shares_one_session`; `tests/test_fc_engine.cpp: vooc_wake_gives_up_after_the_last_try`; rerun: OnePlus 120W, charger test VOOC family, no phone |
| `vooc-family-same-wake` | The VOOC, SVOOC and SVOOC65 units open with the same wake and the adapter opens with the same ident (0xA8 on the OnePlus 120 W brick, 2026-11-11 capture), so one session cannot tell the variants apart without answering, and the K2 never answers | The first family row that runs decides the others. "Detected" (opener clocked) passes them. `NoAnswer` (never clocked after both wakes) or `NoResponse` (frames, no opener) skips them with that reason. They run no session of their own (`Runner::finish`). Host-tested (`test_vooc_family_shares_one_session`), not yet on hardware | `tests/test_charger_test.cpp: test_vooc_family_shares_one_session, test_vooc_family_blocked_once_skips_the_rest`; rerun: OnePlus 120W, charger test VOOC + SVOOC + SVOOC65 |
| `idle-bias-is-not-a-charger` | Not a charger. Until 2026-11-11 the K2's own passive idle drove D+ and D- to about 0.6 V through one divider (653/653 mV at boot, 592/591 mV for 89 s behind a phone and an SSD). That reads as an equal steady pair, the shape of a BC1.2 dedicated charger. The idle now releases both lines (`idle-0.6V-enters-hvdcp`), so a floating short reads equal and low instead. A sink's own 0.6 V detection source through a short still reads equal at 0.6 V | An equal steady pair inside 0.5 .. 0.79 V on both lines is "no quick charge" passively, never "DCP 5V", and so is a floating pair below 0.4 V. Only the active check can call a short, on any quiet pair (equal, steady, at or below 0.79 V). It takes three polls: D+ 0 V with D- released, then D- 0.6 V with D+ released (the reference), then D+ 0 V with D- still at 0.6 V. D- must fall by >= 150 mV below the reference. A handshake latch is judged only from a full sample ring. Apple 0.5 A (2.0 / 2.0 V) stays "DCP 5V". The active check is unverified on hardware | `tests/test_fastcharge_classify.cpp: test_bias_pair_is_not_a_dcp, test_active_dcp_check, test_floating_short_needs_the_active_check` |
| `idle-0.6V-enters-hvdcp` | Not a charger quirk, a K2 bug (fixed 2026-11-11): the old passive idle drove both lines to 0.6 V. D+ at 0.6 V for about 1.25 s is the Quick Charge HVDCP entry, and 0.6 / 0.6 V is the QC2 12 V code. So a QC charger left BC1.2 mode on its own, and any D- dip and return to 0.6 V then asked for 12 V. CUKTECH 10 GaN 120W, USB-A port, 2026-11-11: shell `dm 0`, 200 ms, `dm 0.6 confirm` took VBUS 5.1 -> 11.75 V. After a charger-test run VBUS sat at 12.13 V for about 40 s with nothing requested. `fc-holds-after-bus-reset` may be the same mechanism (a hypothesis, not checked) | The passive idle releases both lines (all four switch pins analog, `dpdm::kIdle`). `tests/test_dpdm.cpp` pins that neither the idle nor any DCP-check step drives D+ into the 0.325 .. 2 V entry window or forms a QC2 code, and the DCP check opens with D+ at 0 V (the HVDCP exit level). `[FC] idle dp=hiz dm=hiz mismatch=0x0` is the healthy log line. Host-tested, hardware validation pending | `tests/test_dpdm.cpp: test_idle_never_enters_hvdcp_or_forms_a_qc2_code, test_dcp_probe_steps_are_safe`; rerun: CUKTECH 120W USB-A, `[FC] idle dp=hiz dm=hiz mismatch=0x0` after a charger test, VBUS stays 5 V |
| `equal-pair-across-a-bucket-edge` | Not a charger: a released D+/D- pair that reads one equal level on both lines (CUKTECH 10 GaN 120W, USB-A port, no load, after shell `dm 0` 200 ms then `dm hiz`: 420 / 387 mV, steady for about 3 s at VBUS 5.12 V). The 50-sample window quantises each line in 0.1 V steps, so the two equal lines can land either side of the 0.3 V edge (bucket 1 vs 0) and look like "D+ at a handshake level, D- low". The old rule read that as AFC/FCP, and the label showed `AFC FCP` for about 2 s | AFC/FCP (and the 9 V / 12 V variants of the same bucket test) need the lines apart: `afc_fcp_levels` refuses an equal pair (`steady_pair().equal`: every sample pair within 0.2 V). An equal steady pair at or below 0.7 V reads `NO QUICK` until the active DCP check proves a short (`handshake_pattern` uses the `quiet` pair, so the latch still counts a 0.6 / 0.6 idle as no handshake). Host-tested (`tests/test_fastcharge_classify.cpp`), hardware validation pending | `tests/test_fastcharge_classify.cpp: test_equal_low_pair_is_not_afc_fcp`; rerun: CUKTECH 120W USB-A, shell `dm 0` then `dm hiz`, label stays NO QUICK |
| `output-sag-drags-the-lines` | A port that cuts or sags its output (CUKTECH 10 GaN 120W, USB-A port, no load: VBUS cut about every 6.5 s). While VBUS runs 4.0 .. 4.8 V the D+/D- lines follow the supply and sit at equal ~1.9 .. 2.1 V, so the verdict went `APPLE 2.4A` -> `USB DATA` -> `NO INPUT` on every cycle. The lines say nothing about the source in that window | `SagGuard` (`fastcharge.cpp`, `classify` output only) holds a data verdict (anything but NoInput / Pending / PD) while VBUS is below 4.75 V (vSafe5V minimum) or the pair moves together (`equal_pair_moving`), and for one ring refill after it recovers. On an A-to-C cable into the same port the lines collapsed to an equal ~1.95 V pair while VBUS was still 5.0 V (1.0.0-594), so the VBUS trigger alone came too late. Such a window reads NO QUICK, never USB DATA, because that cable's Rp in the plug is no proof of a data host, and a steady equal pair outside the bias window with `cc_source_no_pd` reads DCP 5V. A sag with no earlier verdict reads `Pending`, and NoInput passes at once. The hold ends after 400 polls (about 8 s) so a source that really sits low is judged again. A real data device behind the K2 still reads `USB DATA` (a good VBUS, moving levels or a CC source with no PD are not held). Host-tested. Passes on hardware 1.0.0-600 (CUKTECH USB-A, A-to-C cable: 346 samples through the sags, 0 `USB DATA`) | `tests/test_fastcharge_classify.cpp: test_sag_holds_the_last_verdict, test_sag_does_not_invent_a_verdict, test_sag_guard_leaves_real_data_and_weak_sources_alone, test_cut_replay_never_reads_usb_data_on_an_a_to_c_cable`; rerun: CUKTECH 120W USB-A over an A-to-C cable, no `USB DATA` through the sags |
| `qc-redetect-after-reset` | A source redoes its D+/D- detection after the lines went to 0 V and misses a handshake that starts inside that window (AFC 12 V 0.7 s after the 9 V row's reset; QC2 12 V; QC3 Class B 5 V; see the Baseus 140W and power-strip entries) | Every legacy session waits the 500 ms hold before its first move (all of QC2 / QC3 / AFC / FCP / SCP / VOOC / SVOOC / UFCS / vivo, not only the HVDC-style and SCP paths). The planner keeps the later levels of a unit as retargets in one session (QC2, QC3, AFC and, since 78416967, FCP 9 V and 12 V). AFC 12 V on the Baseus 140W is one instance (f4920bc: the 12 V level is a retarget in the 9 V session) | `tests/test_fc_engine.cpp: qc_redetect_waits_the_500ms_hold, qc2_retarget`; rerun: CCGAN65 power strip USB-A, charger test QC2 + AFC |
| `afc-dcp-short-open` | A USB-A port keeps its BC1.2 D+/D- short closed after D+ goes to 0.6 V and answers no AFC ping until it opens the short, about 1.25 s after D+ went up. Signature (lines, not VID:PID): with D+ driven 0.6 V and D- released, D- follows D+ (0.35-1.15 V; the FCP bias step read 662 / 662 mV) and falls to 0 V when the short opens. With D- driven low the pair reads about 352 / 315 mV (AFC settle point samples 355/318, 352/315, 351/315) and 601 / 0 mV once the short is open. The idle lines before the start read 2.7 V / 2.7 V (Apple divider). The recorded power rows are point samples (the newest of a window), not averages. TOPADRE USB-A, 2026-11-16: AFC 9 V read unsupported twice in a row (first ping 0.5 s and 0.97 s after the start) and the 12 V row was skipped. FCP on the same port started from the same 2.7 V / 2.7 V and passed, because its HVDCP handshake waits for that drop (short 662 / 662 mV from the bias step, D- 1.9 V of the first frame 1.25 s later). AFC passed on this port on 2026-11-07 because it ran right after FCP, with the short already open. A first guess (the controller restarts after the port's own cut) was tested and is wrong: a 4 s settle and a retry both ran and AFC still failed | AFC settle (`qc::afc_ping_due`, `[AFC] settle short=..mV dm=..mV waited=..ms`): D+ 0.6 V and D- released as in the FCP handshake. At 0.5 s D- is judged once. A short level (`handshake_initial_ok`, 0.35-1.15 V) is latched, and the first ping waits for D- to fall by 0.35 V (`handshake_dropped`), at 2 s at the latest. With no short (`short=0mV`) it pings at 0.5 s. D- is driven low just before the ping. The in-session retry is unchanged. Host-tested (`tests/test_fc_engine.cpp`, fake `afc_needs_open`). Verified on hardware 2026-11-30 (1.3.0-723, TOPADRE USB-A, `--units afc,fcp,scp`): `settle short=663mV dm=80mV waited=1295ms`, then AFC 9 V (9089 mV) and 12 V (12093 mV) pass, every exchange answered | `tests/test_fc_engine.cpp: afc_waits_for_the_dcp_short_to_open, afc_stops_waiting_for_a_short_that_never_opens, afc_without_a_short_pings_after_the_settle`; rerun: TOPADRE 65W USB-A, `--units afc,fcp,scp` |
| `legacy-row-wide-band` | Not a charger: the legacy rows (AFC, FCP, SCP, UFCS, vivo) judged VBUS in 85..110 % of the level, so a 9 V row settling at 8.0 V or 9.8 V passed | Pass within +-5 % of the level (150 mV at least). 5 V rows use the vSafe5V window (4.75-5.5 V). A row below the rail it starts from keeps the unloaded programmable ceiling, and the SCP 4.5 V row also needs the adapter's readback within 150 mV. Measured passes on hardware sit at 99.3..104.4 %. The engine's own session-health band (`fc::in_band`) is unchanged | `tests/test_charger_test.cpp: test_legacy_rows_use_a_five_percent_band, test_qc3_rows_use_an_asymmetric_band` |
| `class-a-stuck-at-12v` | A Class A QC source asked for 20 V by a Class B row stays at its 12 V top (QC2 fixed-level row: VBUS inside 11.4-12.6 V; QC3 ramp: the up batches stop moving VBUS at >= 11.4 V) | The QC2 Class B row ends as "Class A only" 3 s after the request when VBUS never left 11.4-12.6 V (any sample above 12.6 V, or a session that rose from 5 V, keeps the full timeout). The QC3 ramp ends `NoBand` after two settled up batches that left VBUS unmoved, only for a target above 12 V. A slow Class B ramp keeps running. Host-tested, not yet on hardware | `tests/test_fc_engine.cpp: qc3_class_a_dead_batches_end_the_20v_ramp_early, qc3_class_b_slow_ramp_is_not_cut_off`; `tests/test_charger_test.cpp: test_class_b_on_a_class_a_charger_is_a_neutral_skip, test_qc3_class_b_stuck_time_counts_from_the_12v_band` |
| `cable-gated-port` | Source_Capabilities_Extended PDP is higher than the best SPR PDO power (e.g. SCEDB PDP 120 W, fixed PDOs stop at 20 V 3 A = 60 W). The source releases the extra power only when it reads a cable e-marker over SOP' (needs Ra at attach) | The runner asks Get_Source_Cap once per PD attach when the cable was read (since bf353d24, 2026-12-12), so a port that gates its list on the cable re-announces it; the card shows both numbers. The charger-test EPR rows already say "EPR offered: needs EPR cable" when the informational EPR list (EPR_Get_Source_Cap in SPR mode) shows PDOs the plug cannot carry. No retry loop, no cable-guessing | `tests/test_charger_test.cpp: test_cable_gated_list_is_asked_at_every_pd_attach, test_cable_gated_list_not_asked_without_a_read, test_cable_gated_ask_unanswered_or_refused_is_a_note`; rerun: OnePlus 120W + e-marked cable, charger test PD |
| `strict-ra-cable-check` | PDO1 EPR bit set, EPR_Mode Enter -> Enter_Acknowledged -> **Enter_Failed data 2** (source could not become VCONN source), sink VCONN_Swap -> Not_Supported, no SOP' traffic at any time | An EPR attempt through a plug or cable without a readable e-marker is expected to fail at Enter. The run reports it as such and does not retry. The informational ask (never an EPR_Request) tells the user what the cable would unlock | `tests/test_charger_test.cpp: test_epr_entry_before_rows, test_epr_info_levels_survive_a_refused_entry, test_epr_info_names_the_levels_without_an_epr_cable`; rerun: an EPR source through a plug with no e-marker, charger test EPR |
| `vconn-swap-accept-then-vbus-drop` | Accepts a sink VCONN_Swap, then loses its CC Rp as soon as the sink drives VCONN onto the net where the source still shows Rp, and VBUS falls to 0 in ~0.3 s with no Hard Reset message | The VCONN_Swap route stays debug-only and is never part of a test run. The run detects it only after the fact (VBUS to 0 right after a swap Accept), where it ends the run as "source lost" | `tests/test_charger_test.cpp: test_dark_source_that_never_returns_is_source_lost` (the dark source after the fact); the swap itself: none, debug-only, never in a run |
| `rd-rd-debug-accessory-latch` | A source that sees Rd on **both** CC pins on a direct plug takes it for a Debug Accessory (Type-C), turns its Rp off on both pins and **stays off until a physical detach**: VBUS 0 V, cc1 and cc2 at 0 V, no recovery from our side. OnePlus 120W SUPERVOOC brick on the top plug, K2 on HID power, PLUS held at boot, 2026-11-06: the old 300 ms "widen" put Rd on CC1 and CC2, the brick went dark and needed a re-plug. Rd on CC2 alone had given VBUS 5.26 V within ~150 ms | A K2 never presents Rd on both lines. A key mode pins ONE line (PLUS = CC2, OK = CC1). With no VBUS after 600 ms, no Rp on that line and an Rp on the other, the single Rd MOVES to the other line, once (`bootmode::moved_pin`, `fusb302::self_power_move`). On a direct plug (Rp on both lines) the pinned line stays: the pin is the operator's choice, and `direct-plug-one-line-wake` moves only an Rd the K2 picked itself. The chip's SW_RES default (SWITCHES0 0x03) is overwritten at once after the reset (`init()`), a run start adds no second Rd to a key pin (`pd::key_rd_lines`), and a pin mark that says both lines is no mark. The signature (Rp gone from both pins after Rd/Rd) detects it, never VID:PID | `tests/test_fusb302_scan.cpp: test_key_mode_never_presents_rd_on_both_lines, test_self_power_move_moves_the_single_rd_once, test_pinned_boot_never_soft_resets_so_no_rd_pair_at_sw_res`; `tests/test_bootmode.cpp: a_key_pin_moves_once_and_never_to_both_lines`; `tests/test_pd_ccmode.cpp: a_key_pin_is_one_rd_line_never_both`; rerun: OnePlus 120W on the top plug, PLUS boot |
| `acked-caps-without-request` | Not a charger quirk (spec-compliant source), a K2 bug: Source_Capabilities that got our GoodCRC start the source's SenderResponseTimer (24-30 ms). With no Request by then it sends a Hard Reset and VBUS drops (OnePlus 120W, 2026-11-06, `pd-reread` on a line the passive scan had already taken: first caps acked by Auto-CRC, no Request, Hard Reset 26-27 ms later, VBUS ~0.37 V for ~650 ms; harmless on HID power, fatal on a charger-powered K2) | Whenever the chip acked the caps (Auto-CRC on, whoever turned it on) and nobody else owns the answer, the PD engine Requests PDO 1 in the same frame (`pd::acked_caps_need_request`, `fusb302.cpp handle_frame`; black box mark `start-request` with a = 0x200 + the error code, log `[PD] acked caps: request PDO 1`). With Auto-CRC off (the passive idle path of a plain boot) the caps are not acked, the source hears nothing, and the K2 stays PD-silent. A self-powered K2 never idles that way (`caps-retry-window`) | `tests/test_fusb302_scan.cpp: test_acked_caps_get_a_request_when_a_reread_attaches_on_a_known_line, test_unacked_caps_stay_unanswered_in_the_passive_idle_path`; `tests/test_pd_ccmode.cpp: acked_caps_get_pdo1_unless_the_answer_is_owned`; rerun: OnePlus 120W, `pd-reread` after the passive scan, no `Hard reset received` |
| `caps-retry-window` | A source that gets no GoodCRC for its Source_Capabilities retries about every 150 ms and gives PD up after 7-10 s of the attach (OnePlus 120W, 2026-11-06, PLUS boot on the top plug). VBUS stays 5 V with no caps after that, and only a detach or a Hard Reset revives PD | A K2 with a pinned Rd (key mode or inherited pin) turns Auto-CRC on from the attach and takes a plain 5 V contract (Request PDO 1, 1 A) as soon as caps arrive. It stays Ready, answers re-announces, and never sends a Hard Reset (`pd::self_hold_wanted`). START plans from the held caps, and a list that is gone while PD was seen this attach is the reason "PD gave up before START" (`fusb302::pd_seen_attach`) | `tests/test_fusb302_scan.cpp: test_self_hold_boots_take_the_5v_contract_as_soon_as_caps_arrive, test_self_hold_source_never_reaches_its_give_up, test_self_hold_unanswered_request_never_sends_a_hard_reset`; `tests/test_pd_ccmode.cpp: self_hold_only_on_a_pinned_boot`; `tests/test_charger_test.cpp: test_self_powered_start_plans_from_the_held_caps, test_self_powered_start_without_caps_but_pd_seen_says_pd_gave_up`; rerun: OnePlus 120W, PLUS boot on the top plug |
| `cable-look-at-attach` | The source reads the cable (SOP' Discover Identity) once, about 200 ms after its attach and before its first caps, and only when an Ra is on CC1 at that moment. An Ra raised later (160 ms after the Rd, seconds into a contract, after a Soft_Reset re-announce) draws no look, and the source keeps the caps of an unmarked cable (CUKTECH 10 GaN Ultra 120W C1, 2026-11-09) | A K2 that takes its power from the charger boots after the attach, so it cannot present the Ra in time on its own. START gives no warning. A self-powered START with a spoof cable, Rd on CC2 and a source whose offer is held at 3 A below its claim (`cable-limited-offer`; no SVID needed) plans a **re-attach**: the run is journaled, the intent marker `/rd.rec` is written, and the Rd drops for 30 ms with the Ra kept. The K2 dies in the VBUS dark and the comeback boot keeps the Rd and the Ra from its first instruction, so the charger's fresh attach finds both (`rdintent::plan_reattach`, `rdcomeback`). Anything else goes straight on with the Ra armed beside the self-hold contract (best effort). A K2 that lives through the gap just continues | `tests/test_rd_intent.cpp: test_the_planned_reattach_gate`; `tests/test_fusb302_scan.cpp: test_comeback_boot_never_writes_a_rd_less_switches0_and_has_the_ra_first, test_rd_glitch_drops_the_rd_keeps_the_ra_and_restores_the_pin, test_boot_ra_before_the_attach_then_the_5v_contract`; `tests/test_ui_charger_test.cpp: test_planned_reattach`; rerun: CUKTECH 120W C1, self-powered START with the spoof |
| `legacy-off-on-direct-plug` (was `ra-disables-legacy`, WRONG) | Plugged straight into the K2's top plug, the Baseus EnerCore CJ11 70W never answers any D+/D- handshake (FCP, SCP, QC2/3/3+, UFCS, VIVO), on every firmware (incl. the known-good 663b67e) and freshly powered. Through a USB-C cable into the bottom port the same unit passes QC2 to 12.12 V. The earlier "Ra disables legacy" reading confused the spoof with the first direct-plug run (2026-11-07 bisect). The K2's top-plug D+/D- path is fine: the Baseus 140W on the top plug passes QC2 to 12 V, QC2 Class B 20 V, FCP 12 V. Likely cue: Rp on both CC pins (direct plug) vs one (cable) | Test such a charger's D+/D- protocols through a cable. A result card from a direct top-plug run should say the source may hide legacy there. The Ra-per-unit change (identity only for PD units) stays: harmless and correct, but not the fix | `tests/test_charger_test.cpp: test_identity_follows_the_unit_mode` (Ra per unit only); the card note is not built; rerun: Baseus CJ11 70W, top plug vs cable, legacy units |
| `reannounce-after-cable-discovery` | Announces a different list after reading the cable e-marker: the same PDOs with higher currents (PPS 3.3-11 V 3.3 A became 5 A) and possibly extra APDOs (Baseus EnerCore CJ11 70W, 2026-11-07, EPR 50V 5A identity) | A re-announce that still offers every planned row (same type and voltage range, current equal or higher) is followed, not a fault (`Runner::follow_list`). While no PD row has run, the plan is redone (extra APDOs get rows, rows carry the new currents). Otherwise Pending rows are remapped in place. A fixed row survives a lower current at the same voltage (it runs at the new current word). An offer that only moves slot re-queues the row in flight too (restarted at the new slot, not a try), and one that is gone ends it `Withdrawn` and releases to 5 V. A list that drops or narrows a row for good, or changes the PD revision, is "offers changed" (Withdrawn / `CapsChanged`). Built and host-tested, not yet re-run on hardware | `tests/test_charger_test.cpp: test_reannounce_before_the_first_row_replans, test_reannounce_during_the_first_row_follows_the_new_slots, test_a_slot_only_move_of_the_row_in_flight_requeues_it, test_a_reannounce_that_only_raises_a_current_counts_nothing`; rerun: Baseus CJ11 70W with an EPR 50V 5A spoof, charger test PD |
| `preauth-list-after-reset` | A source that listed SVID 0x2717 Hard Resets and comes back with its fixed PDOs ALONE (5 PDOs, no APDO) before its auth chain has run again. It re-announces the full list (APDOs included) ~0.6 s later, once the chain is done (Xiaomi 20K, 2026-11-07: Hard Reset at 122497, 5 PDOs at 123504, the full 7 PDOs at 124146, no PDO changed). The sink forgets SVID/auth on every Hard Reset, so the list looks like a different, shorter charger | A cut-short list is not "offers changed" while three conditions hold. The run saw the chain, a Hard Reset hit it afterwards, and the chain is not done again, at most `kXiaomiAuthWaitMs` from the first cut-short list (`Runner::preauth_tail`). The next row waits for the list instead of asking a position that is not there. Every position the short list does carry is still checked row by row. A list that stays short past the bound, or a source with no 0x2717, is "offers changed" as before. Host-tested (`tests/test_charger_test.cpp`), not yet re-run on hardware | `tests/test_charger_test.cpp: test_preauth_list_after_a_hunt_reset_is_not_offers_changed, test_a_cut_short_list_that_never_grows_is_still_offers_changed, test_a_cut_short_list_without_a_xiaomi_chain_is_still_offers_changed`; rerun: Xiaomi 20K bank, charger test PD + Xiaomi |
| `hard-reset-on-6a-over-offer` | A 6 A hunt row (RDO above the advertised 3 A) gets a source Hard Reset instead of a Reject (Xiaomi 20K, 2026-11-07: Mi 11V 6A RDO 0x63044C78 at 122490, Hard Reset at 122497; the chain had finished, the post-chain list showed no 6 A). The second hunt row (Mi 20V 6A) gets the same reset | Gone with the 6 A hunt rows (dab50005, 2026-11-18): the Xiaomi unit asks only levels the list advertises (`auth-raises-offer`), so no row sends an RDO above the offer and detail 159 and the `HfHardReset` evidence are no longer produced. History only | none: no row asks above the offer since dab50005 (2026-11-18) |
| `auth-raises-offer` | A source that lists SVID 0x2717 re-announces its list after the 0x2717 auth chain with one or more PDOs raised: a higher current, power or voltage range, or a new PDO. Xiaomi 20K: PPS 5-11 V 3 A -> 5 A, only with a 5 A cable identity. CUKTECH 10 GaN Ultra 120 W: PPS 5-11 V and 5-20 V 5 A -> 6 A, only with an unread or 6 A cable. A chain that finishes with nothing raised is normal (Baseus FH22 140 W) | The charger test's Xiaomi unit handles it (2026-11-18, `docs/features/CHARGER_TEST_FLOW.md` "Xiaomi unit"). The list kept when the chain started is diffed PDO by PDO against the re-announced one (`mi_unlock::diff`, host-tested). Each raised PDO is a mode row asked at its new level, never above what is advertised, named by its watts ("Mi 55W", "Mi 66W"), and skipped "cable limit" when the cable cannot carry it. "Done, no new modes" means nothing changed. The SVID and the list diff detect it, never the VID. It replaces the fixed Mi 6 A hunt rows, so an over-offer can no longer provoke `hard-reset-on-6a-over-offer` and `reject-then-reduced-list`. Host-tested only | `tests/test_mi_unlock.cpp: test_bank_pps_3a_to_5a_is_one_mode, test_cuktech_both_apdos_5a_to_6a, test_fh22_unchanged_list_has_no_mode`; `tests/test_charger_test.cpp: test_mi_bank_pps_3a_to_5a, test_mi_cuktech_6a_modes_are_tested, test_mi_mode_above_the_cable_is_a_cable_limit_skip`; rerun: Xiaomi 20K bank with a 5 A cable identity, charger test Xiaomi unit |
| `rp-after-rd-on-cc1` | A source (or a splitter in front of one) that shows no Rp at all until it sees an Rd, and then only on one of the two lines. A Rd-less scan reads floating or coupled levels instead. Anker 2-way USB-C splitter fed by a Baseus 140 W, 2026-11-09: passive scan CC2 above 1230 mV (BC_LVL 3), CC1 low, attach CC2. The Rp is on CC1, and a bare Rd on CC2 reads 0 V (BC_LVL 0). A pinned boot (Rd first) attached CC1 in ~20 ms, and the 5/9/15 V 1.5 A + 20 V 2.5 A caps came 260 ms later. The CC2 reading is plausibly the PLUS key coupling (a floating net reads ~1.7 V, see "PLUS key is coupled to CC2") | The signature detects it, never VID:PID: our own Rd on a line a passive scan picked, and no Rp on it for 200 ms. The single Rd then moves to the other line, up to three times (200 ms each, then the ordinary 500 ms no-Rp detach on the last line: about 1.1 s in all). It goes through the ordinary attach half (PD reset, session attach), so pd-reread, the charger-test START and the sink attach all follow (`pd::RdSeek`, `fusb302.cpp rd_seek_wanted` / `rd_seek_move`, log `[FUSB302] Rd seek:`). It never runs inline, in the Ra / pinned / forced-line modes, or once PD traffic or VBUS shows the line alive. It never puts Rd on both lines (Debug Accessory signature). The passive pick is unchanged: an open Rp reads 3.3 V and is already rejected as VCONN-level, but a source over a real Rd and a coupled net both read 0.4-1.9 V, so no level tells them apart. Fixed in d615f3e, host-tested (`tests/test_rdseek.cpp`, `tests/test_fusb302_scan.cpp`), hardware check pending | `tests/test_rdseek.cpp: test_a_silent_line_moves_after_the_dwell_and_not_before, test_the_budget_is_bounded_and_a_fresh_attach_restores_it, test_an_ineligible_line_never_moves_and_forgets_the_silence`; `tests/test_fusb302_scan.cpp: test_seek_moves_the_rd_to_the_line_that_answers_and_keeps_the_attach, test_seek_is_bounded_and_ends_in_the_ordinary_detach, test_seek_never_runs_inline_in_the_ra_mode_or_on_a_forced_line`; rerun: Anker splitter fed by the Baseus 140W, plain boot, `pd-reread` |
| `pps-base-overshoot-plateau` | A PPS jump to the walk's base level overshoots (13.09 V for a 13.00 V request) and holds that plateau flat for 0.5 to 1.1 s. It then drops to the settled ~13.01 V and creeps up (UGREEN Nexode Air 65 W, 2026-11-15 QA vs `r1b-stream`). The same row 41 passed in run 1a, where the jump read 12993 mV flat, and failed "steps ignored" in run 1b, where the plateau lasted ~540 ms. The row 35 base held the same 13091 for over 1.1 s. The walk's earliest base read (500 ms stable hold + the steady window, ~640 ms after the Request) lands inside such a plateau, and the plateau is flat, so the steady window cannot tell it from the settled level | The walk recognises it by signature, not by a longer dwell (`Runner::walk_step`, `walk_rebased_`). When the first +20 mV step's level sits a full quantum BELOW the base, the base was not settled. That level then becomes the base once, and the walk continues with its five steps from there (one extra step, ~2.5 s). A second drop is judged by the total and slope as before, and a source that really ignores the steps still cautions "steps ignored". Host tests: `test_pps_step_walk_survives_an_overshoot_plateau_on_the_base`, `test_pps_step_walk_overshoot_rebase_still_cautions_ignored_steps`. Hardware check pending | `tests/test_charger_test.cpp: test_pps_step_walk_survives_an_overshoot_plateau_on_the_base, test_pps_step_walk_overshoot_rebase_still_cautions_ignored_steps`; rerun: UGREEN X865, Deep charger test step walk |
| `pps-100mv-toggle-near-8v` | On a PPS level between about 7.92 and 8.02 V, reached from above, the output does not hold the request. It toggles between the requested level and about +100 mV, over seconds (UGREEN Nexode Air 65 W, 2026-12-10, both PPS APDOs, no load: e.g. 8000 mV requested, samples 7999 / 8099 / 8100 / 7999). The same toggle shows at 13.96-14.00 V on APDO 6 (20 mV sweep, 2026-12-10), so it repeats at other levels. A full 20 mV down-map of APDO 6 found 7.98-8.02 V toggling and 16.04 V held +100 mV steady, and 14.0 V quiet that time. The spots are not on a grid and come and go. Below and above that window the level sits within 6 mV of the request. Reached from below, the window is clean on most passes (one +73 mV mean at 8020 mV in four). The +100 mV quantum suggests a coarse/fine DAC hand-over in the charger. **Mechanism (2026-12-11):** the boundaries are 8.0 V and 14.0 V on APDO 6. A Request that goes DOWN across one lands about +100 mV high (+90 mV at 14 V) on every target up to 1.5 V below it, for any jump from 0.1 to 3.5 V. It does the same when entering from fixed 9 V or handing off from APDO 5 at 8.5 V (APDO 6 cross-map and hold runs, 2026-12-11). From below it is exact. The offset lasts until the next Request of any kind, the sink's 5 s keep-alive at the same level included. A Request that lands ON the boundary (8.00 / 13.96-14.00 V) instead toggles between the two levels every 0.2-0.4 s, as long as it is held (10 s dwells: 500 mV down 4 of 4, 20 mV steps down 3 of 6, from below 0 of 12). The keep-alive Requests neither start nor stop the toggle. So the "flaky" 14 V reading was the approach. A sweep that steps down onto 14.0 V toggles. One that steps down past it shows only one high level (16.04 V in the map was the same). One from below sees nothing. **Upward boundaries too (2026-12-11):** going UP across about 10.03 V and 16.03 V (both APDOs at 10 V) lands +85 to +95 mV high on every target up to at least 0.5 V above, steady, until the next Request (6 of 6 up-jumps across 10 V; APDO 6 up-map: a 500 mV up-jump onto each 100 mV level from 5.6 to 21 V is high only at 10.1-10.5 and 16.1-16.5 V). Down across them is clean. A 500 mV up-step 10.0 -> 10.5 V on APDO 5 can also land on the request and step +100 mV ~35 ms later (1 of 2), so the level is unsteady for the PD Spec Check. So APDO 6 has four one-way boundaries: 8.0 and 14.0 V downward, 10.03 and 16.03 V upward | The PD Spec Check's `pps_monotonic` reads each 20 mV down step's tail mean, so whether it lands on a +100 mV phase decides pass or fail. On this charger the worst step is at 7.9-8.0 V down in every run (worst -2 to -45 mV against -8 mV), so the verdict flips from run to run. `pps_accuracy` (+-5 %) and `pps_transient` (the band) cannot see it. Handled (`k2/pps-stable`, not verified on hardware): `pps_stable` judges each level's spread (50 mV) and watches a doubtful or wrong-way level up to 1-3 s longer. The toggle fails `pps_stable` in every run where the output moves while the K2 is on a level. The unsteady level is left out of `pps_monotonic` | `tests/test_pdspec_engine.cpp: toggling_level_fails_stable_every_phase, measured_toggle_fails_stable_every_phase, slow_toggle_reach, probes_ugreen_run_2026_12_11`; rerun: UGREEN 65W, PD Spec Check PPS |
| `pps-dropout-below-16v5` | A PPS output that collapses for ~15 ms when a Request goes DOWN to 16.5 V or below from above it (67 W charger with two built-in cables, registrant SOUTHCHIP 311C:9712, PPS 5-21 V 3.2 A APDO, no load, 2026-12-12). The level is reached in ~4 ms and PS_RDY comes at 8 ms. Then, ~56 ms after PS_RDY, VBUS falls in a straight line (~60 mV/ms) for ~12-40 ms and snaps back with a +140 mV overshoot. Measured dips: 16.6 -> 16.5 V to 15.94-15.99 V (2 of 2, `caps165`), 16.52 -> 16.50 V to 14.44 V, 17.0 -> 16.0 V to 14.69 V, the PD Spec run's 100 mV pass to 14.75 V (`caps165b`, `run-all`). Steps up, steps that stay above 16.5 V and steps that start at or below it (16.50 -> 16.48 V) are clean (< 70 mV). It looks like an output-stage range change at 16.5 V with the output unregulated meanwhile. The same charger undershoots a fixed 20 -> 12 V step to 10.28 V | PD Spec flags it. `pps_stable`, `pps_band`, `pps_overshoot` and `pps_toggle` fail on the crossing step, and `overshoot` on the fixed step. A phone drawing current at that moment would see a deeper dip. Host-tested on a modelled dip (`pps_stable`, `pps_overshoot`, `pps_toggle` fail); the model does not reproduce the `pps_band` fail | `tests/test_pdspec_engine.cpp: pps_dropout_after_ps_rdy_is_flagged`; rerun: SOUTHCHIP 311C:9712 67W, PD Spec Check PPS |
| `pps-coarse-step-100mv` | A PPS output that moves in steps of about 100 mV instead of the 20 mV a PPS Request can ask for (Xiaomi 20K bank, 2026-11-17, 1.0.3-120). The step walk on PDO 6 (PPS 5-11 V) asked 8.00, 8.02, 8.04, 8.06 and 8.08 V, and VBUS held 7.986 V through all of them. The 8.10 V ask then moved it to 8.08 V (8079 mV) in one jump. PDO 7 (PPS 5-20 V) did the same from 12.5 V (102 mV move at 12.60 V). The spoofed run of the same day (`2026-11-17-full-epr`) repeats it (98 mV at 8.08 V) | PD Spec P35 fails it (user decision 2026-12-15): a PPS output that moves only in about 100 mV steps does not follow the 20 mV programming step (`shape_coarse_dac`). The Deep step-walk row names it on its range chip: "steps 100mV, not 20mV" | `tests/test_charger_test.cpp: test_pps_step_walk_cautions_when_steps_round_to_100mv, test_pps_step_walk_cautions_a_source_that_rounds_to_100mv_on_the_jump`; `tests/test_pdspec_engine.cpp: shape_coarse_dac`; rerun: Xiaomi 20K bank, Deep charger test step walk and PD Spec P35 |
| `slow-rp-wake` | A source that is present but asleep (Anker 2-way splitter behind a Baseus 140 W with the dock on its other output; a phone on the same port also wakes late), 2026-11-09. Signature (behaviour, no VID:PID): with no Rd of ours a CC line reads ~3.0-3.3 V (the source's standby sink-detect pull-up, high impedance). Under our Rd it collapses below 200 mV (BC_LVL=0). A real Rp never does that: even the default-USB Rp holds ~0.4 V against 5.1 kOhm. With the Rd pinned on CC2 the splitter's 3 A Rp appeared 1072 ms after the Rd, VBUS 5.1 V 28 ms later, and Source_Capabilities at +1243 ms (Black Box dump, Rd pinned on CC2). The old 200 ms seek moved on before that and read BC_LVL=0 on every line | The scan keeps the open level per line from before our Rd went on (`RdSeek::note_open`, noted while no Rd is presented). A line that read the standby signature open gets `kSlowWakeDwellMs` (2000 ms, measured wake 1072 ms) before the seek moves off it. A line without the signature keeps the 200 ms dwell (the wrong-line case of d615f3e). If only the OTHER line had the signature, the seek goes there first (it moves at the first silent poll). The 500 ms no-Rp detach on the active line is held off inside that window (`RdSeek::holding_slow`). The same seek serves pd-reread, the charger-test START attach and the rescan bridge. It never puts Rd on both lines (Debug Accessory). The opt-in setting Settings > Wake sleeping port (default off) adds an idle wake. With the setting on, the idle/no-source path outside any START holds the same Rd on a standby-signature line for `kSlowWakeDwellMs` at a time (`pd::IdleWake`, one line only, alternating when both lines read the signature; the open readings survive `RdSeek::reset()`). An idle K2 on a sleeping port is then asked without any pin (2026-11-10, be3f589). With the setting off, the open readings are wiped on attach and the idle K2 presents no Rd. The wake never acts while a charger-test run (every phase, the unit detach / attach gaps included) or a tool (identify, probe, re-read, trigger prep) owns the link. Turning the setting off drops an attach the wake's Rd made (2026-11-10, k2/wake-vs-test: with it on, every PD row failed "no PD after re-attach"). Fixed in 5926abb, host-tested (`tests/test_rdseek.cpp`). **Hardware 2026-11-10** (splitter behind a CUKTECH C3 and an Anker Prime 100W): standby Rp ~3.04 V (an awake waiting port reads 3.29-3.30 V), VBUS 0, collapses to ~0 V under Rd. The port wakes after a steady Rd of ~1.1-1.7 s. The idle wake got the Rp 3.86 s after its first Rd, then 6 PDOs. The wake-vs-test fix holds on hardware (UGREEN X865 charger test with Wake ON, 72c2e28: 23 pass / 0 fail) | `tests/test_rdseek.cpp: test_a_standby_signature_line_gets_the_slow_dwell_and_no_move_before_the_rp, test_a_line_without_the_signature_keeps_the_200ms_moves, test_a_standby_on_the_other_line_moves_there_first, test_the_idle_wake_alternates_when_both_lines_read_the_signature`; `tests/test_fusb302_scan.cpp: test_idle_wake_off_by_default_never_presents_rd_on_a_standby_line, test_idle_wake_on_holds_one_rd_on_the_standby_line_and_off_releases_it, test_wake_vs_test_run_owner_blocks_the_hold_and_releases_it_at_the_end`; rerun: Anker splitter behind a CUKTECH C3 with the dock on its other output, Wake sleeping port on |
| `direct-plug-one-line-wake` | A source plugged straight into the K2's top plug (no cable, so its Rp reaches BOTH CC lines of the receptacle) that wakes on one of the two lines only. NOVOO RG100 100 W, 2026-11-11: `pd-reread` with no line known scanned `Active CC detected: CC1`, put the Rd on CC1 and got NO VBUS for 7.5 s (`attach_failed=1`). The same re-read with `--line 2` got Source_Capabilities 210 ms after the Rd. Holding the + key (Rd on CC2) woke it too. Signature (behaviour, no VID:PID): both CC lines read ~3.3 V open before the attach, our single Rd sits on a line that shows the Rp over it, the OTHER line still reads high, and VBUS stays below 3 V | The single Rd MOVES to the other line on a schedule, never both at once (Rd/Rd is the `rd-rd-debug-accessory-latch`). The schedule is 1.5 s on the first line, 1.5 s on the other, 5 s on the first again, 5 s on the other, then it stays (`pd::LineFallback`, `pd_rdseek.hpp`; the slow dwells cover a `slow-rp-wake` source). Log `[PD] Rd CC<a> -> CC<b>: no VBUS after <ms> ms on a direct plug (try <n>)`. `pd status` carries `trial_line` / `trial_moves`. It serves every attach of the driver's scan with no pinned line (charger-test Waiting, `pd-reread`, `pd attach`, Wake sleeping port). It never moves a line the operator pinned: key mode PLUS / OK, `pd-reread --line`, the Ra mode. It does not run on the re-attach after a VBUS cut with the Rp kept (`vbus-cut-rp-stays`): that cut proved the line. The Waiting footer names the line while the schedule is live ("CC1 picked. Waking charger", "Now on CC2. Waking charger"), and the hold-+ hint returns when it is over. Host-tested (`tests/test_linefallback.cpp`, `tests/test_fusb302_scan.cpp`), not yet hardware-verified | `tests/test_linefallback.cpp: test_the_whole_schedule_is_1500_1500_5000_5000_then_stay, test_a_pinned_or_ineligible_line_never_moves`; `tests/test_fusb302_scan.cpp: test_direct_plug_dark_first_line_moves_the_rd_at_the_first_dwell, test_direct_plug_slow_waker_is_found_in_the_longer_pass, test_a_forced_or_pinned_line_is_never_moved_by_the_fallback`; rerun: NOVOO 100W on the top plug, `pd-reread` with no line |
| `vbus-cut-rp-stays` | A shared-port charger that, with a phone on its other port, cuts VBUS on our port and keeps its Rp on the line (NOVOO GaN 100W 2C1A, port C2, the K2 top plug direct, a phone on the A port, 2026-12-16). Signature (behaviour, no VID:PID): plain 5 V with no PD, our single Rd steady on one line, then VBUS falls under 3 V while the comparator still sees the Rp on that line. Any move of the Rd off that line reads to the charger as the sink leaving: it restarts the port and cuts its other port with it. With the old handling the K2 did that itself: the VBUS-low detach, a dark re-attach, and the `direct-plug-one-line-wake` schedule moved the Rd CC1 -> CC2 at 1.5 s and back at 3.0 s, so the charger restarted every 14.4 s and the phone on the A port lost power each time | Behave like a phone: the VBUS-low detach with the Rp still on our Rd's line, no PD on that attach, and an Rd that is ours (not inline, no Ra, no pin) marks the line (`pd::CutHold`, `pd_rdseek.hpp`). The re-attach within 2 s (`kCutReattachMs`) goes back to that line and holds it: no line trial, no Rd seek, no CC window recheck, no idle-wake dark-attach release, no Link-page dark-port wake. No back-off. Log `[PD] Rd stays on CC<n>: VBUS went off with the Rp still on and no PD, no line trial`. The hold ends when VBUS comes back (log `[PD] VBUS back on the held CC<n> (<mV> mV)`), when the Rp goes (CC detach), at any other detach, or at an attach on another line. The Link page Charger slice reads `VBUS cut` with a WARN pill, `Rp kept, no VBUS`, `Rd held on CC<n>`; `pd status` ends with `VBUS cut, Rd held on CC<n>` (`cut_line`). Host-tested, not yet hardware-verified | `tests/test_linefallback.cpp: test_a_cut_with_the_rp_kept_holds_the_line_for_the_next_attach, test_the_cut_hold_needs_the_rp_our_rd_and_no_pd, test_the_cut_proof_expires_and_another_line_takes_nothing`; `tests/test_fusb302_scan.cpp: test_a_vbus_cut_with_the_rp_kept_holds_the_rd_on_its_line, test_a_vbus_cut_hold_survives_the_idle_wake_setting, test_the_cut_hold_needs_the_rp_kept_and_no_pd`; `tests/test_ui_connection_page.cpp: test_auto_wake_never_over_a_vbus_cut_hold, test_charger_slice_follows_a_vbus_cut_hold`; rerun: NOVOO GaN 100W 2C1A port C2 on the top plug with a phone on the A port |
| `idle-dark-wakes-on-rd` | A power bank that idles with VBUS 0 and no Rp: Baseus 100 W bank, 2026-11-23, top port, D+/D- 1.61/1.69 V, CC1 8 mV, CC2 1.55 V steady. It shows no standby-signature pull-up, so `slow-rp-wake`'s detector never fires, and the empty port's CC2 bias net reads 1.64-1.71 V, so no level tells the two apart. A CC cycle with no Rd of ours never wakes it. Presenting Rd (the remote's pd-reread, `fusb302::reread_start`) wakes it every time | The Charger overview tries once per page open on any dark port with no inline / sink evidence (a DRP or waiting Rp included) (`conn::wake_candidate`, `Ui::wake_source()`): present Rd and read, never inline. Refresh, Reset & re-read, the Tools Reset link and the remote's `action 1` with no contract take the same path. A replug re-arms one more try, and the release of the woken attach does not (max 3 per page open) | `tests/test_ui_connection.cpp: test_wake_candidate, test_auto_wake_once_per_page_open, test_auto_wake_flips_are_capped`; `tests/test_ui_connection_page.cpp: test_wake_any_bank_idle_port_wakes_once, test_wake_any_never_inline_or_blocked, test_wake_any_own_release_is_not_a_replug`; `tests/test_fusb302_scan.cpp: test_reread_wakes_a_bank_that_slept_after_a_hard_reset`; rerun: Baseus 100W bank on the top port, Charger overview |
| `sleeps-after-hard-reset` | A source that answers the K2's sink Hard Reset (sent on a K2-owned contract by Reset & re-read) by dropping VBUS and falling asleep in DRP idle (CC1 0, CC2 ~2 mV to 1.5 V, VBUS 0), instead of coming back after tSrcRecover. Nothing is read after the reset. Seen 2026-11-23 with the same bank (`idle-dark-wakes-on-rd`) | `pd::HrRecovery`: VBUS still dark 1960 ms after the reset (2385 ms out of EPR) triggers one `Ui::wake_source()` (Rd + read). A source whose VBUS returned is left alone. A source that keeps its Rp through the reset holds the attach, so the Rd path refuses and the rescan's CC cycle is the fallback (hardware-unverified). It never runs inline | `tests/test_pd_passive.cpp: test_hr_recovery`; `tests/test_ui_connection_page.cpp: test_link_reset_sleeping_source_falls_back_to_one_wake`; `tests/test_fusb302_scan.cpp: test_reread_wakes_a_bank_that_slept_after_a_hard_reset`; rerun: Baseus 100W bank, Reset &amp; re-read on a K2-owned contract |
| `cable-limited-offer` | A source whose Source_Capabilities_Extended PDP (the claim) is well above the best power its Source_Capabilities offer, with nothing offered above 3 A. It holds the current at 3 A because it reads no e-marker on the plug (CUKTECH 10 GaN Ultra 120 W C1, NOVOO RG100 100 W). The ASUS 30 W, offering 33 W of a 30 W claim, does not match. Evidence 2026-11-11: CUKTECH claim 120 W, offers max 60 W (20 V 3 A), generic 5 A spoof gives 20 V 5 A and PPS 5 A. NOVOO claim 100 W, offers 60 W fixed / 63 W PPS, generic 5 A spoof gives 20 V 5 A and PPS 21 V 5 A (105 W), no SVIDs. ASUS claim 30 W, offers 30 W fixed / 33 W PPS, nothing to unlock. The NOVOO reports VID 0x2FE6 in Source_Capabilities_Extended and 0x2F16 in Discover Identity (labels only) | This offer shape decides the planned re-attach (`rdintent::plan_reattach`), never SVID 0x2717. `cable_limited` = claim >= best offered power + 10 W (`kClaimMarginW`) and no PDO above 3 A (`kCableCeilingMa`). The claim comes from the held Source_Caps_Ext PDP, awaited in the run's arm step 4 for at most 1 s. The START preview promises the blink only when the claim is already held. With no claim the fallback `cable_limited_no_claim` fires on the shape alone: top fixed PDO 20 V at exactly 3.00 A and nothing above 3 A. A self-powered START with a spoof claiming 5 A or more and Rd pinned on CC2 plans one blink (the Ra stays, the K2 dies in the VBUS dark, the comeback boot answers the fresh attach). Every other case goes straight on, with no blink and no warning. Host-tested (`tests/test_rd_intent.cpp`, `tests/test_ui_charger_test.cpp`), not yet hardware-verified | `tests/test_rd_intent.cpp: test_the_offer_below_the_claim_is_a_cable_limit, test_the_no_claim_fallback, test_the_planned_reattach_gate`; `tests/test_ui_charger_test.cpp: test_planned_reattach`; rerun: CUKTECH 120W C1 or NOVOO 100W, self-powered START with a 5 A spoof, PLUS boot |
| `shared-bus-split` | A shared-bus splitter (Anker 2-way USB-C splitter behind a Baseus 140 W, 2026-11-09) whose OTHER output carries a PPS sink. The K2's own port then carries that output's voltage under a 5 V contract: Requested PDO 1, Accept + PS_RDY, but VBUS reads 7.55-7.60 V the whole time (the other device's PPS level, ~8.7 V, sets both ports; the 5 V contract is not honoured). Signature (behaviour, no VID:PID): PS_RDY at PDO 1 with VBUS outside vSafe5V for the whole attach wait, then the splitter cuts VBUS and Rp when the wait runs out. Seen only behind the Baseus 140 W top port: behind a CUKTECH C3 and an Anker Prime 100W the same splitter showed no shared-bus voltage (2026-11-10) | The charger-test attach wait (`kAttachContractMs`) fails the unit as `Reason::WrongVoltage` ("wrong voltage on 5V contract", reason 43) with the HIGHEST VBUS seen during the wait as the measured value. It no longer reads "no PD after re-attach" (NoReattach stays for no caps at all). A source-side Rp drop during the wait restarts the wait once (`slow-rp-wake` standby comeback). Fixed in 7d892ed, host-tested (`tests/test_charger_test.cpp`), hardware check pending | `tests/test_charger_test.cpp: test_pd_attach_5v_contract_held_at_wrong_voltage_fails_wrong_voltage, test_pd_attach_5v_contract_then_rp_cut_before_timeout_fails_wrong_voltage`; rerun: Anker splitter behind the Baseus 140W with a PPS phone on the other output, charger test PD |
| `pps-off-at-no-load` (suspected) | A source that turns a PPS output off when the port draws next to no current (Anker 2-way USB-C splitter behind a Baseus 140 W, 2026-11-10). Signature (behaviour, no VID:PID): Request for a programmable PDO -> Accept, no PS_RDY. VBUS starts falling ~46 ms after the Accept and reaches ~2 V within ~250 ms at ~0 mA. The sink gives up ~800 ms later, and the port restarts ~2.3 s after that. Fixed rows and EPR rows on the same source pass, and a phone that draws current holds the same PPS levels. 2026-11-10: seen only behind the Baseus 140 W. Behind a CUKTECH C3 and an Anker Prime 100W the splitter held its PPS, so the feeding charger (Baseus port balancing) is now the first suspect, not the splitter | A programmable (PPS / SPR AVS / EPR AVS) row ends Skip / `Reason::NeedsLoad` ("needs load", reason 44), not Fail / "source lost", when three things hold: it was Accepted, it never saw PS_RDY, and then it lost its output with VBUS under 85 % of the row's level while the port drew under `kNeedsLoadMaxMa` (50 mA) the whole row. Measured = the collapsed VBUS. Current drawn (Inline), a seen PS_RDY, a Hard Reset, a Reject and fixed rows keep their reasons. The levels after it still run (no chain skip). Status: suspected. The no-load cause is not proven (diagnosis Step 1 in `docs/ROADMAP.md`), and the skip is recorded ahead of it. Host-tested (`tests/test_charger_test.cpp`), hardware check pending | `tests/test_charger_test.cpp: test_pps_accepted_then_dropped_at_no_load_is_needs_load`; rerun: Anker splitter behind the Baseus 140W, charger test PPS rows |
| `budget-reannounce-mid-run` | A shared-port splitter (Anker 2-way USB-C splitter behind a Baseus 140 W, 2026-11-09) re-splits its power budget while the sink holds a level. It re-announces a SHORTER list mid-run: 5 V 1.5 A, 9 V 3 A, 15 V 3 A while the K2 held 15 V. The sink answers the new list with a Request for the PDO it holds (PDO 3). The source Accepts it 16 ms later, and PS_RDY follows far later (about 124 ms after the Accept in this capture; VBUS stayed 14.85 V meanwhile) | The signature detects it (Source_Capabilities received while a Request or a transition is pending, or while a hand-back to 5 V is wanted), never VID:PID. The sink state machine is the single gate for Requests (`pd::Sink`). A hand-back to 5 V asked while a Request or transition is in flight is held (`release_pending_`) until PS_RDY, Reject or Wait, then sent as one Request for PDO 1. A re-announce that arrives while a hand-back is wanted is answered with PDO 1 directly. After the release's PS_RDY the sink verifies VBUS against vSafe5V (4.75-5.5 V). After 1.5 s without VBUS falling it sends the PDO 1 Request again (up to two retries), then a sink-initiated Hard Reset (`status().verifying` keeps the charger-test release window open; the runner reads the sink's own Hard Reset as a recovery, not a lost source). A self-powered K2 (`never_hard_reset`) still retries but sends no Hard Reset: the sink ends Failed and the run reports unsafe, so the user unplugs. Verification needs a live VBUS feed (monitor online). Fixed in 3d8fa2c (sink) and aaa4756 (runner), host-tested (`tests/test_pd_sink.cpp`, `tests/test_charger_test.cpp`), hardware check pending. **Re-announced list in the charger test** (user decision 2026-11-09: re-plan, do not give up; seen again 2026-11-10: with a device on the other output the splitter re-announced 5 -> 4 PDOs a few seconds after the attach). A mid-run re-announce with the same wire revision is followed unless one of these excluded cases applies: VBUS dark, no list back within `kCapsReturnMs`, the `preauth_tail` window, EPR entry/exit (`epr_stage_ == 2`) or a partial EPR list. `Runner::follow_list` then re-plans PER ROW instead of ending the unit as "offers changed". Rows the new list still offers take the new slot and PDO word (a 15 V row at a raised 3 A word asks at that word). Rows with no offer are skipped with `Reason::Withdrawn` ("withdrawn by source"). The row in flight finishes if its own slot still offers it. Otherwise it ends withdrawn and is released to 5 V through the sink's single-Request gate. A withdrawn PDO that comes back revives its rows (pending again) while the unit has not ended. Several re-announces in one run are normal: each one re-plans, is logged `[TEST] re-plan: <n> rows follow, <m> withdrawn, <k> back`, is counted in `Evidence::rebalanced` and is noted "SOURCE rebalanced Nx" on the results card. Another wire revision, or no list back within `kCapsReturnMs`, stays `CapsChanged`. A same-revision list that drops EVERY pending and in-flight row is a re-split like any other (2026-11-17, see below): the rows are `Withdrawn`, counted in `Evidence::rebalanced`. A complete `EPR_Source_Capabilities` re-split (run A6) goes through the same per-row re-plan. Only a partial chunk or `epr_stage_ == 2` stays excluded. **Restart rules** (user decision 2026-11-09): settle first. No Request goes out until the list has been unchanged for `kListSettleMs` (1500 ms), and each list inside the window restarts it. Once settled, the row in flight restarts at its new slot/current word (not a try), else it is withdrawn and released to 5 V. Before the PD unit closes, the Withdrawn rows are re-checked against the list in force (after a settle), and the ones offered then run at the new slot/word. If the list still lacks them, the unit stays open for `kWithdrawnWaitMs` (15 s: two of the splitter's ~6.6 s re-announce periods plus the settle window) for the offer to return, then closes with the rows Withdrawn. No counter gives up. A rebalance never fails the row that was running and sends no Request before the pending one finishes | `tests/test_pd_sink.cpp: release_waits_behind_the_reannounce_request, release_to_5v_is_verified_then_retried_then_hard_reset`; `tests/test_charger_test.cpp: test_midrun_reannounce_dropping_one_offer_replans_per_row, test_a_withdrawn_pdo_that_comes_back_revives_its_rows, test_two_lists_300ms_apart_send_one_request_after_the_second_settles, test_resplit_dropping_the_pending_top_rows_waits_then_ends_withdrawn, test_resplit_with_another_spec_revision_is_still_caps_changed`; rerun: Anker splitter behind the Baseus 140W with a device on the other output, charger test PD |
| `no-afc-fcp-after-qc3` | A USB-A port that, after a QC3 session (QC3 or QC3B rows, continuous mode), answers neither AFC nor FCP until its output cycles (CUKTECH 10 / 120 W USB-A, 2026-11-11, A/B on v1.0-390 and v1.0-410). Signature (behaviour, no VID:PID): the same port in the same session passes AFC 9 V / 12 V and FCP 5 V / 9 V when `afc,fcp` run first (one run on each build). It fails them as "unsupported at 5.12 V" / "source lost" when `qc2,qc3,qc3+` ran before (one run on each build; QC2 and QC3 themselves pass). The same two builds agree, so it is the charger, not a firmware regression. A `qc3+,afc,fcp` order failed AFC / FCP on one of the two builds and passed on the other, so a QC3+ probe alone is not proven to start it | None in the runner: the default unit order runs AFC and FCP before QC3 and avoids the state. A custom unit order with QC3 first gets "no response" rows for AFC / FCP. Those rows are the charger's, not a K2 finding, so file them as the charger's. Re-run `--units afc,fcp` after the output cycled (unplug the charger or the A-to-C cable) to tell the two apart. The cause is not isolated (no D+/D- capture of the state). The working hypothesis, not a fact, is that the port stays in its QC3 mode until VBUS drops. Hardware evidence only, no host test | `tests/test_charger_test.cpp: test_default_order_runs_vendor_modes_before_pd_before_legacy`; rerun: CUKTECH 120W USB-A, `--units afc,fcp` after the output cycled |
| `fc-holds-after-bus-reset` | After FCP raised VBUS (12 V), the K2's 500 ms D+/D- 0 V reset does not bring it back. VBUS stayed at 12.1 V for 9 s. A PD Soft_Reset and a PDO 1 Request then returned 5 V within ~150 ms (IQ4 / Anker Prime 100W, PC-powered K2, `--units fcp,scp`, 2026-11-11). Seen once. The self-powered full run of the same day went on from FCP to SCP 5 V | Since 7affaee8 (2026-11-21) a release that leaves VBUS up falls back to an Rd off (the source sees a detach and drops to 5 V). Only a port that stays up through that, or an inline load, ends the run Unsafe "5V release failed" after the 8 s Releasing window | `tests/test_charger_test.cpp: test_release_that_leaves_vbus_up_falls_back_to_an_rd_off`; rerun: Anker Prime 100W, PC-powered K2, `--units fcp,scp` |
| `output-reset-after-unanswered-scp` | Detects SCP and answers at 5 V, does not follow the 10 V 2.25 A request (row timeout at ~5.0 V), then cuts VBUS to 0 for ~70 ms and starts a fresh PD attach (Source_Capabilities id 0) (IQ4, 2026-11-11, PC-powered K2). A self-powered K2 dies in that cut: three reboots, then the reboot budget skips the rest of SCP | The row fails `timeout`. With the K2 self-powered, the reboot budget (`RebootLimit`) carries the run on. A PD-silent Legacy unit whose source cut its output during a release waits after VBUS returns before its next row, so the announcement is not read as "PD active" (UGREEN X865, 2026-11-15). The wait is `kRestartCapsMs` 1 s with no frame, else `kLegacyQuietMs` after the last frame, and `kRestartSettleMs` 10 s at most. That wait is the charger's reset, not the K2's, so it stays. Since 2026-12-10 the wait (also before a cut row's retry) lasts at least a fresh PD-silent attach's settle, SteadyMs + FirstWaitMs (1.5 s) from the comeback. The X865's D+/D- block is back later than its VBUS, and a UFCS retry ~0.2 s after the comeback found D+ high (UGREEN X865 test 30, see its entry). Since 2026-11-18 a setpoint acked with VBUS flat for 2 s ends the row as "acked, no change", and the unit's other raise rows are skipped (Baseus 140 W Deep run: SCP 10 V, 12 V, 4.5 V each spent 12 s plus ~10 s of reset) | `tests/test_charger_test.cpp: test_reboot_budget_skips_the_unit_on_the_third_loss, test_ufcs_after_a_port_restart_waits_like_a_fresh_attach, test_legacy_restart_wait_is_bounded_and_a_load_still_refuses`; `tests/test_fc_engine.cpp: scp_acked_write_with_flat_vbus_ends_early`; rerun: Anker Prime 100W, self-powered K2, charger test SCP |
| `scp-16bit-set-stored-not-applied` | An SCP adapter whose 16-bit voltage set takes effect only from a multi-byte write. `0x1B, 0xB8, 2, hi, lo` (+CRC) applies it and VBUS follows. Single-byte writes to 0xB8/0xB9 are acked and dropped, and 0xB0/0xB1 is stored and never applied (a boundary). 0xA8/0xA9 is the measured output, 0xB8/0xB9 the applied set. Baseus FH22 USB-A, 2026-12-08: 0xB8 = 5100 / 5300 followed, then the engine path 10 V 3/3 at 10.009-10.010 V and 12 V 3/3 at 12.010 V, back to 5.0 V each time. 4.5 V is held at the 5 V floor, readback 5000. Single-byte tries that changed nothing: 0xA0/0xA1 bits, 0xB4/0xB5, 0xCC/0xCD, 0xCE/0xCF, output re-enable, small steps, FCP 0x2C = 10 V | Every SCP set also sends the multi-byte 0xB8 write. A NACK is ignored, and the single-byte 0xB0/0xB1 and the 8-bit 0xCA writes stay for the other adapters. A row whose readback never shows the target is a skip "set not taken" (`fc::Fail::SetIgnored`). That means flat VBUS, or VBUS settled on a readback that is not the target for 1 s (`Engine::scp_clamped`, the 4.5 V row after 12 V). The readback showing the target with VBUS flat stays the charger's fail "acked, no change" | `tests/test_fc_engine.cpp: scp_fh22_follows_10v_through_the_multibyte_set, scp_fh22_ignored_16bit_set_is_set_not_taken, scp_acked_write_with_flat_vbus_ends_early`; rerun: Baseus FH22 140W USB-A, charger test SCP |
| `qc3-floor-above-3v6` | A QC3 charger whose continuous mode stops above the 3.6 V the protocol allows. Down pulses move VBUS to its floor and then nothing: OnePlus 120W, 2026-12-15 (1.4.2-1023), asked 3.6 V from 9 V, VBUS fell to 5.025 V in 0.6 s, then every batch of 7 down pulses moved it 3 mV or less for 12 s, until the row timed out and the deep sweep failed with 0 points. The Baseus 140W goes down to 3.6 V | QC3 only (not QC3+). After 3 settled down pulses with VBUS moving less than 30 mV, above the target, from a charger that answered down pulses in this session or that sits at vSafe5V, the engine names the floor (`[QC3] floor N mV`), stops pulsing, holds the session Active there, and restores the pulse step learned before the batch that ran into the floor, at least the nominal 200 mV. The QC3 deep sweep then starts at the floor (rounded to 100 mV), runs to its top and passes with a caution (`Reason::QcFloor`, "floor 5.0V (QC3 allows 3.6V)"). The Trigger tool's State row reads "Floor 5.0V". A fixed QC3 row below the floor still fails | `tests/test_fc_engine.cpp: qc3_floor_above_target_is_held_active, qc3_without_floor_reaches_3v6, qc3plus_names_no_floor`, `tests/test_charger_test.cpp: test_qc3_sweep_starts_at_the_chargers_floor`; rerun: OnePlus 120W and Baseus 140W, Deep run with QC3 |
| `qc3plus-steps-per-burst` | A QC3+ answer in QC3-sized steps: the output moves ~200 mV per burst of 40 us pulses, not 20 mV per pulse. Huawei 100W USB-C (HW-200500C02), 2026-12-17, 1.4.2-1094: 10 pulses +213 / +212 / +216 mV, 4 pulses +216 mV, 50-pulse batches two to four steps; settled levels are whole ~213 mV steps. The Xiaomi 20K bank's QC3+ ramps land on the same 200 mV grid. A long batch then reads as 5-13 mV a pulse: the loop learnt 10 mV, sent 335 pulses where ~200 reach 9 V and crossed the open-loop bound ("overvoltage" at 9.29 V on 9 V, 12.2 V on 12 V). Its USB-A port, same day: the same up steps landed just short of the bound (learnt 12 mV, 8.59 V before the last 19 pulses), and down pulses move ~213 mV each, not per burst: 11 pulses took 5.16 V to its 4.0 V floor, 147 pulses sized by the up step sank 9 V onto it, and 5 V failed "voltage not reached" | The learnt QC3+ step never drops below the nominal 20 mV (`Engine::qc3_poll`, clamp [20, 80] mV): a smaller one only asks for more pulses than the target needs. QC3+ down keeps a step of its own (`qc3_down_mv_`, 20-240 mV): until it is learnt, and while it is QC3-sized (100 mV or more), down goes one batch at a time sized at 210 mV a pulse, ending at most one such step under the band. The open-loop bound and the 110 % guard are unchanged. Grade (user 2026-12-17): the engine names the step (`Engine::plus_coarse_mv`, `[QC3+] steps N mV, not 20 mV`: a settled up batch of 150 mV or more at 2.5x the nominal per pulse, or a QC3-sized down step) and every QC3+ row past the 5 V entry reads Caution "steps 210mV, not 20mV" (`ct::kPlusCoarseVerdict`, one line to Fail) | `tests/test_fc_engine.cpp: qc3plus_burst_stepping_charger_is_not_overdriven, qc3plus_down_steps_learnt_on_their_own, qc3plus_plain_descent_time, qc3plus_realistic_chargers, qc3plus_fine_steps_are_not_coarse`, `tests/test_charger_test.cpp: test_qc3plus_coarse_steps_read_a_caution`; rerun: Huawei 100W USB-C and USB-A, Xiaomi 20K bank, charger test QC3+ (Medium and Deep) |
| `no-load-output-floor` | With no load the output stops at a floor above the protocol's minimum while the setpoint goes on down. Huawei 100W USB-C, 2026-12-17, 1.4.2-1094: QC3 stops at 4.01 V (asked 3.6 V) and wanders +-10 mV there, SCP 3.4 V acked and held at 3.99 V, PPS 3.6 V levels off at ~4.0 V | QC3: the still clock restarts only on a 30 mV move (a 15 mV wander held one up pulse off the floor for 9.8 s); the floor restores max(step before, 200 mV). No cap on down pulses: this charger's fast down batches moved VBUS by about half the pulses (24 pulses from 9 V moved 2.84 V), so a count cap names a false floor. SCP: a down set whose VBUS came toward it, or sits at a floor already found, and holds within 50 mV above its band for 1 s (2 s after the write) ends "set not taken" with the session held (`Engine::scp_floored`, `[FC] SCP floor N mV`); the deep sweep counts the point untaken and goes on. When untaken points come before the first one taken and that one is set above the listed min, the sweep's range starts at the level it read (to 100 mV) and its pass reads Caution "floor 4.0V, above min" (Reason::ScpFloor, user 2026-12-17) | `tests/test_fc_engine.cpp: qc3_climbs_off_a_soft_floor, qc3_lossy_down_pulses_reach_3v6_without_a_floor, scp_down_set_below_an_output_floor_is_not_taken, scp_slow_descent_is_not_a_floor, qc3_floor_above_target_is_held_active`, `tests/test_charger_test.cpp: test_scp_sweep_over_an_output_floor_passes_with_untaken_points, test_scp_sweep_untaken_point_mid_range_is_no_floor`; rerun: Huawei 100W USB-C, Deep run with QC3 and SCP |
| `pps-withdrawn-after-timeout` | After its own PPS timeout Hard Reset (no PPS Request for tPPSTimeout) the source sends its list again without the PPS APDO and keeps it out until the next attach. Baseus Blade H1 HD 20K 100W bank, 2026-12-16, 1.4.2-1040-9b93eb65, USB-C port, K2 top plug direct, EPR spoof, PD Spec chained after a Deep run: the PPS timeout item held PPS 5.0 V; 16.1 s after the last Request VBUS fell from 10.3 V to 4.98 V and the source Hard Reset; the list came back as 5 PDOs, `5/9/12/15V 3A, 20V 3.25A`, the PPS 3.3-13 V 5 A gone (`caps changed: PDO removed pdo=6`); the run stopped "source list changed" at 300 s and saved nothing. The plain re-attach at the run's end (no cable identity) listed a PPS APDO again (3.3-20 V 3 A) | PD Spec: the PPS timeout item judges the Hard Reset as before. A list after it that is the run's list without its PPS APDOs (every other object the same, in order) is a finding, "PPS withdrawn after timeout until re-attach" (the check's b bit `kKaPpsWithdrawn`, kept on the card; the K2 Results toast, the web report and `pdspec_blob.py` name it). The K2 then re-attaches once (Rd off, VBUS dark, Rd back: the Detach family's gap, judging nothing) and compares again; the run goes on to the Hard Reset and Detach families and saves. Still different after the re-attach, or a list change anywhere else: the run stops as before. A stopped run logs why it saved nothing (`[PDSPEC] not saved: ...`, `k2_remote pd-spec` NOTE). Host-tested only: whether the re-attach with the cable identity brings back the 5 A list is not seen on hardware | `tests/test_pdspec_engine.cpp: pps_withdrawn_after_the_timeout_reattaches_and_goes_on`; rerun: Baseus Blade H1 HD 20K bank, Deep charger test with Then PD Spec, EPR spoof |
| `reannounce-after-own-release` | Reads the K2's D+/D- release (the fc engine's reset to 5 V) as a re-plug. It announces Source_Capabilities to the PD-silent sink again, first frame 0.1 to 0.5 s after the release, VBUS at 5 V all along. IQ4: 53 s FCP+SCP+AFC run, three detach/attach cycles of ~10.7 s each. The SCP 10 V row was skipped "PD active: use QC port" 27 ms after its request, on a frame the source sent for the release before it. No PD register or CC reading backed the refusal | The first release of a PD-quiet silent attach is watched for `kOwnReleaseCapsMs` (1.5 s). A frame in it is the source's answer, not PD traffic. The unit waits in place for `kLegacyQuietMs` of quiet (`kOwnReleaseSettleMs`, 12 s, at most), and the link guard lets the next request through, with no Rd cycle. A source quiet in that window is not watched again in the attach. Frames before the release are real PD and still skip the unit. Hardware (IQ4, 2026-11-21): waiting in place does not help. Every release floods for 3 to 15 s (103 s run vs 53 s). QC releases do not provoke it, so the difference is the source's own mode exit, not our release code, which is one path for all protocols. So the fix is to release less often: the SCP rows of a unit are retargets in one session (the engine keeps a detected or no-change session for the next row, `kScpHoldMs`), and `chain_level` knob 0 turns it off | `tests/test_charger_test.cpp: test_own_release_watch_only_when_the_attach_goes_on, test_scp_rows_are_not_pd_active_after_our_own_release, test_legacy_units_chain_through_the_sources_reannounce_after_a_release, test_scp_no_change_held_session_takes_the_next_rows`; `tests/test_fc_engine.cpp: scp_kept_detect_session_takes_the_next_rows`; rerun: Anker Prime 100W, charger test FCP + SCP + AFC |
| `goodcrc-without-txsent` | Not a charger quirk: the K2's FUSB302. The source GoodCRCs a message (the GoodCRC with our MessageID is in the RX FIFO) but the chip raises neither TXSENT nor RETRYFAIL. Seen on every traced Get_Source_Cap_Extended up to 2026-11-12 (Anker IQ4, NOVOO, UGREEN, CUKTECH, OnePlus, ASUS, TOPADRE), and now and then on other types. The Diag row said "K2 send failed" | `transmit()` looks in the RX FIFO from its second poll (`rx_ack_peek`). Our SOP GoodCRC counts as sent (`TxResult::RxGoodCrc`, trace "GoodCRC in the RX FIFO"). Any other frame found there is held, and `service()` delivers it first | `tests/test_fusb302_scan.cpp: test_tx_takes_the_goodcrc_in_the_rx_fifo_as_sent, test_tx_takes_a_goodcrc_that_was_still_arriving, test_tx_holds_another_frame_from_the_rx_fifo_for_service`; rerun: any charger, Get_Source_Cap_Extended in a Link read |
| `revision-below-offer` | The Get_Revision answer is lower than what the offer proves. It reports 3.1 but offers an SPR AVS APDO (PD 3.2), reports 3.0 with EPR (3.1), or reports anything under 3.1 (Revision is itself a PD 3.1 message). The signature detects it: the answer against the offer's proven version (`k2::pd_version::derive`, golden cases `tests/fixtures/pd_versions.txt`). No charger is named | The Results headline shows the HIGHER, offer-proven version with a mark (`PD3.2*`). The step Detail's Revision row and the summary say both (`reports Revision 3.1, offers SPR AVS (3.2)`). An answer equal to or above the proof shows the answer, unmarked. The evidence is read at run start, so an answer that comes later in the run is not applied | `tests/test_pd_version.cpp: test_the_golden_versions, test_answer_against_the_offer` |
| `two-step-list` | Two-step list: AVS added ~0.4 s after attach. After every attach (the first one, each re-attach of a run) the source sends a shorter list first and the full one about 0.4 s later (UGREEN 65W, 2026-12-09, b94a192b: 6 PDOs, then 7 with the AVS 388 ms later; likely the same mechanism as `avs-after-skedb`). A tool that keys anything on the list on the wire at the attach keys it on the short list. PD Spec's chained run saved its section to a new card made from the 6-PDO list, and that card's run file was refused ("no charger test") | PD Spec keys its card on the list its start settle window settled on (`PdSpecSession::on_settle`, the first window: unchanged for `kCapsSettleMs`), not on the caps at `start_run`. A chained run saves to the charger test's own card (`start_chained(..., card)`). The end-of-run windows only compare. Host-tested (`tests/test_ui_pdspec_tool.cpp`). **Verified on hardware** 2026-12-09 (970a5ed1: `card key: settled list fp=0A26A804 (start fp=06D1B4D6)`, the chained run saved on the charger test's card 13) | `tests/test_ui_pdspec_tool.cpp: test_save_keys_on_the_settled_list, test_chained_save_goes_to_the_charger_tests_card`; rerun: UGREEN 65W, charger test then PD Spec (chained) |
| `rp-cycling-hears-sop-prime` | In passive the source cycles its Rp (on ~5.5 s, off ~6 s). An e-marker scan (VCONN and SOP' from the K2) that runs while the Rp is on is heard on the source's CC wire, and the source Hard Resets 180 ms after the Rd (Lenovo C135, 2026-11-03, bb16c40; suspected, not proven) | START skips the scan when a source's Rp is on the wire or VBUS is at 0.8 V or more (`pd::start_scan_wanted`, `fusb302::rp_on_line()`) and presents Rd first. The card then says "cable not read, default limit 20 V/3 A" | `tests/test_pd_ccmode.cpp: start_scan_only_on_a_dead_line`; `tests/test_fusb302_scan.cpp: test_rp_on_line_sees_a_source_and_leaves_the_chip_alone`; rerun: Lenovo C135 with a chipped cable, START |
| `reset-after-rescan` | Re-announces Source_Capabilities 1.4 s after the K2's in-contract rescan (CC cycled 150 ms) and Hard Resets 28 ms after them when no Request comes (Lenovo C135, 2026-11-03, 474449f) | The sink answers a re-announce nobody asked for with a Request: the same position if still offered, else PDO 1 (b7952eb; hardware: Request 1.7 ms after the caps, Accept, PS_RDY, no Hard Reset) | `tests/test_pd_sink_getcap.cpp: test_an_unsolicited_announce_still_gets_its_request`; rerun: Lenovo C135, charger test PD then legacy (the handover rescan) |
| `qc-follows-ping-level` | A QC-only bank reads the AFC master ping (D- 2.0 V with D+ 0.6 V) as the QC2 12 V code: VBUS leaves 5 V ~505 ms after the AFC start and climbs ~120 mV/ms toward 12 V with no AFC answer (Xiaomi 20K, 2026-11-07, five recordings) | Every AFC exchange logs `[AFC] n= tx= rx= vbus=`. A first exchange that gets no slave ping is retried once after D- sat low for 100 ms, then the session ends Unsupported while unacked (d2890dd3); the 110 % guard still aborts a real rise. Not yet run on the bank | `tests/test_fc_engine.cpp: afc_ends_on_the_first_unanswered_exchange, unacked_rise_is_unsupported_afc`; rerun: Xiaomi 20K, `--units afc` |
| `qc-only-unacked-rise` | A QC-only source follows D+/D- levels and moves VBUS on the AFC / FCP / SCP handshake levels alone, never answering the protocol (Xiaomi 20K, 2026-11-07: AFC 9 V at 9.69 V, SCP rows at 6.7 V; Baseus Blade HD 100W, AFC 9 V at 8.30 V) | An AFC / FCP / SCP session that never got a protocol answer ends Unsupported whatever VBUS did, and that protocol's later rows are skipped as unsupported. A real overvoltage still aborts and drops the lines; once the charger has answered, an overshoot stays an overvoltage. VIVO follows the same rule on its guard path (435c448d) | `tests/test_fc_engine.cpp: unacked_rise_is_unsupported_afc, unacked_rise_is_unsupported_fcp, unacked_rise_is_unsupported_scp, unacked_no_handshake_is_unsupported_fcp_scp, unacked_rise_above_the_ceiling_is_still_overvoltage`; rerun: Xiaomi 20K, charger test AFC / FCP / SCP |
| `ufcs-exit-cuts-vbus` | After Exit_UFCS_Mode the source drops VBUS (to 0.36 V) before it comes back at 5 V when the sink resets the data lines at once: a line low for 2 ms or more is a UFCS hardware reset (Baseus FH22 100W, 2026-11-07) | The UFCS rows share one session, so the exit happens once, at the unit's end. The Exit waits for the source's ACK (200 ms at most) before the bus reset. **Verified** on the FH22 2026-11-15 (`exit acked after 9 ms vbus=5006`, VBUS held 5.0 V until the K2's own detach) | `tests/test_fc_ufcs.cpp: exit_waits_for_the_ack, exit_without_ack_is_capped`; rerun: Baseus FH22 100W, `--units ufcs` |
| `cable-chip-silent-alone` | A cable whose chip pulls its VCONN pin down (an Ra) but does not answer the K2's VCONN-powered query when the cable is read alone; it answers once a source powers it (Baseus 100 W C-to-C cable, 2026-11-11) | The pull-down probe finds it after an alone scan with no answer (`raclass`), and the Cable tab and START log say "chip silent", not "no e-marker" (`k2/pd/cable_fact.hpp`). Limits unchanged: an unread cable keeps 3 A / 20 V | `tests/test_ra_class.cpp: test_the_measured_hardware_runs`; `tests/test_cable_fact.cpp: a_silent_chip_is_chip_silent_not_no_emarker`; rerun: Baseus 100 W cable alone in the bottom port, `k2_remote emarker probe --json` |
| `5a-without-emarker` | Offers 5 A (20 V 5 A, PPS 5 A) to a bare Rd with no SOP' exchange, against the rule that a receptacle source stays at 3 A until it has read a 5 A e-marker (NOVOO RG100, 2026-11-11, cold start and through a cable; CUKTECH 10 GaN Ultra 120W USB-C) | None in firmware: the charger-test finding and the PD Stress score item stay unmerged until a direct attach with SOP' listening confirms it | none: the finding is not built |
| `extra-apdo-on-get-source-cap` | Get_Source_Cap on a held contract lists one more PPS APDO than the attach list; a fresh attach (a re-attach or `pd attach`) gives the short list again. Related: with a cable identity the same charger adds that APDO at 5.1 A (`cable-gated-port`, OnePlus section). OnePlus 120W (1C1A), 2026-12-15, 1.4.2-1023-34a9aacd, 49-test mixed soak, K2 top plug straight into its USB-C port (no cable, A port empty), K2 Ra mode and spoof off: the attach list was 6 PDOs, `5/9/12/15/20V 3A, PPS 5-21V 3A`; every Get_Source_Cap on a held contract gave 7, adding `PPS 5-5.9V 3A` as APDO 6 (`pd-reread` get-cap only, `pd-reread` with identity and SVIDs, `pd-rescan` twice, one of them right after a `pd-reread`); each of the next re-attaches read 6 again | Both lists are real offers. Deep then PD Spec (the chain) starts on the asked list: a list that only adds APDOs to the card's is still the card's charger and the chain runs (`report_card::adds_apdos_only`; before, OnePlus 120W 1.4.2-1030 with the EPR spoof, 2026-12-16: "then PD Spec cancelled: list changed", card 6 PDOs, 7 at the PD Spec start). Any other difference still cancels the chain. The mixed soak keeps one caps reference per read path (attach, or asked on a held contract) and reports a difference between the two as a charger trait, not a caps change. A change within one path still fails | `tests/test_k2_mixsoak.py: test_asked_caps_have_their_own_reference`, `tests/test_list_tag.cpp: test_adds_apdos_only`, `tests/test_ui_charger_test.cpp: test_then_pd_spec_presents_the_runs_identity`; rerun: OnePlus 120W, mixed soak with `pd-reread` and `pd-rescan`; Deep with Then PD Spec and the EPR spoof |

## PD constraints that pull against each other

Attach, Auto-CRC, Request timing and Hard Reset handling serve chargers whose needs conflict: a longer listen-only window lets one charger's cable read through and makes another reset. Before changing any of them (`pd::kAttachSniffMs`, the sniff hold, `handle_frame`, `service()` cadence, the FUSB302 I2C timing, Hard Reset paths), read every row below. Keep every guard test passing and rerun the **Rerun on** setups before merge. A new conflict adds a row with its test. A guard test only covers what the `test_fusb302_scan` fake source models: until 2026-12-15 it did not resend un-GoodCRC'd messages, so the Baseus row below passed host tests and failed on hardware.

| Constraint | Breaks when | Guard tests | Rerun on |
|---|---|---|---|
| Caps that got our GoodCRC get a Request within 24-30 ms (`acked-caps-without-request`, `hard-reset-on-late-request`) | A path acks caps (Auto-CRC on) and nobody answers, or `service()` runs too seldom (the START wait at ~56 ms; slower I2C adds to every pass) | `tests/test_fusb302_scan.cpp: test_acked_caps_get_a_request_when_a_reread_attaches_on_a_known_line, test_caps_still_arriving_at_the_sniff_end_is_answered, test_hard_reset_latched_by_the_post_packet_read_is_handled` | Baseus 140W (~30 ms), OnePlus 120W: `pd attach`, Link Reset & re-read x3, no `Hard reset received` |
| Caps that arrive inside the attach sniff got no GoodCRC: drop them and answer the source's resend (~1 ms later) | Answering the un-GoodCRC'd copy: the Baseus 140W Hard Reset 35 ms after the first caps on 3 of 3 Link resets (1.4.2-926, 2026-12-14). Fixed by dropping on every sniff (1.4.2-930) | `tests/test_fusb302_scan.cpp: test_reread_attach_on_a_dark_line_answers_only_the_caps_retry, test_run_start_attach_answers_only_the_caps_retry, test_run_start_drops_a_queued_unacked_retry_too` | Baseus 140W, top plug: Link Reset & re-read x3, each logs `caps during the attach sniff had no GoodCRC: dropped` then `run start: request PDO 1` |
| The source's cable read (SOP' Discover Identity) must reach the cable without our GoodCRC on it, so Auto-CRC stays off until the cable answered or `kAttachSniffMs` (1000 ms since 90df523f, was 95 ms) runs out; after a tool Hard Reset the hold is `hr_sniff` (2500 ms) | A shorter window or an early Auto-CRC: "cable not read" in Charger Test and PD Spec. NOVOO 100W with an e-marked cable, 1.4.2-933 (2026-12-15): after our Hard Reset the charger asked the cable ~970 ms later and sent caps 12 ms after the cable's reply | `tests/test_fusb302_scan.cpp: test_attach_sniff_window_decodes_cable_before_caps_and_spoof_keeps_autocrc, test_reread_attach_sniffs_cable_even_after_prior_vconn_scan, test_reread_attach_on_passive_dark_line_sniffs_sop_prime_before_caps, test_live_hard_reset_preserves_emarker_when_source_skips_sop_prime, test_sop_prime_reply_retries_after_a_fifo_nak` | NOVOO 100W + e-marked cable: `pd attach` and Link Reset & re-read x3, `[EMARK]` line each time, contract back |
| A self-powered or pinned-Rd K2 turns Auto-CRC on from the attach and holds a 5 V contract (`caps-retry-window`) | The sniff or a passive path leaves the caps unacked for the source's 7-10 s: PD gives up, VBUS stays bare 5 V | `tests/test_fusb302_scan.cpp: test_self_hold_unanswered_request_never_sends_a_hard_reset` | OnePlus 120W, PLUS boot on the top plug |
| The passive idle path never transmits (`inline-do-not-disturb`) | A fix above that Requests on every caps, or recovers from a source Hard Reset, while the K2 sits inline | `tests/test_fusb302_scan.cpp: test_unacked_caps_stay_unanswered_in_the_passive_idle_path, test_passive_idle_stays_silent_through_a_source_hard_reset, test_inline_hard_reset_only_with_the_lab_flag` | Charger + phone inline: no K2 frames in the trace |
| A GoodCRC sitting in the RX FIFO counts as sent (`goodcrc-without-txsent`) | Waiting for TXSENT alone: false "K2 send failed" | `tests/test_fusb302_scan.cpp: test_tx_takes_the_goodcrc_in_the_rx_fifo_as_sent, test_tx_takes_a_goodcrc_that_was_still_arriving` | Any charger: Get_Source_Cap_Extended in a Link read |
| The run start asks PDO 1 once on the attached line, with no VBUS gate (`slow-vbus-ramp`, `late-source-caps`), and never a second Request while the first is in flight (`double-request-on-start`) | A VBUS gate before the first Request, or a re-request on every caps: the slow source is never answered, or the source gets two Requests and Hard Resets | `tests/test_pd_ccmode.cpp: start_requests_pdo1_once_without_a_vbus_gate, start_vbus_wait_holds_for_late_caps, start_vbus_wait_holds_while_the_start_request_is_in_flight`; `tests/test_pd_sink.cpp: release_with_pdo1_in_flight_sends_nothing` | Lenovo C135 and UGREEN X865, charger-test START |
| The Ra sits on CC1 at the charger's attach for its cable look (`cable-look-at-attach`), and the Rd stays on one line only, never both (`rd-rd-debug-accessory-latch`) | A boot, a pin move or the re-attach gap writes Rd on both lines (the source latches its Rp off), or writes the switches without the Ra first (the cable look misses it) | `tests/test_fusb302_scan.cpp: test_key_mode_never_presents_rd_on_both_lines, test_comeback_boot_never_writes_a_rd_less_switches0_and_has_the_ra_first, test_rd_glitch_drops_the_rd_keeps_the_ra_and_restores_the_pin`; `tests/test_bootmode.cpp: a_key_pin_moves_once_and_never_to_both_lines` | CUKTECH 120W C1 (self-powered START with the spoof) and OnePlus 120W on the top plug (PLUS boot) |
| A dark direct-plug attach tries the other line (`direct-plug-one-line-wake`), but the re-attach after a VBUS cut with the Rp kept stays on its line (`vbus-cut-rp-stays`) | Holding a line the cut did not prove: the NOVOO RG100 stays dark on CC1 (it wakes on CC2 only). Moving after a cut: the NOVOO 2C1A restarts its port every 14.4 s and cuts its A port each time (2026-12-16) | `tests/test_fusb302_scan.cpp: test_direct_plug_dark_first_line_moves_the_rd_at_the_first_dwell, test_a_vbus_cut_with_the_rp_kept_holds_the_rd_on_its_line, test_the_cut_hold_needs_the_rp_kept_and_no_pd`; `tests/test_linefallback.cpp: test_the_cut_proof_expires_and_another_line_takes_nothing` | NOVOO RG100 100W top plug, `pd-reread` with no line; NOVOO GaN 100W 2C1A port C2 on the top plug with a phone on the A port |
| A PPS down-step with no PS_RDY counts as done once VBUS settles in band (`no-psrdy-on-downstep`), and an output that stays above the target still ends in the sink's Hard Reset | Waiting for PS_RDY alone: the Lenovo step Hard Resets; trusting VBUS alone: a stuck-high output is held as a contract | `tests/test_pd_sink.cpp: pps_downstep_without_ps_rdy_is_ready_once_vbus_settles, pps_downstep_stuck_high_still_hard_resets` | Lenovo C135, PPS 3.3 V from 5 V |
| The active DCP check biases D+/D- to tell a short from a floating pair (`idle-bias-is-not-a-charger`), but no idle or check step puts D+ in the HVDCP entry window or forms a QC2 code (`idle-0.6V-enters-hvdcp`) | A check step that holds D+ at 0.6 V: a QC source enters HVDCP and a D- dip asks 12 V; no bias at all: a floating pair reads DCP | `tests/test_dpdm.cpp: test_idle_never_enters_hvdcp_or_forms_a_qc2_code, test_dcp_probe_steps_are_safe`; `tests/test_fastcharge_classify.cpp: test_active_dcp_check, test_floating_short_needs_the_active_check` | CUKTECH 120W USB-A (VBUS stays 5 V after a run), an Apple 0.5 A brick (DCP 5V) |

## Per charger

### Lenovo C135 (USB-C, own 20 V 5 A cable 17EF:A211)
- Offers: 5/9/12/15 V 3 A, 20 V 5 A, PPS 3.3–21 V 5 A. No >5 A offer to the K2 or to a Lenovo laptop (17EF:A4BE).
- `slow-vbus-ramp` (misread, see the table): the "VBUS at 0.47 V after 0.6 s of Rd from passive" of 2026-11-03 was the averaged VBUS reading lagging a step.
  - The wait loop now reads `power::sample_now()`.
  - Every judgement of a VBUS transition (START, the runner, the PD engine's guards, the fast-charge engine, the black-box VBUS trace) reads `power::vbus_fast_mv()` (latest sample, no 2.5 s average). `power::read()` stays for display.
  - Caps arrived at 12852 ms and a Hard Reset followed 57 ms later. The source's SenderResponseTimer (tSenderResponse, the C135 allows ~57 ms) ran out because no Request went out.
- `silent-sink-reset`: sends Source_Capabilities ~670 ms after Rd; with no GoodCRC it gives up after ~2.4 s.
- `no-psrdy-on-downstep`: Request PPS 3.3 V from 5 V → Accept, no PS_RDY, VBUS drained 5.0 → 2.1 V; our 1.5 s timeout then sent the Hard Reset.
- `reannounce-after-reset`: identical 6 PDOs after the reset stopped the run as "offers changed" (fixed).
- 2026-11-03, Black Box capture (bottom port, passive, nothing else attached): a PPS step 7.72 V → 3.3 V got Accept and no PS_RDY.
  - The 4 s deadline sent a Hard Reset. The source's output then collapsed to 0 V over ~9 s (~3.5 V/s) and never came back. CC showed a short Ra/open blip.
  - Every later group was skipped as "offers changed", because the caps list was gone with VBUS.
  - The charger stayed dead (no CC activity with Rd, cc1 7 mV, VBUS 0) until it was unplugged from mains.
- Handling now (firmware 35e531e), superseded by the `latch-off-low-pps` handling below. Hardware re-run pending (the charger needs a power cycle).
  - The sink takes the down-step as ready when VBUS is within the target band, so no Hard Reset goes out.
  - The runner treats VBUS < 1 V as "source lost" (the caps grace restarts when VBUS returns). It fails only the row that was cut and continues.
  - Two cuts on one row fail the row as Lost/HardReset, and the run goes on.
- Cable e-marker on START: reading SOP' as a sink with VBUS 0 is possible. The K2 supplies VCONN on the non-CC pin, and an old capture shows a full SOP' Discover Identity with this cable.
  - The 09f8571 run still showed "20 V/3 A assumed" and had no log, so the cause is undetermined. New `[TEST] START e-marker scan ...` log lines make the next run observable.
  - Gap: no scan runs when VBUS is 0.8–4.5 V (decaying rail).
  - When the cable is not read, the card says "cable not read, default limit 20 V/3 A".
- 2026-11-03 hardware, START with the VCONN e-marker scan (bb16c40): the scan worked (SOP' Discover Identity ACK 17EF:A211), but the C135 then sent a Hard Reset 180 ms after our Rd and no run started.
  - In passive the C135 cycles Rp (on ~5.5 s, off ~6 s). The scan very likely ran while its Rp was on, so the charger heard our SOP' and the cable's replies on its CC wire. Pattern `rp-cycling-hears-sop-prime` (suspected, not proven).
  - Handling: START skips the scan when a source's Rp is on the wire (`fusb302::rp_on_line()`, `pd::start_scan_wanted`) and presents Rd first, the flow that passed on 09f8571. The card then says "cable not read, default limit 20 V/3 A". The scan still runs on a dead line.
  - The capture confirmed the scan restore (SWITCHES0 0x00, SWITCHES1 0x20, then TXCC 0x21/0x25 at attach). A host test pins it.
- Cause found 2026-11-04 (was "Open"). In the second START of that session every PD row timed out at 4.91 V, with the FUSB302 reporting no TXSENT/RETRYFAIL while RX worked. The start window was lost to the Black Box ring wrap.
  - Same mechanism as the Baseus 140W below (`hard-reset-on-late-request`). The START wait serviced the PD engine too rarely, so the source sent a Hard Reset after the caps. The Hard Reset was swallowed, and the engine kept sending Requests for dead caps.
  - Not re-run on the C135 itself after the fix. The Baseus reproduction and fix are hardware-verified.
  - The averaged-VBUS lag is ruled out. A PD row needs Sink Ready (a completed Request/Accept/PS_RDY), and its 12 s row timeout is far above the 2.5 s window.
- 2026-11-04 re-run on merged main 5f6a9a3 (confirms the late-Request/Hard-Reset fix on this charger; card 17, fp 3CC08070, 17EF:A211, 6 PDOs). No Hard Reset, no unsafe abort.
  - `--units qc2,qc3,qc3+`: 9 pass / 0 fail / 4 skip. QC2 5/9/12 V pass (4.91-12.15 V), QC3 all pass, QC3+ 5 V pass and the rest skip "no QC3+ response".
  - Full run 20/19/7. PD fixed 5/9/12/15/20 V all pass (4.92-20.02 V). PPS 3.3-21 V rows 12.14/21/21->12.14/12.14->7.72 V pass.
  - The 3.3 V row reads "VBUS cut, source recovered at 0.94 V" (the known `latch-off-low-pps` cut-and-recover edge, handled as CutRecovered, not retried).
  - Legacy fails are capability rows (FCP/SCP/AFC/UFCS no response, VOOC/SVOOC need load, VIVO 9/11 V not reached).
  - QC4+/QC5 labels are correctly absent: VID 17EF is not Qualcomm, and the label needs VID 0x05C6.
- `cut-and-recover` timeline (2026-11-03, 474449f, transition capture of the PPS 5 V to 3.3 V step plus the Black Box, no load):
  - VBUS starts to fall +27 ms after the Request.
  - The CC Rp drops at +44 ms with VBUS still ~3.0 V. That supports a PD-controller brown-out rather than a deliberate shut-off (the controller loses its supply before the cable-side Rp).
  - VBUS holds a ~1.95 V plateau until +225 ms. The source then sends its own Hard Reset and is back ~3.3 s after the cut (VBUS 5 V, fresh Source_Capabilities).
  - With no sink Request at that point, the old runner retried the row into the recovering source and logged it as a latch-off.
- `reset-after-rescan` (2026-11-03, 474449f, Black Box): the handover's in-contract rescan (CC cycled 150 ms) made the C135 re-announce Source_Capabilities 1.4 s later.
  - The K2's sink was already in `ready`, and the auto PDO 1 request happens once per Rd presentation. So no Request went out, and the C135 sent a Hard Reset 28 ms after the caps (tSenderResponse). VBUS fell to 0.05 V and its Rp dropped 1 s later.
  - That run had no Rd on the line: the first START press was refused and dropped its Rd, and the second press found VBUS up and presented none. The dark C135 never re-attached, the rescan timed out, and the legacy groups were skipped as "charger stayed in PD". The re-attach 14 s later (Rd on) brought it back in 0.4 s.
  - Handling then: a source dark (< vSafe0V) during the rescan wait was given Rd once. That re-attach (`kRescanDarkMs`) is not in the code now; the Request below is what answers the re-announce (see the pattern row).
  - QC2/QC3 passed on the same charger when Rd was present (c135_run3).
- `reannounce-request` (2026-11-03, b7952eb, Black Box 33.77 s): while Ready and not holding a higher voltage, the sink answers a re-announced Source_Capabilities with a Request (same position if still offered, else PDO 1).
  - The C135 re-sends its caps after the handover's in-contract rescan and Hard Resets 28 ms later when they get no Request (`reset-after-rescan`).
  - Verified: Request 1.7 ms after the caps, Accept, PS_RDY, no Hard Reset.
  - Open (diagnosis only): `legacy_only(true)` releases the sink but leaves it Ready. The same answer, the auto re-request after a Hard Reset and the run-start Auto-CRC may then re-establish a PD contract after the handover's CC detach. The legacy rows then failed at 4.9 V in the following Black Box (Request at 41.08 s, Ready, no PD traffic for 100 s).
  - Hypothesis: the C135 keeps D+/D- QC dead while a contract exists. QC2/QC3 passed only in c135_run3, where no contract was ever made.
- Unit design (k2/test-units, host-tested, not yet on hardware): structure addresses the diagnosis above, not a patch.
  - Every test session starts detached (Rd off, VBUS dark). The Legacy units share one PD-silent attach (caps heard, never acknowledged; no re-attach between them), so no PD contract exists while the legacy rows run.
  - The units do not use the old `legacy_only(true)` (release only).
  - Hardware check pending: `tools/ct_start.py --units qc2,qc3` on the C135. If QC2/QC3 still fail there, START itself is the next suspect, because it makes a PD contract on its first caps. The change would be a PD-silent listen for legacy-only lists.
- The label on the charger lists only fixed 5/9/12/15 V 3 A and 20 V 6.75 A (the slim-tip mode). PPS is not on the label, yet the PDOs advertise PPS 3.3–21 V 5 A, and the 3.3 V edge latches the output off at no load (`latch-off-low-pps`).
- Hardware run of 09f8571 (2026-11-03): the 3.3 V step latched the charger dead again. The run ended Stopped / "source lost" and later groups were skipped.
  - Fix: low PPS rows are planned last, and a latch-off ends the run as Done with the row marked "source shut off (needs replug)".
- Spec (Lenovo table, 2026-11-03): PD 3.0 caps at 100 W. The 135 W mode (20 V 6.75 A) is proprietary and available only through the bundled USB-C to Slim Tip cable. Over C-to-C it is a 100 W PD charger by design, not a quirk.
- A Lenovo laptop over C-to-C loops Discover SVIDs → Not_Supported and stays at 20 V 5 A, consistent with the above.
- Captures: `docs/captures/lenovo-c135-*`, `docs/captures/lenovo-laptop-17EF-A4BE-*`.

### Baseus 140W PD3.1
- SPR offers: 5/9/12/15 V 3 A, 20 V 5 A (with a 5 A cable), PPS 3.3–11 V 5 A. PDO1 has EPR Mode Capable. EPR list (hardware 2026-11-04, 44dc8f6): 8 PDOs, PDO8 = fixed 28 V 5 A (EPR), no 36/48 V level and no EPR AVS, so the 36 V guard and the 48 V "above the monitor" skip were not exercised on this source (host tests only).
- EPR info correction (2026-11-05, top plug, no EPR cable, raw words from `[PD] EPR caps info`, build 728b0b6) [measured]: the Baseus DOES list its EPR levels through EPR_Get_Source_Cap while in SPR mode.
  - Words: PDO1 0x0881912C, PDO2 0x0002D12C, PDO3 0x0003C12C, PDO4 0x0004B12C, PDO5 0x0006412C, PDO6 0xC0DC213C (SPR PPS), PDO7 0x00000000 (zero padding, not a PDO), PDO8 0x0088C1F4 (fixed 28 V 5 A: voltage field 560 x 50 mV, current field 500 x 10 mA).
  - An earlier note here and in the build-b432a59 run logs said the list was "withheld without an EPR cable" and that the source showed no PDO >= 8. That was wrong. It came from Black Box chunk decoding: each extended chunk was decoded alone, so chunk 2 never showed as PDO8. Fixed in 037fac6.
  - Handling: the card keeps one row per listed level ("EPR offered", detail 147). If the entry is then refused, the Enter_Failed reason joins the same row (detail 149 + data) and no longer overwrites the listed level.
- `epr-entry` (2026-11-04, Black Box): three separate causes, in the order they showed up.
  - (1) EPR_Mode Enter was never accepted. The sink Request did not set RDO bit 22 (EPR Mode Capable), and Enter carried Operational PDP 0 W.
    - Fix: bit 22 on every Request while PDO1 has the EPR bit, and PDP 140 W (`kEprSinkPdpW`).
    - The source then answers `Enter_Acknowledged` + `Enter_Succeeded` 13 ms after our Enter and sends the EPR list in two chunks (7 SPR slots, slot 7 empty, EPR PDO8 28 V 5 A).
    - The Black Box shows chunk 1 as "PDO7 PPS 0-25 V 0 A" because it decodes per chunk. The sink reassembles correctly.
  - (2) A source Hard Reset dropped the EPR contract about 1 s after entry.
    - The sink's EPR_KeepAlive (Extended_Control, ECDB type 3) went out unchunked (ext header 0x0002), and the Baseus does not advertise "Unchunked Extended Messages Supported". It answered `Not_Supported` twice, then Hard Reset (PD 3.2 6.2.1.2: such a partner needs the Chunked bit on every extended message).
    - With ext header 0x8002 the source acks every keep-alive (type 4, 6.4 ms after ours) and the contract holds.
  - (3) The runner skipped every row after the first release with "offers changed".
    - A release in EPR mode ends with EPR_Mode Exit, and the source announces its SPR list again. The EPR rows (position 8+) were then missing from the list in hand.
    - They stay valid while the SPR list offers EPR, and the sink re-enters EPR when one is requested.
  - Result: PD 5/9/12/15/20 V, EPR 28 V (28.27-28.29 V measured) and PPS 3.3-11 V all pass, in two runs.
  - The e-marker is not needed. An unread cable (START skips the scan when Rp is on the line) no longer blocks the EPR attempt. An accepted Enter is the source's own cable check, and the EPR rows then count as cable proof (50 V / 5 A).
- `epr-hard-reset-after-chunk-request` (2026-11-04, pd_trace + Black Box, 9c4f897): after several failed EPR sessions the source sent a Hard Reset ~105 ms after our chunk-1 request for EPR_Source_Capabilities, then re-announced SPR caps.
  - Timeline: Enter_Acknowledged 6.2 ms, Enter_Succeeded 13 ms, chunk 0 at +2.3 ms, chunk-1 request at +3.8 ms, Hard Reset at ~+105 ms.
  - No PD timer matches 105 ms. A protocol-error Hard Reset must complete within tProtErrHardReset 15 ms of the offending GoodCRC, and the keep-alive Hard Reset fires at 750-1000 ms.
  - The sink side was verified spec-clean. The chunk request carries Chunked=1, Request Chunk=1, Chunk Number=n+1, Data Size=0 and Message Type 0x11. Its 4 B payload is the 2 B extended header padded to the 4-byte boundary, as PD R3.2 6.5.1.1 requires for a chunked message with Data Size < 26. The unpadded 2 B form was tried, and this unit stopped answering chunk requests entirely.
  - Conclusion: charger-side state left over from the earlier failed runs, not a sink bug. A re-attach (device flash) restored normal operation, and EPR 28 V then passed consistently (28.28-28.29 V, full `--units pd` run: 10 pass, 0 fail, 2 skip).
  - If it recurs, power-cycle the charger's mains first.
- `epr-entry-hard-reset` timeline (2026-11-06, charger-test runs with the Ra-mode spoofed EPR cable, pd_trace dumps): runs 4, 6, 7, 8, 10 passed EPR 28 V. Run 5 failed, and runs 1 and 3 (an older cable identity) failed the same way.
  - The wire is identical in fail and pass up to our chunk-1 request: Enter_Acknowledged, SOP' Discover_Identity, Enter_Succeeded, EPR_Source_Capabilities chunk 0 (26 B), then our chunk-1 request 1.6-1.7 ms later (MessageIDs increment correctly, Chunked=1, Request Chunk=1, Chunk Number=1, padded 4 B payload).
  - Passing runs get chunk 1 8-9 ms after chunk 0. Failing runs get a Hard Reset at +66..85 ms instead, and nothing the sink did differs.
  - No PD timer matches. tChunkSenderRequest/tChunkSenderResponse (24-30 ms) are the sender's. tChunkingNotSupported (40-50 ms) does not apply to a source that already sent chunk 0. tEnterEPR (450-550 ms) is far longer.
  - Reading: charger-side fragility, about 65-70 % confidence. The traces cannot exclude a local FUSB302 stall.
  - Two K2-side defects made it worse, and both are fixed. Chunk 0 was published as the live caps (6 PDOs), so the Runner compared the 28 V row (position 8) against a 6-PDO list and ended the row "offers changed" before the Hard Reset check could retry it. And the EPR row followed a Reject probe by ~570 ms.
  - Handling: retry after the source re-attaches (VBUS recovered, SPR list back), with a 2 s settle plus 2 s per retry, at most 2 retries, recorded as "passed on retry N" (`Step.tries`).
- `reject-then-reduced-list` (2026-11-06): the "PPS 11 V offers changed at 5.12 V" row, seen with and without the spoof, is the deterministic 6 A PPS hunt row, not a reset.
  - The source Rejects it, then re-announces 5 PDOs without the PPS APDO and without the EPR bit in PDO1. 5.12 V is the live VBUS, and nothing sagged.
  - A settle delay does not change the outcome, so the shape differs from `epr-entry-hard-reset`. The Reject guard (1.5 s before an EPR entry row that follows) only protects the row after it.
- SKEDB EPR min/op/max PDP (bytes 21..23) are 0 in our Sink_Capabilities_Extended, and the source still accepts Enter. They stay as they are. Revisit only if another source answers Enter_Failed reason 4 or 1 with a good cable.
- `hard-reset-on-late-request` (2026-11-04, Black Box): `ct_start.py --units qc2,qc3,qc3+` presented Rd and received the caps, but every Request ended `TX_RESULT timeout (no TXSENT / RETRYFAIL)` and START failed.
  - Evidence: the Request left 175 ms after the caps (the START wait's service() cadence was 56.3 ms, and the charger's SenderResponseTimer is ~30 ms). The charger then sent a Hard Reset.
  - The INTERRUPTA I_HARDRST bit was consumed by `clear_irqs()` (the read right after the caps packet) and by the `transmit()` wait loop. So no PD_RESET ran, and the engine went on sending Requests for stale caps (about 40 blind attempts, ~117 ms each) while the charger was power-cycling.
  - Ruled out: TXCC/SWITCHES1 (CC1 was right), AUTO_RETRY, an unflushed TX FIFO, a VBUS brownout, legacy-only leaking in.
  - Fix (2ee005c, f3fd687): the Hard Reset bit is latched wherever INTERRUPTA is read and handled at the top of the next `service()` pass. The TX wait ends on it. The START wait calls `service()` every ~1 ms step (3.4 ms measured between entries) and paces the attach scan and the VBUS read at 20 ms.
  - After the fix: Request 1.7 ms after the caps, TXSENT after 1 ms, Accept +8.6 ms, PS_RDY +134 ms, `SINK state=ready`.
  - Tooling note: `ct_start.py` started within seconds of a finished run can hit "needs --confirm: a live sink is attached" from its `pd-rescan` preflight. A retry after VBUS has decayed works.
- `src-reset-after-pps`: after PPS Requests (3.3 V region, VBUS down to 3.29 V) it sent unsolicited caps and a Hard Reset 28 ms later.
- `silent-sink-reset`: after a suite run, looped Source_Capabilities every ~192 ms until a hard reset, which power-cycled the VBUS-powered K2.
- `qc3-coarse-step`: QC3 9 V "timeout at 9.35 V" (loose band), then "source lost at 9.67 V" (tight band). QC3+ 9 V times out at 5.10 V (likely unsupported). Both observations are from the open-loop firmware.
  - Closed loop on this charger (2026-11-04, f3fd687, full-order run, no load): QC3 5 V 5119 mV, 9 V 8760 mV (-240 mV, inside the -300/+150 band; the same 8761 in an earlier run), 12 V 11804 mV, 12 to 9 V 8963 mV, 9 to 5 V 5119 mV. All pass.
  - Black Box `qc3-batch` marks: single-pulse batches moved VBUS by 196-204 mV, so the step is 200 mV. The 4-pulse batches read 160-250 mV per pulse because the next mark is taken ~18 ms after the batch, mid-slew. The engine corrected the last steps with single pulses.
  - This charger does not implement QC3+. +10 probe pulses then 50+50+44 fast pulses left VBUS at 5119-5120 mV, so the unit ends as "no QC3+ response" and the rest of the group is skipped.
- QC3+ never leaving ~5 V: the unit ends as "no QC3+ response", and the group is a Skip, not a Fail (VBUS still within 150 mV of the entry level after 100 QC3+ pulses, `fc::Fail::NoResponse`, `Reason::NoQc3Plus`). A QC3+ attempt that moves VBUS and then misses the band is still a Fail.
- Label (passive, from the card's facts): a Qualcomm VID in Discover Identity plus a PPS range shows "QC4+" in the legacy/QC section of the results and the report card. 100 W or more (PDP or EPR) shows "QC5". Behaviour never keys on it. This entry does not record yet whether this charger reports that VID.
- Passes: PD fixed 5–20 V, PPS 3.3–11 V, QC2 ≤12 V, AFC ≤12 V, FCP ≤12 V, SCP detected + 4.5 V.
- Top captive plug, dumb (2026-11-05, build e1692fa): the charger offers 5/9/12/15/20 V 3 A +
  PPS 3.3–11 V 3 A in its SPR list. **Correction**: that list has no EPR *PDOs*, but PDO1 has the EPR
  Mode Capable bit set, so the old wording "no EPR" was wrong (the same charger entered EPR 28 V on
  2026-11-04, see above). The run's "0 SOP' requests" (plug-in, Hard Reset, Get_Caps, CC-matrix pulses,
  QC2/QC3 traffic, spoof armed) was **blind**: SOP' receive (ENSOP1) was off under Auto-CRC, fixed in
  636bdd3. QC2/QC3 5/9/12 V pass on this unit. PD unit run: 9 pass, 2 fail (a 20 V re-request rejected,
  an 11 V PPS re-request timeout), 3 skip (the EPR list was not read). See `docs/hardware/PORTS.md`.
- `epr-enter-failed-vconn` (2026-11-05, top plug, receiver fixed): EPR_Mode Enter ->
  Enter_Acknowledged, then **Enter_Failed data 2** (source failed to become VCONN source); a sink
  VCONN_Swap -> **Not_Supported**; **no SOP' at any time**, fresh Rd attaches included. Signature: PDO1
  EPR bit + Enter_Failed 2 + Not_Supported to VCONN_Swap. Handling: an EPR attempt through a plug with no
  e-marker is expected to fail at Enter; not a sink bug, no retry loop. Which cable/port made the
  2026-11-04 EPR 28 V runs succeed was not recorded.

- **Re-validation, full run** (2026-11-07, 32a279f, cable into the bottom port, Cable off):
  32 pass / 11 fail / 14 skip, no Hard Reset abort. PD fixed 5-20 V (20 V 5 A, "source offers 5 A") and **EPR 28 V 5 A** pass
  (28.27 V); PPS 3.3-11 V 5 A steps pass incl. 3.3 V; **QC2 Class B 20 V and QC3 Class B 5/12/20/12/5 V pass** (rows new
  since the last run); QC2 5/9/12, QC3 continuous, FCP 5/9/12 V pass; SCP detected + 4.5 V 5 A pass, 10 V timeout, 5 V 4.5 A
  skipped "PD active" (the source started PD during the SCP unit); AFC 9 V pass. Fails that are real negatives now:
  **UFCS no handshake** (3 tries, D+ follows the pulses as a DCP short and never rises: `fin=-1`), **VIVO no response** on
  every row. The 6 A hunt row hit `reject-then-reduced-list` again (Reject, then 5 fixed PDOs), shown "offers changed".
  - `qc-redetect-after-reset`, AFC (open then): AFC 12 V "unsupported" (it passed on 11-04/06). The row starts 0.7 s after the 9 V
    row's reset with VBUS still falling (6.7 V) and gives up 0.5 s later with no AFC answer: the charger has not redone its
    D+/D- detection (same shape as the Xiaomi bank's AFC 12 V row in `qc-follows-ping-level`). Handling (f4920bc): the AFC
    12 V level is a retarget in the 9 V session. **Verified** 2026-11-07 on 56b3e7e (top plug direct, `--units afc`): 9 V 8.963 V, then 12 V 12.006 V, 88 ms from the new byte to Active.
- Port balancing (2026-11-10, feeding the Anker 2-way splitter): the charger re-balances its ports by cutting power 2-3
  times; the splitter's shared-bus voltage and PPS collapse were seen only behind this charger (see the splitter section).
  It stopped responding after the 2026-11-10 session (resting; not re-checked yet).
- **PD Spec Check, full run** (2026-12-12, 1.4.2-553-095b605e, K2 top plug straight in, `--cable epr` spoof, no load, 621 s): score 212, 47 pass / 6 fail / 16 skip. This unit offers 5/9/15/20 V,
  PPS 5-11 V and 5-21 V (5 A with the spoof, 3 A without), EPR AVS 15-28 V, PDP field 100 W. Fixed levels, Hard Reset,
  detach, EPR AVS range/gain/steps, APDO entry and handoff pass. Fails:
  - PPS PS_RDY 30-31 ms on 500 mV steps (87 of 1152 moves, limit 27 ms), while VBUS is in band by 9.7 ms. The IQ4 does the same.
    A 1 ms capture (`cap-apdo6-16v`, 3 A contract) agrees: 16.5 -> 16.0 V is in band 0.2 ms after Accept, PS_RDY at 31.5 ms;
    100 mV steps send PS_RDY at 21-24 ms.
  - PPS levels 60-100 mV off at 15.2-16.0 V on APDO 6, 100 mV steps down, in 1 of 2 looks, not toggling (`pps_stable`,
    `pps_toggle`). The 1 ms capture of 16.0 -> 15.6 V in 100 mV steps landed within 20 mV every time: intermittent.
  - EPR AVS toggles 390 mV at 21.2 V, 100 mV steps down, 2 of 2 looks (`eavs_stable`, `eavs_toggle`). Not captured at 1 ms yet.
  - No Hard Reset within 20 s with the K2's PPS re-Requests held back (`pps_keepalive` "not seen", one try).
  The record fits one QR code (832-char link), so it does not exercise the two-part link.
- **Repeat after the P60 change** (2026-12-12, ee7aa736, same setup, 624 s): score 40, 47 pass / 6 fail. PS_RDY on small PPS steps 31 ms (P61 note, 87 moves). Repeats: APDO 6 levels 50-90 mV off at 15.2-16.0 V (1 of 2 looks), EPR AVS toggling 410 mV at 21.2 V (2 of 2), no Hard Reset 20 s after the PPS re-Requests stop (second run in a row).

### Baseus "Blade HD 100W" power bank (part number PPBLD100HD; 12000 mAh / 74 Wh; C1/C2 20 V 5 A, A1/A2 4.5 V 5 A SCP)
- Label says 20 V 5 A; with no e-marked cable (direct plug) it offers 3 A only (60 W). The K2 cannot present Ra, so it cannot unlock 5 A on its own.
- **USB-C, 2026-11-08** (004c593, C-to-C cable into the bottom port): 11 pass / 0 fail /
  44 skip, no Hard Reset. PD 5/9/12/15 V 3 A and 20 V 3.25 A pass (4.98-19.94 V); **PPS 3.3-13 V 5 A** all steps pass incl.
  3.3 V and 13 V 5 A. Every D+/D- unit "blocked by PD": the bank keeps PD alive on its C port (no legacy fallback there).
  No 6 A hunt rows (no 0x2717).
- QC3+ coarse step handled in d14c704: a QC3+ session whose first up batch moves > 100 mV/pulse ends "no QC3+ response"
  (`[QC3] coarse step ~N mV/pulse on QC3+`). **Verified** on the USB-A 2026-11-08 (15b7bfd): `coarse step ~160 mV/pulse`, QC3+ 9 V and up skipped "no QC3+", no
  overvoltage (14 pass / 12 fail / 21 skip). The QC3+ 5 V row still shows a pass (it is reached before any stepping).
  Run-to-run differences on this port: SCP 5 V 4.5 A "unsupported" (passed the night before), AFC 9 V "unsupported at
  8.30 V" (VBUS followed the D+/D- levels without an AFC answer, `qc-only-unacked-rise`).
- `qc3-coarse-step` candidate: QC3+ 9 V "overvoltage at 9.99 V" on an earlier firmware.
  - Cause (inferred): QC3+ batches of 50 pulses at 40/50 us with a fixed 40 ms settle overshot when the adapter was slower than the loop.
  - The closed loop replaces that: a stable-VBUS wait, a shrinking final batch, a stop at target - 100 mV and an open-loop bound. Hardware re-run pending.
- SCP 4.5 V passes (its USB-A ports list 4.5 V 5 A SCP).

- **USB-A, 2026-11-08** (2b774f9, A-to-C cable into the bottom port): 16 pass / 12 fail / 19 skip. QC2 5/9/12 V, QC3 continuous, QC3 Class B 5/12 V pass
  (20 V "Class A only"); SCP detected + 4.5 V 5 A + 5 V 4.5 A pass, 10 V timeout; FCP 5 V pass, 9 V unsupported; AFC
  unsupported; UFCS no handshake; VIVO no response; VOOC never clocked. `qc3-coarse-step` again on QC3+: 9 -> 12 V moved
  ~180 mV per QC3+ pulse (18 pulses: 8.97 -> 12.28 V in 44 ms), the engine had learned 80 mV/pulse and aborted at 12.28 V
  as "overvoltage" (+2.3 %). The bank does not support QC3+: it steps like QC3. Wanted verdict (user, 2026-11-08): a
  charger that answers QC3+ pulses with QC3-sized steps reads "no QC3+", not pass/overvoltage; fix in progress
  (k2/qc3plus-coarse).

### Baseus Blade H1 HD 20K 100W power bank (USB-C port; with the EPR spoof: 5/9/12/15 V 3 A, 20 V 3.25 A, PPS 3.3-13 V 5 A; plain Rd: 20 V 3 A, PPS 3.3-20 V 3 A)

2026-12-16, 1.4.2-1040-9b93eb65, K2 top plug straight into the USB-C port, EPR spoof (50 V 5 A identity), Deep charger test (22 pass, 1 caution, 4 fail, 17 skip) with Then PD Spec. No Discover Identity reply (VID 0x0000).
- `pps-withdrawn-after-timeout` (PD Spec): above.
- QC3 continuous mode stops at about 13.56 V. QC2 Class B passed 20 V, so the QC3 deep sweep ran to 20 V: from 9 V it went down to 3.58 V (no floor), then up in 200 mV points to 13.8 V asked / 13.56 V read; at 14.0 V two up batches moved nothing and the engine ended "voltage not reached" after 12 s. The QC3 Class B 20 V row then read "Class A: 12V max" at 13.56 V. On 1.4.2-1040 the sweep row read "deep sweep (0 points) at 13.56 V", asked 3600 mV: QC3 sweeps keep no cells, so no count and no peak reached the row (fixed bfc1b4ba: the row reports its peak, the tools print no count).
- The VOOC family's PD-silent attach with the OnePlus cable identity (Ra mode) ran with Auto-CRC on, so the bank's caps got a GoodCRC and no Request: it Hard Reset about every 1.25 s (10875.9, 10877.2, 10878.6, 10879.8, 10881.1 s), the first one before the VOOC session started. VOOC heard no frame ("no frame x1", "no frame x151"); each of VOOC, SVOOC and SVOOC65 failed "hard reset at 4.97 V". The later PD-silent attach without the identity logged no Hard Reset. Handling (bfc1b4ba, host-tested): a source Hard Reset in a VOOC-family session with no ident skips the family "blocked by PD". The acked caps themselves are the conflict table's first row (ROADMAP Current bugs).

### Baseus power bank PPCJB-10A0 (36 Wh, 4x 18650; C1 cable / C2 5-15 V 3 A, 20 V 5 A; A1 5/9 V 3 A, 10 V 2.25 A, 12 V 2.5 A)
- USB-A1, 2026-11-08 (15b7bfd, A-to-C cable into the bottom port): 25 pass / 8 fail /
  14 skip, no sag, no reset. FCP 5/9/12 V, AFC 9/12 V, QC2 5/9/12 V, QC3 continuous, QC3 Class B 5/12 V pass (20 V "Class
  A only"); SCP detected + 4.5 V 5 A + 5 V 4.5 A pass, 10 V timeout; QC3+ "no response" (VBUS stayed at 5 V: a real
  no-QC3+); VIVO no response; VOOC family never clocked.
  - **UFCS on the USB-A: 5/9/11/5/12/20 V all pass**, not on the label: three modes 3.4-5.5 V, 5.5-11 V, 11-21 V, all
    0.2-5.0 A (Output_Capabilities say 21 V 5 A = 105 W on an A port; no load drawn, so only the contract is proven).
    Handshake answered 68 us after the D- release (`fin=8068 us`).
- USB-C (C2), 2026-11-08 (15b7bfd, K2 top plug directly in the port): 32 pass / 8 fail /
  15 skip, no reset. PD 5/9/12/15 V 3 A and 20 V 3 A pass (3 A: no e-marked cable on a direct plug), PPS 5-21 V 3 A all
  steps pass incl. 21 V; legacy on the C port too: QC2 5/9/12, QC3 continuous, QC3B 5/12 V, AFC 9/12 V, FCP 5 V, SCP
  detected pass, **UFCS 5/9/11/5/12/20 V all pass**; FCP 9 V and the SCP rows after detection read "PD active: use QC
  port" (the bank re-entered PD during the vendor units). QC3+ no response, VIVO no response. Earlier attempts through a
  C-to-C cable on the bottom port found no Rp at all (CC 0/0): the bank's UI showed only A1 active after trickle mode;
  with trickle off and the bank asleep, the direct top-plug attach woke it.
  - `auto-off-no-load` (USB-A case; first named `usb-a-standby-without-load`): the A port idles at ~2.3 V and drops back to it within seconds after a button
    wake when nothing draws current (the K2 on HID power draws ~0 mA); the bank's own "trickle" (low-current) mode keeps
    it at 5.13 V for the whole run. Handling: none in firmware; test with trickle mode on.

### Qoovi 20W 10000 mAh power bank (Lightning in, USB-C out) (2026-11-08, bb86a71)
- **USB-C output, no load**: VBUS 5.136 V within ~0.5-1 s of
  Rd on every attach, CC 885 mV (Rp 1.5 A), but **no Source_Capabilities** over two PD attaches (~3 s each): PD rows
  "not advertised". D+/D- shorted (DCP 5 V); AFC, FCP, SCP unsupported, QC2/QC2B no handshake. About 25 s in, VBUS went
  to 0 and the run stopped "source lost". Pattern `auto-off-no-load` (USB-C case). The `[PWR]` log lines read 2.7-3.1 V
  during the attaches: that is the 2.5 s VBUS average lagging the step (see `slow-vbus-ramp`), not a slow ramp.
- Most PD banks tested (Xiaomi 20K, CUKTECH 10, Blade HD 100W C, PPCJB-10A0 C) send caps with no load; this one does not.
  Inferred, not proven: its fast-charge controller starts only on current draw. Parked until a load is available.
- **Through a Lightning-to-C cable into the bank's Lightning (input) socket** (55b13fc): one run saw 5 PDOs (5 V 3 A, 9 V 2.22 A, 12 V 1.67 A, ...) and **AFC 9 V = 9.12 V,
  12 V = 12.10 V** (valid readings); FCP 5 V and SCP detected, FCP 9 V / SCP 10 V no rise. The run stopped "5V release
  failed" after SVOOC (output off). A second run on the same cable saw an unregulated VBUS (3-4 V with no load), no
  caps, DCP only. Not reproducible: Lightning has no CC, so the PD seen depends on the cable's own chip. Not counted as
  this bank's behaviour.
- The K2 power-cycled once during the cable swap (reset flags 0x0C000000, POR + pin, CDC moved ACM0 -> ACM1): its own
  USB cable, not a firmware fault.

### REMAX 10K 22.5W power bank, USB-A port (2026-11-08, bb86a71)
- DCP 5 V with a QC3 controller: VBUS rests at **5.174-5.176 V unloaded** in every mode, QC2 5/9/12 V pass, QC2 Class B
  20 V ends "source lost" (VBUS 0.46 V), the detector reads `QC3.0`, SCP is "unsupported". After a failed release the
  output sat at a ~2.05 V standby (pattern `usb-a-cuts-on-low-dpdm`, USB-A port).
- Bug found: the QC3 5 V row timed out (12 s, "[QC3] vbus=5176 pending=0 step=200 n=-1" every 500 ms) because the engine's
  pass band for a 5 V target tops out at 5.15 V and the bank ignores the one down pulse that would bring it under. It
  reproduces on a fresh boot (`rec-remax-2`, no earlier source loss), so it is not a leftover of the handshake. Fixed
  (host-tested, not yet on hardware): 5 V target, a measured pulse batch that moved nothing, VBUS inside vSafe5V
  (4.75-5.5 V) is Active; VBUS outside vSafe5V that ignores the pulse still times out.
- Bug found: a failed 5 V release with VBUS at the 2.05 V standby ended the run "UNSAFE: unplug; verify 5 V release
  failed" forever (the unplug clear needed VBUS under 1 V). Unsafe guards a source left above vSafe5V; VBUS under the
  vSafe5V low end holds nothing elevated, so that case now ends as "source lost" (Stopped), and Unsafe clears after
  `kUnsafeGoneMs` under 4.75 V. VBUS above vSafe5V (a stuck 9 V, 5.5 V and up) still never clears.
- Tapping the bank's power button cycles VBUS to ~1.8 V; a "source lost 0.48 V" row in `rec-remax-2` was that tap, not a
  reaction of the charger.
- **Hardware verification of both fixes** (f2837f5): QC3 5→9→12→9→5 V all pass (5.18 /
  8.79-9.15 / 11.89 V; the 5 V rows go Active in ~0.5 s), QC3 Class B 5 V pass; a lost source ends "Stopped (source lost)"
  at the 2.05 V standby, no Unsafe. No trickle mode: the A port drops to the 2 V standby with no load and only the power
  button wakes it (that press also cycles VBUS).
- **QC3 Class B 12 V cuts the output, reproducibly** (two runs, one on f2837f5): the
  QC3 row climbs 8.79 → 11.89 V and holds; the QC3B row climbs 5.17 → 11.69 V in 0.75 s (seven 4-pulse batches 38 ms
  apart, ~31 up pulses against ~27 for the QC3 climbs) and the next single pulse drops VBUS to 1.75 V, then the 2 V
  standby. D+/D- were at the continuous-mode levels (0.65 / 3.0 V). Same voltage as the QC3 row that held, so not a 12 V
  limit: candidates are a pulse-count limit (the bank counts pulses that did not all move VBUS) or a slew guard on a
  5→12 V climb. Not resolved; QC3+ / AFC not run on this port.
- **Huawei** (f2837f5, port awake): **FCP 5/9/12 V all pass** (5.17-12.03 V; the
  register handshake reads 0x21 = 0x02 and acks the 0x2C/0x2D/0x2B writes). **SCP unsupported** (a second time, port
  awake): the "22.5 W / 4 A on USB-A" label is not SCP 4.5 V 5 A / 5 V 4.5 A / 10 V 2.25 A on this port.

### Baseus EnerFill FH22 1C 100W charger (single USB-C brick) (2026-11-07, 6930481, bottom port, CUKTECH e-marked cable)
- 7 PDOs, 5 A offered through the cable: fixed 5/9/12/15 V 3 A, 20 V 5 A, **SPR AVS 9-20 V 5 A** (first SPR AVS source seen; every AVS row passes, 8.98-19.42 V), PPS 5-21 V 5 A. Card 18 (fp 16F36DAF).
  - Full run: 22 pass / 16 fail / 21 skip, no Hard Reset, no unsafe abort.
  - 2026-11-10 (top plug): 7 PDOs only with a 5 A cable identity (EPR 50 V 5 A spoof + `pd-reread --ra on`), else 6 (no AVS APDO).
  - **Superseded 2026-11-11** (top plug direct, cable identity off, spoof idle with 0 requests / 0 replies, no SOP' traffic):
    - The first list already has 6 PDOs with 20 V 5 A and PPS 5-21 V 5 A. So the FH22 offers 5 A without reading any cable.
    - It then sends Get_Sink_Cap and Get_Sink_Cap_Extended. 18 ms after the K2's Sink_Capabilities_Extended (modes 0x23: AVS + PPS) it sends a 7-PDO list that adds SPR AVS 9-15 V 3 A / 15-20 V 5 A. The run saw this twice, 381 ms after the first list each time, and the 2026-11-10 trace shows the same pair.
    - A later re-advertisement is 6 PDOs again until the next extended-caps exchange.
    - So the AVS APDO follows the sink's AVS flag, not a cable identity, and the FH22 is no test case for the cable-limit rule.
  - A/B the same day (a K2 reboot before each attach so the Rd drops and VBUS falls to 0, `pd-reread --mask 8 --sink-cap-ext ...`):
    - `skedb` gives 7 PDOs with the AVS APDO.
    - `not-supported` and `silent` give 6 PDOs, no AVS, in a fresh Source_Capabilities 0.7 s later.
    - In all three the FIRST list after the attach has 20 V 5 A and PPS 5 A, with ENSOP1/2 off on the K2 (CONTROL1 = 0x04: it cannot even acknowledge an SOP' message) and the spoof idle.
  - A mains cycle (30 s off) changes nothing: the first Source_Capabilities after the cold start has 20 V 5 A and PPS 5 A again. The charger carries no cable reading over. It offers 5 A to a bare Rd with no SOP' exchange (pattern `5a-without-emarker`, against the Type-C / PD rule that a receptacle source stays at 3 A until it has read a 5 A e-marker).
  - The same holds through the Baseus 100 W C-to-C cable on the bottom port (its chip stays silent when the cable is read alone, pattern `cable-chip-silent-alone`: first list 20 V 5 A, PPS 5 A). A Request for PDO 5 at 5 A is Accepted with PS_RDY (19.42 V, no load).
  - To become a charger-test finding on the report card and a scored item in PD Stress (operator, 2026-11-11). Open: a second sink.
  - **Status 2026-11-11 (later the same day): path-dependent, not a firmware regression, cause not established.**
    - The cable is the Baseus 100 W cable, first taken for a plain one. `emarker learn` on it alone in the bottom port, from both ends, both orientations, PD 2.0 and PD 3.0 queries, got no answer. It later answered as chipped (5 A normal) once a source powered it (pattern `cable-chip-silent-alone`).
    - Through it the NOVOO RG100 offers 20 V 5 A and PPS 5 A with the spoof idle and no SOP' message seen. This holds with the Rd on CC1 and, plug flipped, on CC2 (`novoo-cable-orientA`, `novoo-cable-orientB`), on the current build, on v1.0-390 and on the 2026-11-06 build b24e1d2a.
    - Plugged directly on the top plug, the same NOVOO offers 3 A (`novoo-direct`, Rd on CC2). With the Rd forced on CC1 it gives no VBUS at all (`novoo-direct-line1`). The FH22 offers 5 A directly too.
    - The OnePlus 120 W USB-C output offers 20 V 3.25 A through the Baseus cable and adds PPS 5-5.9 V 5.1 A after a Get_Source_Cap (`oneplus-plain`).
    - Unproven reading: plugged directly, the charger's second CC pin reaches the K2. It tries a cable query there, gets no answer and falls back to 3 A. Through the cable that pin is not connected. This was written before the cable was known to carry a chip, so the chip, not an open pin, may be what the charger sees.
    - Next check: a direct attach with SOP' listening. Until then the charger-test finding (`k2/5a-finding`) and the PD Stress score item stay unmerged. Delivery of 5 A is untested (no load).
- `output-capped-below-advertised` (new pattern): the converter tops out at ~19.4 V whatever is asked.
  - Fixed 20 V lands at 19.41 V (inside PD's ±5 %, passes), and AVS 20 V at 19.42 V (passes).
  - The PPS 21 V rows stop at 19.43 V and fail "timeout", and the rest of that PPS chain is skipped. The APDO advertises 21 V it cannot deliver with no load.
  - Handled (k2/ct-range-rules): the stalled step is now `Reason::Capped` and the chain continues, see the pattern table.
  - Superseded 2026-11-10: the cause is a fold, `pps-folds-to-fixed-20v` below, not a ramp that stalls.
- 2026-11-10 hardware (top plug, HID-powered):
  - PD run with the spoof (9734c2a / b14c1b9): 15 pass / 2 fail / 2 skip; the fails are the PPS 21 V rows, `Capped`
    "capped at 19.42 V" (re-run of the handling: works).
  - `pps-folds-to-fixed-20v` (aebb430, `fh22-verify-*.tsv`, `fh22-verify-trace`; each level settled 6 s): every request,
    20.5 / 21 V included, gets Accept ~12 ms and PS_RDY ~18 ms later and a `pdo=6 21 V` contract. Settled PPS 19.90 V ->
    19.82 V, **19.95 V -> 19.86 V (peak)**, >= 20.0 V -> 19.42 V; fixed 20 V -> 19.42 V. AVS 9-20 V (`pd request 7`, 100 mV
    steps, `fh22-avs-sweep.tsv`): all 111 points follow, 20.0 V -> 19.66 V (sweep reading, shorter wait).
  - `early-ps-rdy`: at a 15 -> 19 V step the sink read `ready` with VBUS at 14.3 V, still slewing for over a second.
  - Offset: the "-150 mV / ~0.75 % gain error" of the first sweeps (`fh22-sweep.tsv`, 0.9 s waits) was partly unsettled
    readings (superseded 2026-11-10): settled offset near 20 V is ~80-90 mV.
  - Not the meter: the same K2 read the CUKTECH C1's fixed 20 V at 19.93 V and the Anker Prime 100W's at 19.77 V that day;
    the 2026-11-07 run (bottom port, another cable) read 19.41 V.
  - Verdict: the converter cannot exceed ~19.86 V, any request >= 20 V lands on the fixed-20 V setpoint (19.42 V) while
    the list advertises PPS to 21 V. Fixed 20 V and AVS 20 V pass (inside +-5 %); the PPS 21 V rows fail, correctly.
- Legacy: QC2 5/9/12 V and QC3 5→12→5 V pass; QC3+ 5 V pass then "no QC3+ response"; QC3 Class B 20 V skipped (Class A only). FCP, SCP, AFC end Unsupported (no ack, no rise) and skip their other rows as designed. VOOC/SVOOC need load; VIVO no response.
- UFCS: the first runs showed every row "no response".
  - Cause, found with the wire diagnostics: the K2's USART2 clock was wrong (baud doubled, fixed in fa966dc). Then the engine mistook the source's Soft_Reset code (4) for Accept.
  - The charger is a standard UFCS source (reverse-engineered, `docs/protocols/FASTCHARGE_PROTOCOLS.md` section 4). After the handshake it answers Ping `AA 20 08 00 63` with ACK `AA 40 08 01 DF`, and Get_Output_Capabilities `AA 22 08 06 D6` with ACK `AA 42 08 01 9C` and then Output_Capabilities (receiver address 2, message 0). Our ACK is `AA 20 08 01 4A`. Request `AA 24 09 02 08 ...` gets ACK `AA 44 08 01 59` and Accept `AA 42 08 03 CE`.
- UFCS output modes (decoded from the Output_Capabilities payload `18 02 26 01 54 01 2C 64 | 28 04 4C 02 26 01 90 64`): mode 1 3.40-5.50 V 1.00-3.00 A, mode 2 5.50-11.00 V 1.00-4.00 A, steps 50 mA and 10 mV.
  - No level above 11 V is offered. So the charger test's 12 V UFCS row (levels 5/9/12/5 V) ends with the "no band" failure (level not offered) by design.
  - 9 V is mode 2 at 2 A (cable unknown, worst case of the standard's cable table).
- **UFCS hardware pass** (591e88e, 2026-11-07): 5 V pass (4.999 V), **9 V pass (8.975 V)**, back to 5 V pass (5.005 V), 12 V "unsupported" (not offered). First UFCS pass on any source.
- **UFCS 11 V pass** (2016132, 2026-11-07): 11 V 10.970 V, the top of its 5.5-11 V
  4 A mode (44 W); 12 V "unsupported" (not offered), as expected.
- `ufcs-exit-cuts-vbus` (new pattern): after Exit_UFCS_Mode / our bus reset the charger drops VBUS (to 0.36 V) before it comes back at 5 V. A fresh UFCS session per row ran its handshake into the dark source ("source lost").
  - Handling: the UFCS rows share one session (each level is a new Request), so the exit happens once, at the unit's end.
  - Inferred cause (spec audit, docs/protocols/UFCS_SPEC_REFERENCE.md 5.3): the engine drove both lines to 0 V microseconds after the Exit_UFCS_Mode frame, before the source had left UFCS mode. A data line low for 2 ms or more is a UFCS hardware reset, which cuts VBUS for over a second.
  - Since the audit fix, the Exit waits for the source's ACK (200 ms at most, `[UFCS] exit acked|unanswered after N ms vbus=N`) before the bus reset. Host-tested at the time.
  - **Verified on the FH22 2026-11-15** (`exit acked after 9 ms vbus=5006`, `after 11 ms vbus=5015`, VBUS holds 5.0 V until the K2's own detach, see the 2026-11-15 entry below).
- Handshake note: the standard has the sink keep D- low during tDet4, while the K2 releases D- there; the charger accepts it (handshake and Ping/ACK work). The Accept is the last frame in the log; Power_Ready, the 9 V band and the keep-alive were seen working on 591e88e (5/9/5 V pass).
- Mi 11 V / 20 V 6 A hunt rows rejected in 11-52 ms (not a Xiaomi OEM source; expected).

#### FH22 full hardware pass, 2026-11-15 (public a8eda966 = 1.0.2-72, PD Spec image fdef1abd = 1.0.2-62, K2 plugged straight into the brick, no cable, HID/CDC-powered)
The brick goes back to the shop, so this is the complete record. The raw recordings are kept locally and are not committed: the identity (PDO words, e-marker, a Black Box dump), two full charger-test runs with the CDC stream, an `--avs-sweep` run, two `--units ufcs` runs, three PD Spec Check runs, and the sweep points rebuilt from the trace TX Request lines plus power samples (the results JSON keeps only one S row per sweep).

No fixture was added to `tests/fixtures/`. No test loads a charger-test stream, a PD Spec `result.json` (it keeps per-pass aggregates only) or a Black Box dump of this kind without a new test. The existing `tests/fixtures/bbdiag/fh22_request_5a.raw` already covers the 5 A first list.
- **Identity and lists (default image).**
  - First Source_Capabilities after the attach: 6 PDOs (fixed 5/9/12/15 V 3 A, 20 V 5 A, PPS 5-21 V 5 A).
  - The K2's Request for PDO 1 left 1.7 ms after the list. Accept came 8.7 ms and PS_RDY 54.8 ms after the Request.
  - The charger then asks Get_Sink_Cap and Get_Sink_Cap_Extended (our replies 2.5 ms and 1.6 ms after). 13.3 ms after our Sink_Capabilities_Extended (Sink Modes 0x23) it sends a 7-PDO list that adds the SPR AVS APDO (`0xE004B1F4`: 9-15 V 3 A, 15-20 V 5 A).
  - The charger repeats the whole pair about every 378 ms (Get_Sink_Cap at +83 ms, then the Get_Sink_Cap_Extended, then a fresh list), with identical words each time.
  - PDO words: `0x0A01912C` (5 V 3 A, unconstrained-power bit set), `0x0002D12C`, `0x0003C12C`, `0x0004B12C`, `0x000641F4` (20 V 5 A), PPS `0xC9A43264` (5-21 V 5 A, 105 W), AVS `0xE004B1F4`.
  - The run needed no Source_Capabilities_Extended exchange.
  - E-marker read: none (no cable). Discover Identity from the source: none seen. The sniffed identity is not exposed.
  - Pattern `5a-without-emarker` again (5 A offered with no cable and no SOP' exchange).
  - The charger sent one Vendor_Defined of its own (+7.6 ms after our Sink_Capabilities_Extended, repeated every list).
- **Full charger test, default plan, twice**: **34 pass / 7 fail / 21 skip both times**, 7 PDOs, "cable not read; source offers 5 A".
  - The 7 fails are the five legacy first rows and the two PPS 21 V rows.
    - Legacy: FCP 5 V unsupported at 5.01-5.02 V, SCP 5 V unsupported, AFC 9 V unsupported, VOOC 5 V "needs load (3 tries)", VIVO 5 V no response.
    - PPS 21 V: `13->21 V` capped at 19.42 V, and `21 V 3 A` capped at 19.41 V / 19.42 V.
  - Everything else passes:
    - PD 5/9/12/15 V 3 A and 20 V 5 A (5.01-19.41 V measured).
    - All five AVS rows (14.5 V, 14.5->20 V, 20->14.5 V, 14.5->11.7 V, 11.7->9 V).
    - PPS 13 V, 21->13 V, 13->9 V, 9->5 V, 13 V and 19.9 V.
    - QC2 5/9/12 V, QC3 5/9/12/9/5 V, QC3 Class B 5 V and 12 V (20 V skipped, Class A only).
    - UFCS 5/3.4/4.4/5.5/8.2/11/5 V.
  - QC3+ reads "no QC3+ (5 V baseline pass)". SVOOC rows are skipped ("request failed", never triggered). Not advertised: EPR fixed, EPR AVS.
  - Earlier FH22 runs: 2026-11-07 22/16/21 (older plan, UFCS and AVS rows then new), 2026-11-10 PD-only 15/2/2. The fail set is the same kind (legacy-unsupported plus the PPS 21 V fold), nothing new.
  - The two runs differ only in the last digit of a few measured values.
- **`--units ufcs` twice** (build a8eda966, 7 pass each): `[UFCS] cap 1: 3400-5500mV 1000-3000mA`, `cap 2: 5500-11000mV 1000-4000mA`.
  - No mode above 11 V exists, and the current plan has no 12 V UFCS row. So neither run shows a 12 V refusal or a `[UFCS] refused` line.
  - Measured 5.000 / 3.423 / 4.403 / 5.495 / 8.183 / 10.978 / 5.006 V (run 1) and 5.005 / 3.415 / 4.403 / 5.495 / 8.180 / 10.968 / 5.015 V (run 2).
  - No Refuse of any kind appeared, so the busy-retry path (a8eda966) was not exercised.
  - **`[UFCS] exit acked after 9 ms vbus=5006` and `after 11 ms vbus=5015`**: after the ack VBUS stays at 5.004-5.015 V until the K2's own Rd-off detach 510 / 520 ms later (the only power samples in that window: 5004, 5008 mV and 5004..5015 mV). The VBUS dip of `ufcs-exit-cuts-vbus` is gone. The dark phase that follows (VBUS 0.96 -> 0.35 V within 150 ms) is the unit detach.
  - UFCS rows hold a Ping/ACK every 100 ms.
- **Reboots and stack.** No reboot on any image. Uptime against wall clock was checked at each ping: the PD Spec image read 246.1 s, 469.9 s and 1165.8 s at 246, 470 and 1166 s after its flash.
  - Default image stack low point: 5376 B free of 10048 B after the charger tests and UFCS runs (6336 B on the fresh boot after the last re-flash).
  - PD Spec image: 3672 B free of 7872 B after three runs. IRQ stack low: 1152 B of 1344 B.
- **PD Spec Check** (image fdef1abd): the caps note reads "PPS without AVS". All three sessions saw 5 fixed PDOs plus the PPS APDO and no AVS APDO, so every `avs_*` check is skipped.
  - The charger does list AVS in the default image after the SKEDB exchange. On this image the cause is not established.
  - The PD Spec image runs with the same default Skedb sink-cap-ext mode, but the run keeps no PD message trace. The CDC stream carries item lines only, and no Black Box dump was taken on this image. So the record cannot show whether the K2 answered Get_Sink_Cap_Extended in the pd-attach session, or whether a second Source_Capabilities came.
  - No PD Spec run on the FH22 covers AVS. The brick goes back to the shop, so this stays open for the next AVS-capable source.
  - Three runs, `pd attach` before each, run 3 with `--pps-full`:

| check | run 1 (default families, 191 s) | run 2 (default, 207 s) | run 3 (`--pps-full` 20 mV whole window, 683 s) |
|---|---|---|---|
| score / pass / fail / skip / unverified | 160 / 21 / 5 / 7 / 1 | 162 / 20 / 6 / 7 / 1 | 279 / 19 / 7 / 7 / 1 |
| accept_time worst (limit 17 ms) | 11.2 | 11.0 | 11.4 |
| ps_rdy_time worst, fixed steps (limit 325 ms) | 258.7 (1 -> 5) | 258.2 | 260.0 |
| src_start (>= 25 ms) | 35.2 | 35.2 | 34.3 |
| rise / fall time (limit 310 ms) | 202.1 / 206.2 | fail "not seen" on the first 1 -> 2 move / 206.1 | same first-move miss / 208.1 |
| ps_rdy_early / ps_rdy_low / overshoot / accuracy | pass (5.023 V / 8.964 V / 4.979 V / 5.010 V) | pass (n 19 of 20 for accuracy) | pass (n 19 of 20) |
| pps_monotonic (>= -8 mV) | fail 2, worst -398 mV at 100 mV step up to 20.0 V | fail 2, -400 mV | fail 4, **-481 mV at the 20 mV step up to 20.0 V** |
| pps_accuracy (5 %) | fail 35 of 446, worst 19.411 V | fail 35, 19.410 V | fail 70 of 1986, 19.417 V |
| pps_overshoot (peak below the new level's lower bound) | fail 14, worst 19.404 V | fail 14, 19.394 V | fail 27, 19.410 V |
| pps_band (25 ms) | fail 15, never in band | fail 15 | fail 15 |
| pps_ps_rdy (27 ms) | pass, worst 26.9 ms | pass, 27.0 ms | **fail 1**, 27.2 ms (a 500 mV step) |
| pps_transient (150 ms) | pass | pass | pass (5.1 ms) |
| pps_status (Get_PPS_Status) / time | fail 4 of 8 ("voltage") / pass 7.8 ms | same / 7.5 ms | same / 8.3 ms |
| pps_keepalive (12-15 s) | pass 13.387 s | pass | pass 13.384 s |
| Hard Reset from ~19.41 V (K2-sent): off / dark / on / caps | 282 / 749 / 25 / 144 ms, pass | 275-282 / 769 / 0 / 163 ms, pass | 275 / 769 / 0 / 156 ms, pass |
| detach from 19.41 V: off / back / re-attach / caps | 260 / 389 / 180 / 159 ms, pass | pass | 244 / 380 / 180 / 138 ms, pass |
| source Hard Reset during the run | none (source_reset 0) | none | none |

  Per programmable pass (all three runs, PPS APDO 5-21 V 5 A):
  - PS_RDY from the Accept: 20.7-24.4 ms at 20 mV steps, 23.8-24.1 ms at 100 mV, 26.8-27.2 ms at 500 mV, and 232-233 ms on the 5 <-> 21 V slams (against tPpsSrcTransLarge).
  - The worst accuracy error is the 21 V point (-1575..-1590 mV).
  - Every pass reports `pps_status` "voltage" fault bits on the Get_PPS_Status asked at the top.
  - The 20 mV whole-window pass adds 1540 moves and only 35 more accuracy fails (55 against 20), all in the fold region.
  - Not a charger finding: the first 1 -> 2 transition of runs 2 and 3 lost its final-level sample ("live band", poll gap 17-19 ms, K2 HID busy right after `pd attach`; run 1 had it). That is the only `rise_time` / `accuracy` n-of-20 gap.
  - `pps_settle` is unverified by design (weight 0; 24 / 26 / 434 fails counted).
  The PD Spec result keeps per-pass aggregates (worst error, minimum delta, fail counters), not each 20 mV point, so the >= 18 V points of the whole-window run are known only through those aggregates; the per-point table below comes from the charger-test PPS / AVS deep sweeps.

##### Above 20 V (FH22, 2026-11-15)
The converter cannot deliver more than about 19.8 V (peak 19.81-19.83 V).
- It tracks every request up to 19.9 V (the last one it follows) at 60-95 mV below it.
- From a request of exactly 20.0 V (the fixed-20 V setpoint) up to the advertised 21.0 V it holds 19.40-19.43 V. The 20 mV PD Spec run puts the fold between 19.98 and 20.00 V, a step of -481 mV into 20.00 V.
- It says yes every time: Accept (7.6-10.9 ms), PS_RDY normally (about 28-33 ms after the Request, one 9.9 ms at 20.4 V where the output did not move), no Reject, no Hard Reset, no VBUS drop. A 21 V contract stays live at 19.4 V with the output flat (the Get_PPS_Status at the top reports the voltage fault, 4 of 8 queries).
- This is `pps-folds-to-fixed-20v` plus `output-capped-below-advertised`. It is measured at 100 mV steps for the first time across the whole top end, on two builds (the default image a8eda966, flashed twice, and the PD Spec image fdef1abd). All values are with no load on the output.
- (a) AVS deep sweep (`ct_start.py --avs-sweep`, 9.0-20.0 V at 100 mV, 1 A, 540 ms per point):
  - All 111 points Accept (7.5-11 ms) and PS_RDY (25.7-33 ms from the Request; 9.6 ms once at 10.9 V; 141.9 ms for the first point, 9.0 V coming from the 5 V of the row before). No Reject, no reset.
  - Output at the end of each point: 18.0 V -> 17.930 V ... 19.9 V -> 19.810 V (offset -60..-90 mV, mean -75 mV). 19.810 V is the highest value the charger delivered.
  - **20.0 V (the APDO top) -> 19.423 V** (min/max over the point 19.423 / 19.616 V: still settling down from 19.9 V). AVS 20.0 V in the main plan passes at 19.42 V.
- (b) PPS 5-21 V deep sweep (default run 1; run 3 agrees within 30 mV):
  - 18.0-19.9 V: offset -74..-95 mV (mean -82 mV; run 3: -62..-87 mV), peak 19.815 V (run 3: 19.825 V) at the 19.9 V request.
  - **From 20.0 V on every point lands at 19.400-19.419 V (run 3: 19.406-19.434 V)**. The error against the request grows linearly from -0.60 V to -1.59 V at 21.0 V.
- (c) Fixed 20 V (PD 20 V 5 A row): 19.413-19.419 V in every run, 19.41 V in the row text. It passes inside the PD +-5 % window.
  - No sag at no load (VBUS band 19.40-19.43 V, no excursion) and no Hard Reset. No load test was run, so the droop under current is unmeasured.
  - Step response: 13 -> 21 V reaches 19.31 V in 93 ms and 19.42 V in 173 ms (PS_RDY at 145 ms). The PD Spec 5 -> 20 V step peaks at 19.434 V and settles at 19.418 V (PS_RDY 258 ms from the Accept, rise 202 ms).
- (d) PD Spec 20 mV whole-window run: the fold shows in the aggregates only (see above).
  - `pps_monotonic` 4 fails (worst -481 mV at the 20 mV step to 20.0 V, the 100 mV pass -402 mV).
  - `pps_accuracy` 70 fails of 1986 (55 of them in the 20 mV pass). The +-5 % lower bound passes the 19.41 V fold up to a 20.43 V request, so the failing points are about 20.45-21.0 V, up and down.
  - `pps_overshoot` 27, `pps_band` 15 (never inside the new level's band).
  - PS_RDY within 27 ms except one 27.2 ms at a 500 mV step.
  - **No source Hard Reset** (source_reset 0). The K2 Hard Reset from 19.414 V recovers: off 275 ms, dark 769 ms, caps 156 ms.

The firmware keeps no per-point verdict for a deep-sweep point (the results hold one S row per sweep). The columns below are rebuilt from the trace, and the verdict is derived. A point **tracks** while the error is within -100 mV (all requests up to 19.9 V). It is **folded** from 20.0 V on (error -600 mV and growing). Against the PD +-5 % rule, the points 20.0-20.4 V are still inside the window (19.41 V is within 5 % of 20.43 V and below), and 20.5-21.0 V are outside it. AVS has no point above its 20.0 V top, shown as -.

| request (V) | PPS run 1 VBUS at point end (mV) | error (mV) | Accept / PS_RDY after the Request (ms) | PPS run 3 (mV) | AVS run 3 (mV) |
|---|---|---|---|---|---|
| 18.0 | 17921 | -79 | 10.7 / 29.8 | 17934 | 17930 |
| 18.1 | 18016 | -84 | 10 / 29.3 | 18033 | 18020 |
| 18.2 | 18121 | -79 | 9 / 29.8 | 18128 | 18124 |
| 18.3 | 18226 | -74 | 8.7 / 27.9 | 18220 | 18223 |
| 18.4 | 18318 | -82 | 9.2 / 28.5 | 18324 | 18340 |
| 18.5 | 18426 | -74 | 9.2 / 29.1 | 18429 | 18423 |
| 18.6 | 18521 | -79 | 8.1 / 27.9 | 18536 | 18528 |
| 18.7 | 18623 | -77 | 8.9 / 28.9 | 18625 | 18623 |
| 18.8 | 18724 | -76 | 10 / 27.7 | 18728 | 18721 |
| 18.9 | 18819 | -81 | 9 / 28.9 | 18823 | 18829 |
| 19.0 | 18915 | -85 | 8.1 / 28 | 18928 | 18924 |
| 19.1 | 19019 | -81 | 8.8 / 28.7 | 19038 | 19023 |
| 19.2 | 19118 | -82 | 8 / 27.8 | 19124 | 19126 |
| 19.3 | 19213 | -87 | 9.1 / 28.9 | 19229 | 19223 |
| 19.4 | 19314 | -86 | 8.3 / 28 | 19320 | 19326 |
| 19.5 | 19410 | -90 | 8.9 / 28.8 | 19423 | 19431 |
| 19.6 | 19514 | -86 | 8.9 / 27.4 | 19526 | 19530 |
| 19.7 | 19613 | -87 | 8.9 / 28.7 | 19613 | 19616 |
| 19.8 | 19705 | -95 | 9.7 / 28 | 19718 | 19726 |
| 19.9 | 19815 | -85 | 9.9 / 28.6 | 19825 | 19810 |
| 20.0 | 19400 | -600 | 8.3 / 32.9 | 19419 | 19423 |
| 20.1 | 19406 | -694 | 9.7 / 29.3 | 19425 | - |
| 20.2 | 19413 | -787 | 10.9 / 30.7 | 19413 | - |
| 20.3 | 19413 | -887 | 9.4 / 29.3 | 19425 | - |
| 20.4 | 19400 | -1000 | 8.8 / 9.9 | 19423 | - |
| 20.5 | 19406 | -1094 | 9.4 / 29.4 | 19423 | - |
| 20.6 | 19410 | -1190 | 8.9 / 29.6 | 19434 | - |
| 20.7 | 19419 | -1281 | 10 / 29.3 | 19416 | - |
| 20.8 | 19413 | -1387 | 9 / 27 | 19423 | - |
| 20.9 | 19416 | -1484 | 9.9 / 29.1 | 19423 | - |
| 21.0 | 19406 | -1594 | 8.7 / 29.4 | 19423 | - |

Verdict, unchanged but now complete: a protection trip or a stalled ramp does not explain it. The output stage regulates to the request up to 19.9 V and falls to its fixed-20 V setpoint (19.41 V with no load) for any request of 20.0 V or more, while the list advertises PPS to 21 V and AVS to 20 V. A sink that wants 20 V from this charger gets 19.4 V (fixed 20 V and AVS 20 V pass the +-5 % rule). A PPS request above 20.43 V fails the accuracy rule. Charger-test handling stays `Reason::Capped` for the PPS 21 V rows.


### Baseus EnerFill FH22 2C1A 140W charger (2x USB-C + 1x USB-A, PB7850Z) (2026-11-17, 1.0.3-73-5ff1ca31)
Same FH22 family as the 1C 100W brick above, a different converter: no 19.4 V fold, FCP and AFC work.
- SPR list (6 PDOs, PDO1 EPR-capable): fixed 5/9/15/20 V, PPS 5-11 V and 5-21 V.
  - Cable identity off and no cable read: 3 A everywhere.
  - Through its own cable (passive EPR e-marker, VID 0x315B, 50 V 5 A, USB 2.0; the charger queries SOP' ~1.5 s after attach and re-announces): 20 V 5 A and both PPS at 5 A.
  - With the builtin EPR 50 V 5 A identity: 9 PDOs after EPR entry, EPR 28 V 5 A pass (27.93 V), EPR AVS 15-28 V 5 A pass.
  - With the CUKTECH 6 A identity: no EPR bit.
- **K2 defect (open, k2/epr-default)**: on its own EPR cable with cable identity off, the planner ended the EPR fixed and EPR AVS rows NoOffer ("EPR: not offered") ~14 ms after the EPR-capable list and never sent EPR_Mode entry. The header read "cable not read", although the charger's SOP' exchange with the real cable had been seen.
- `hard-reset-on-late-request`, EPR (own EPR cable, cable identity off): after the charger test's list-only EPR entry, the last EPR_Source_Capabilities chunk got no EPR_Request.
  - The sink went Ready, and the Runner's first EPR row reached Requesting without sending. The source Hard Reset 31.6 ms after the chunk.
  - With the builtin spoof the Runner's Request happened to leave at 25.9 ms.
  - Fixed in k2/epr-latency: the PD engine answers the last chunk itself in the same `service()` pass, with an EPR_Request for the contract's level (PDO 1), never held for SinkTxOK. Host-tested, hardware check pending.
- PD fixed 5.00-19.97 V and both PPS ranges up to 21 V pass. Pattern `late-ps-rdy-small-pps-step`: PS_RDY worst 31.1-32.5 ms, 88-92 of 652 PPS moves over 27 ms (four Deep runs).
- Legacy: FCP 5/9/12 V, AFC 9/12 V, QC2 and QC3 to 12 V (Class A) pass; UFCS 3.4-11 V pass; SCP detected and the 10 V setpoint write is acked but VBUS stays at 5.00 V; VOOC needs load; VIVO no response.
- UFCS on the USB-A port (2026-12-08): the first handshake 5-10 s after mains power-up got no reply (class none x3). A retry 50 s later passed. Seen once.
  - UFCS cap 2 (11 V) read 1000-1820 mA instead of 4000 mA the same day, after our own raw SCP register writes from the lab (none undone). A power cycle restored 4000 mA. That is a lab artefact, not a quirk, and the K2's own SCP path does not cause it.
- SCP on a USB-C port (2026-12-04 soak streams in the integ worktree, 30+ runs, port not recorded; 2026-12-08 card 1 on C1, 1.4.2-100, no stream):
  - Limit block 0x92..0x95 = B2 CC 5E 9E (decoded 5-12 V, 0.3-3 A) in every soak run. Card 1's plan shape (12 V top, 3 A) matches it, but the block itself was not read.
  - 10 V 2.25 A (16-bit 0xB0/0xB1 write only) and 4.5 V 3 A (also the 8-bit 0xCA write that moves TOPADRE and CUKTECH) are acked. VBUS stays 5.00 V: "acked, no change". 12 V is skipped after the 10 V miss.
  - The label lists SCP 10 V 2.25 A on the USB-A port only.
  - **USB-A port, 2026-12-08**: SCP 10 V and 12 V reached through the multi-byte 0xB8 write (pattern `scp-16bit-set-stored-not-applied`). Deep run on 1.4.2-147-5485b928: SCP 5 V / 10 V 22.5 W / 12 V 27 W / 5 V pass, 4.5 V skipped "set not taken" (5 V floor), FCP 5/9/12, AFC 9/12, UFCS 7/7, QC2 3/3, QC3 5/5 pass. Total 25 pass / 0 fail / 13 skip.
  - The USB-C ports with this build: not run yet.
- Xiaomi SVID 0x2717 listed; the sink-initiated chain ends with Not_Supported on the 9th message (3 tries), Mi 6A rows skipped "chain unfinished". Under investigation by the operator.
- **2026-11-17 late (1.0.3-109-3a0af610)**: the chain now completes and is ACCEPTED.
  - Runtime HMAC (priv/ keys) answers 0205 with the adapter-0 digest `CE9BB12D…` and 0108 with `4E450D73…`. The charger answers `0x27170208 = 00000001` (verified) on every attach, with every cable (none / own 0x315B / genuine Xiaomi 20K 0x2717 / spoofed CUKTECH 2B01:4051, mi-2717, kowsi-6a).
  - The offers NEVER change after the handshake. Every Source_Capabilities in every run is bit-identical (20 V 5 A, PPS 5-11 V 5 A, PPS 5-21 V 5 A; 9 PDOs incl. EPR 28 V 5 A with the EPR cable).
  - `0x2717010A` is answered Not_Supported even in the verified state (mi-010a-1). The CUKTECH 120 W differs: it re-announces PPS 6 A only after the 010A/020A exchange.
  - The 6 A gate is a cable-side one. The charger sends SOP' UVDM `0x27170104` + 4 random words only to a cable whose Discover Identity shows VID 0x2717 (mi-top-id5b; 0x2717-spoofs in mi-cab-*). 2B01/0x315B identities get no challenge.
  - Answering the challenge with HMAC-SHA256(secret[i], challenge ‖ 0) never raised the caps. The test used all 10 phone keys, digest half 0/1, reply cmd 0x...105 and mirrored 0x...204 (mi-cab-k0..k9, mirror sweep).
  - Conclusion: this unit implements the 0x2717 auth but caps every rail at 5 A. Its 140 W is EPR 28 V 5 A, and the 20 V rail is 5 A by spec. No HyperCharge 6 A offer exists to unlock. The Mi 6A rows correctly stay "not unlocked".
  - The 010A probe after a verified 0208 (2374f853) is withdrawn. It went out ~8 ms behind the step-8 Get_Source_Cap, before its Source_Capabilities. It got no GoodCRC, and the charger answered with a Hard Reset (mi-vibe-final-mi2717-seed, 253920-253964 ms). A 0208 = 1 now finishes the chain with that Get_Source_Cap alone.
  - The built-in identities `mi-2717-epr` and `kowsi-6a` (ids 6 and 7) were removed on 2026-11-17, because neither ever raised an offer. A stored or remote 6 or 7 now reads as the default EPR spoof (id 1).
  - Id 5 (`mi-2717`) followed the same day: its words became built-in id 2 (Xiaomi 6A), and a 5 reads as id 1 too.
- **2026-12-06 (phone-side key sweep `0..9` via `k2_remote.py mi-sink-key`, `1.3.0-1174-46652864-dirty`)**: tested all 10 Xiaomi `0x2717` keys (`0..9`) on the phone-side SOP handshake (`0x27170104`..`0x27170208`).
  - Every key `0..9` produced distinct `0x27170205` / `0x27170108` HMACs and the charger accepted it (`0x27170208 = 1`). Post-auth `Source_Capabilities` stayed unchanged: no >5 A / 120 W HyperCharge mode unlocked by key index.
  - Confirmed why worktree builds previously failed Xiaomi auth: `priv/` lived only in the main repo checkout, so worktrees compiled against zero stubs. `Makefile` now resolves `PRIV_DIR` via `git rev-parse --git-common-dir` and mounts it read-only in `docker-build`.

### Xiaomi 20K power bank (full charger test, 2026-11-07)
- Source_Capabilities: 5 V 3 A, 9 V 3 A, 12 V 3 A, 15 V 3 A, 20 V 2 A, PPS 5-11 V 3 A (PDO 6), PPS 5-20 V 2 A (PDO 7). SVID 0x2717 is listed and the auth chain finishes; the post-chain list is identical (no 6 A).
- `hard-reset-on-6a-over-offer`: the Mi 11V 6A row (RDO 0x63044C78) is answered by a source Hard Reset 7 ms after the Request.
- `qc3plus-down-needs-wide-pulse`: the QC3+ unit walked 5, 9, 12 V up. The 12 to 9 V step then sent 135 down pulses of 40 us and VBUS stayed at 11993 mV. The engine ended the row "no response" and skipped the rest as "no QC3+ resp".
  - A lab sweep of the down pulse width at the same point (VBUS read each batch): 40, 100, 150 us flat. 175 and 200 us stepped down, about 200 mV per 50-pulse batch, with 12 to 9 to 5 V all passing.
  - The bank slews at a fixed rate toward the commanded level (each 50-pulse batch moves about 200 mV whatever the pulse count). So the learned "step" of 5 mV per pulse is not a per-pulse step.
- `preauth-list-after-reset`: the source announced 5 fixed PDOs ~1 s after the reset (123504) and the full 7 PDOs at 124146. Before the fix the runner read the short list as "offers changed", skipped every row from PDO 6 up and never tested PDO 7 (PPS 5-20 V).
- `qc-only-unacked-rise` (same day): the bank is QC-only. It follows D+/D- levels and moves VBUS on the AFC / FCP / SCP handshake levels alone, and never answers the protocol itself: AFC 9 V "overvoltage" at 9.69 V, 12 V "no response", SCP all rows 6.7 V.
  - Handling: an AFC / FCP / SCP session that never got a protocol answer (a CRC-valid ACCP frame or ack, or an AFC byte exchange) ends Unsupported whatever VBUS did. The rest of that protocol's rows are skipped as unsupported.
  - A real overvoltage still aborts and drops VBUS (the abort resets both lines to 0 V). Only the label changes. Once the charger has answered, an overshoot stays an overvoltage.
  - Open: FCP 5 V in the same log read CRC-valid ACCP frames before its overvoltage, and 9/12 V passed with acked frames, so those rows are not covered by the rule. The user decided to keep the FCP 9/12 V passes: the bank really answers FCP.
  - Since 435c448d a VIVO session follows the same label rule on the guard path only. VBUS past the guard before one frame of the charger was heard ends `Unsupported`, not `Overvoltage` (the UART claim holds the same D+/D- levels a QC bank follows). VIVO's own `NoResponse` / `NoHandshake` results are unchanged.
  - Host-tested, not yet on hardware.
- `qc-follows-ping-level` (same day; inferred from VBUS and D-, the logs hold no AFC wire bytes): the AFC 9 V row never meets a 9 V level.
  - In all five recordings VBUS leaves 5 V at about +505 ms after `start AFC` (the 500 ms settle ends, the first master ping puts D- at 2.0 V, D+ stays 0.6 V). It climbs about 120 mV/ms toward **12 V**: rec2 6546 mV at +520 ms, 11993 mV at +572; rec4 9483 at +546, 11993 at +577; rec7 5964 at +521, 11994 at +572; rec3 10144 at +549; rec9 6.13 V at +518, 9986 at +549 (the engine then resets the bus; the row's "measured" 8.98 to 10.17 V is just where VBUS was at the next sample).
  - The D- samples in that window read 1.95 to 2.04 V, our own ping level. A QC2 front end that compares D- against its low threshold reads D+ 0.6 V with D- 2.0 V as the 0.6 V / 0.6 V request (12 V). An AFC charger given 0x46 would stop at 9 V.
  - The bank regulates a real 9 V at 8.98 V in QC2, FCP and QC3+ rows, so 9.99 V is not an AFC 9 V overshoot.
  - The AFC 12 V row in the same runs never moves from 4.96 V. The bank's QC detect needs D+ at 0.6 V for about 1.25 s. The 9 V row starts with the lines already up (about 0.9 s) plus the 500 ms settle, and the 12 V row starts 0.5 s after our own abort reset. So it is most likely a timing artifact, not a second protocol answer.
  - rec9 (firmware with the unanswered-session rule) still ended Overvoltage, which means `Engine::acked_` was set. At least one of the first two AFC exchanges (about +500 and +525 ms) passed the two slave-ping width checks and the one-byte frame decode (parity and content are not checked). Whether that was a real answer or the bank's own D- activity is not known.
  - The 110 % guard did its job (the abort fired just past 9.9 V and VBUS dropped). Only the label is open.
  - Handling (d2890dd3, host-tested, not yet run on the bank): every AFC exchange logs `[AFC] n=<exchange of the session> tx=0x.. rx=<byte or -1> vbus=<mV>` (tx byte, rx byte and the VBUS sample right after it). A first exchange that gets no slave ping is retried once after D- sat low for 100 ms, then the session ends (`Unsupported` while unacked), instead of three sends of three back-to-back wire attempts. What counts as an ack is unchanged.
  - Still open: require all three sends before an AFC answer counts. The other option, waiting out the port's BC1.2 short before the first ping, is now in the engine (see `afc-dcp-short-open`). The TOPADRE port showed that a ping sent while the short is closed gets no answer.
  - Protocol-lab steps for the bank (for whoever has it on the desk; nothing here ran): run `python3 tools/proto_lab.py script afc` (the AFC 9 V request with a VBUS watch), or `k2_remote` with the AFC unit alone, and read the `[AFC]` lines.
    - VBUS already near 12 V on exchange 1, with `rx` of -1 on a retry that follows, means the ping level alone moved the bank and no AFC byte was heard.
    - A decoded `rx` on every exchange, with VBUS following `tx` (9 V for 0x46, 12 V for 0x79), is a real answer.
- `cable-gated-5a-apdo` (aad7018, same day): with the cable shipped with the bank (e-marked; the bank is the VCONN source and reads it, the K2 sink does not see SOP'), PDO 6 becomes PPS 5-11 V **5 A** (raw 0xC0DC3264, 55 W) instead of 3 A. Every other PDO is unchanged.
  - This is the "10 V 5 A" mode: a manual PPS request on PDO 6 at 10 V 5 A is accepted and settles at 9985 mV.
  - Without an e-marked cable the bank caps PDO 6 at 3 A whatever the 0x2717 chain does.
  - Full run on that cable: 36 pass / 14 fail / 9 skip, QC3+ all five pass. The Mi 6 A rows still end "not unlocked (source reset)" (6 A is over the 5 A APDO).
  - The Mi 11 kernel (`docs/research/xiaomi-10v5a.md`) never asks above the advertised APDO current. So the unlock is the cable, not the auth chain (corrected 2026-11-17 below: it takes both).
  - A generic e-marked EPR cable (50 V 5 A) gives the same 5 A PDO 6 (same raw 0xC0DC3264). Any 5 A e-marker unlocks it, nothing Xiaomi-specific.
- `spoof-not-enough-for-5a` (same day; corrected 2026-11-17 below): on the K2 top port the bank offers PDO 6 at 3 A with the real EPR cable. It still offers 3 A with the byte-exact EPR 50V 5A identity spoofed in Ra mode, although it sent SOP' Discover Identity, got our reply 0.6 ms later and GoodCRC'd it (Source_Capabilities 195 ms after).
  - Cause not proven (inferred: VCONN current sensing, or top-port CC wiring hides the cable).
  - Back on the bottom port with the real cable: PPS PDO 6 at 11 V 5 A accepted, VBUS 10988 mV (no load).
- **2026-11-17 (1.0.3-120-5d75fec4 on the top plug with no cable, and `2026-11-17-pd-nospoof`)**: the 5 A PDO 6 needs a 5 A cable identity AND the finished 0x2717 chain.
  - With the EPR 50V 5A identity spoofed in Ra mode, PDO 6 is PPS 5-11 V 3 A at attach (raw 0xC0DC323C) and 5 A after the chain (raw 0xC0DC3264). The bank answers 0x27170208 with 00000000, the K2 sends 0x2717010A, the bank answers 0x2717020A 00000000, the K2 sends Get_Source_Cap, and the next Source_Capabilities carries the 5 A word.
  - Without the spoof (cable identity off, nothing answers SOP') the same chain finishes with the same replies, and PDO 6 stays 0xC0DC323C.
  - In both runs the post-chain list also clears PDO 1 bit 25 (0x0201912C -> 0x0001912C). Every other word is unchanged.
  - This corrects `spoof-not-enough-for-5a` (the spoof is enough once the chain has run) and the "the unlock is the cable, not the auth chain" sentence of `cable-gated-5a-apdo`.
  - The 0205 reply is the same in both runs, `B5F1B009…`, the same digest as the CUKTECH 120 W C1 reference capture. None of the firmware's adapter candidates matches it (`[MI] 0205 no-match`).
  - The spoofed run's full-current PPS row still asked 11 V 3 A on the 5 A APDO. The planner read the unread-cable 3 A default and did not follow the re-announce. Fixed since: the row follows the spoofed identity and the re-announced current.
  - The step walk shows `pps-coarse-step-100mv` (see the pattern table) on both runs.
- OP15 inline, 2026-11-07 (32a279f, bank -> its own e-marked cable -> K2 bottom, K2 top -> OnePlus 15):
  the K2 sent no frame at all (0 TX lines, auto-GoodCRC off) over two attaches; the phone's Discover Identity was answered by
  the bank only, PPS stepped without a reset. Two patterns:
  - `cable-read-race-at-attach`: on the same cable the bank's SOP' cable read failed on one attach (`SOP' msg 0x0081, 0 objects`)
    and the list stayed 3 A (20 V 2 A, PPS 5-20 V 2 A; the OP15 took 18.8 W on PPS 7.6 V); on the next attach the read returned
    5 objects and the list rose to **20 V 5 A, PPS 5-11 V 5 A, PPS 5-20 V 5 A** (the OP15 took 39.2 W at 14.9 V 2.63 A). So the
    5 A list covers all three PDOs, not only PDO 6 (the earlier runs had 20 V 2 A there). The 5 A list also set the fixed PDO 1
    "unconstrained power" bit (raw 0x0A01912C vs 0x0201912C); whether the bank was on external power is not known. Handling:
    a 3 A list on a known 5 A cable is not proof the cable or source lacks 5 A; a re-attach may differ.
  - `shared-pd-firmware-0xa819`: Discover Identity VID 0x2B01, PID 0, bcdDevice 0xA819, ID header 0x05802B01 (DFP product type
    power brick, modal operation, connector type unset) - the same VID and bcdDevice as the CUKTECH 10 Ultra C1 (header
    0x05C02B01, connector type receptacle). Same PD firmware family, configured per product (inferred; bcdDevice is a vendor
    value). The OP15 sent this bank an unstructured VDM on SVID 0x2B01 (cmd 18), so the phone knows this vendor.

### Xiaomi PB200SZM power bank
- `auto-off-no-load`: USB-A output switched off during QC2 9 V with no load; a full run needed trickle mode (double-press).
- USB-C: PD 5–20 V, PPS 5–11 V and 5–20 V, QC2/QC3 ≤12 V, FCP ≤12 V; no AFC on C (AFC 9 V on A). Ports use different protocol sets.

### UGREEN Nexode Air 65W (X865)
- `avs-after-skedb` (2026-11-04, bottom port, Black Box): the first Source_Capabilities has 6 PDOs (5/9/12/15/20 V fixed, PPS). The 7th, an SPR AVS APDO (0xE004B145: 9-15 V 3 A, 15-20 V 3.25 A), appears only after our Sink_Capabilities_Extended.
  - Sequence: Get_Sink_Cap, our Sink_Capabilities 1.6 ms later, Get_Sink_Cap_Extended 6.3 ms after that, our SKEDB (Sink Modes 0x23) 1.6 ms later, then Source_Capabilities with 7 PDOs 14.6 ms later.
  - Not_Supported or no answer: 6 PDOs. Without the answer to Get_Sink_Cap_Extended it is a PD 3.0 charger to us.
- Source_Capabilities_Extended (25 B): VID 0x2FE6, PID 0, XID 0, FW 1, HW 1, PDP 65 W, EPR PDP 0, source inputs 0x03, no batteries. No AVS bits there.
- Discover Identity on SOP' gets Not_Supported.
- PS_RDY before the output is there on PPS slams (2026-12-11, APDO 6, no load): 5 -> 21 V sends PS_RDY 56-96 ms after the Accept with VBUS at 13.3-19.3 V. 21 -> 5 V sends it at 74 ms with VBUS 9.9 V. The band comes at 100-107 ms.
  - It varies per slam (one 21 -> 5 V waited 279 ms).
  - PD Spec `pps_rdy_early` fails it: a finding, not a K2 artefact.
- Its GoodCRC for our Get_Source_Cap_Extended arrives ~118-121 ms after TX_START, so the TX result window had to be understood as ambiguous (not "no answer").
- SPR AVS rows pass consistently (2026-11-04, 5c548f7, bottom port, two back-to-back `--units pd` runs, 7 PDOs both times so the AVS APDO was listed): 19 pass / 0 fail / 2 skip each run.
  - AVS 14.5 / 20 / 20→14.5 / 14.5→11.7 / 11.7→9 V all pass in both runs. No Hard Reset, no reboot.
  - Skips are EPR fixed + EPR AVS (not offered by this 65 W unit).
- Spec-validated 2026-11-04 against USB PD R3.2 V1.2 (Table 6.15, Table 4.3, Table 6.22, Table 6.61 byte 17, §7.9.2, §7.31.3):
  - APDO 0xE004B145 is the spec's own 65 W example.
  - SPR AVS has a fixed 9-20 V range, and the APDO carries only the two current fields (a PDP byte exists only in EPR AVS, Table 6.16).
  - The SKEDB-gated re-announce is a permitted capability-change Source_Capabilities, and re-planning from the latest caps is required.
  - Settled AVS accuracy is ±5 % + 0.5 V, so our pass band (target + max(10 %, 600 mV)) is wider than spec, never stricter.
- 2026-11-10 (aebb430 / d6c90e7, top plug, HID-powered, no spoof; the list read that day: fixed 5/9/15/20 V 3 A - no 12 V - PPS 5-11 V and 5-21 V 3 A, AVS raw 0xE004B12C, i.e. a different list from the 2026-11-04 one with AVS 0xE004B145: the source varies its list between sessions): 7 PDOs incl.
  SPR AVS 9-20 V 3 A, PPS 5-11 V 3 A and PPS 5-21 V 3 A.
  - `--units pd` 22 pass / 1 fail / 2 skip (fixed 20 V 20.06 V, PPS 5-21 V reaches 21 V, AVS 20 V 20.07 V); the fail was
    a K2 step-walk false fail (base read before it settled). With Wake ON after the wake-vs-test fix (72c2e28):
    23 pass / 0 fail.
  - Manual 20 mV walks on both PPS APDOs: every step follows, +17..+21 mV.
  - AVS sweep 9.0-20.0 V, 100 mV steps (`pd request 7`): all 111 points Accept + PS_RDY, VBUS within -47..+66 mV, slow
    monotonic slew (no step skipped), 20.0 V -> 20.07 V. The clean AVS reference against the FH22's
    `pps-folds-to-fixed-20v`.
- 2026-11-15 (1.0.2-80-e9e4cd73; the first Legacy unit's SCP group): the
  SCP 5 V detect row passes, the 10 V row (the 0xA0..0xB2 writes are acked) ends "timeout" with VBUS flat at 5.00 V, and the
  12 V row reads differently from run to run. Pattern `output-reset-after-unanswered-scp` (same signature as the IQ4): in runs
  1a and 1b the source cut VBUS (0.1 V for ~1 s) 27 ms after row 4's reset-to-5V and came back with Source_Capabilities repeating
  (a fresh PD attach to a PD-silent sink, as in `silent-sink-reset`); the K2's row 5 started inside that announcement and the
  link guard (a decoded Source_Capabilities on CC, `link::pd_active`) refused it as "PD or load active", by design (a Legacy
  unit that sees PD live does not drive D+/D-). In run 2 the cut came 2.9 s into row 5 with no SCP register access logged in that
  row (5.05 V to 0.7 V, back at 5.10 V ~1.0 s later), so the row ended "source lost at 0.70 V". The three cuts fell 31.8, 31.9
  and 34.7 s after the unit's attach; the run's later Legacy units (25 s and 47 s long, other protocols) saw none. The trigger
  (an SCP-specific reaction, or a timer on the PD-silent attach) is not isolated by these recordings. Both K2 texts match what
  VBUS and CC did; the row could not pass either way (10 V never left 5.0 V). Handling (user decision 2026-11-15, k2/ct-level): a
  PD-silent Legacy unit whose source cut its output during a row's release now waits after VBUS returns before its next row:
  1 s with no frame means no announcement (run 2's cut, CC flat), a frame means 2.5 s of quiet after the last one, 10 s at most
  from the return (first frame ~0.3 s after the return, ~6.1 s announcing on this charger's PD-silent attach, plus the 2.5 s
  quiet = ~8.9 s). Host-tested (`test_legacy_row_waits_through_a_source_restart`); not yet seen on hardware.
- 2026-12-09 (970a5ed1, Deep charger test then PD Spec, 5 A 50 V cable read; PD Spec
  result and card 13 sweep graphs read back 2026-12-10 into). The full list: fixed 5/9/15 V 3 A,
  20 V 3.25 A, PPS 5-11 V 4.5 A, PPS 5-21 V 3 A, SPR AVS 9-20 V 3.25 A, revision 3.2, SCEDB PDP 65 W. Pattern `two-step-list`.
  - PD Spec score 177, 34 pass / 4 fail / 9 skip: "Claims R3.2 (Revision): 2 of R3.2's rules missed".
  - `pdo_order`: the SPR AVS APDO (PDO 7) comes after the PPS APDOs. An R3.2 rule (`docs/features/PD_SPEC_RULES.md` PDO order bit 1).
  - `pdp_pps` "needs 3.25A": the 5-21 V PPS carries 3 A at a 65 W PDP over a 5 A cable, while the same list gives 3.25 A on
    fixed 20 V and AVS and 4.5 A on the 11 V PPS. The rule (PPS per PDP bit 2) dates from R3.0 and still holds in R3.2, so it
    counts against the R3.2 claim; the "Caps R3.0" line only names the rule's first revision.
  - `pps_ps_rdy`: pattern `late-ps-rdy-small-pps-step` on the 500 mV steps, worst 31.4 ms.
  - Deep sweeps: every point Accept + PS_RDY. The PPS rows end Pass with the caution "folds back" (fold at the 10.04 V request,
    level 10.03 V, on the 5-11 V APDO; 16.06 V / 16.04 V on 5-21 V), yet both ranges reach their top (10.99 V at 11 V, 20.98 V
    at 21 V) and the stored 100 mV graphs track within -32..+8 mV, except one +96 mV point in the 10.0-10.4 V bucket of 5-21 V.
    PD Spec `pps_track` passes (worst 101 mV behind at 10.2 V). Not a fold: a short overshoot near 10 V (compare
    `pps-base-overshoot-plateau`) read before the next point; the K2's caution is a false positive (ROADMAP Current bugs).

- 2026-12-10 (1.4.2-452-341c97ef, top plug, no cable, mixed soak; a medium charger test with the
  unit order AFC, FCP, UFCS in one PD-silent attach): `output-reset-after-unanswered-scp` also follows an FCP session. Test 30: FCP
  12 V passed (12.09 V), its reset to 5 V at 933850 ms, Verify 5V, then the UFCS start at 936161 ms (11.0 s after the unit's attach,
  2.3 s after the FCP release, VBUS 5.10 V). The handshake passed (class delayed, fin 6.9 ms, as in every passing run), but the
  first UART frame 10 ms later came back byte for byte (D+/D- shorted again: the port was back in its DCP default) and VBUS fell
  from 5.10 V to 1.06 V within 52 ms, 0.18 V at 936478 ms. ~1 s later the source announced its list again (150 repeats held back,
  a fresh PD-silent attach). The runner's cut retry (`[CT] cut retry row=45 dip=1003ms`) started the UFCS handshake 3 ms after
  VBUS was back at 5 V and ~120 ms after the first frame: D+ was high before D- moved (pre=1, fall=-1) on all three attempts, so
  the six UFCS rows were skipped "request failed" (no handshake). The trigger is not isolated: five identical AFC, FCP, UFCS
  sequences in the same soak (UFCS start 10.8-11.0 s after the attach, 2.3 s after the FCP release, same handshake class)
  passed, and the same soak shows the reset with no UFCS traffic at all, ~0.3 s after the SCP 5 V row's release in two units
  (VBUS average 3.4 V over the next heartbeat, the list announced again ~1 s later). It is the only UFCS loss in that soak's 16 UFCS
  starts and in the 18 charger tests with UFCS rows of `mixsoak-long2` and `mixsoak-cable`. Handling (k2/ufcs-start): the restart wait and the cut retry wait a fresh
  attach's settle (1.5 s) after the comeback, the log says `[CT] port restart: VBUS back ...`; host-tested
  (`test_ufcs_after_a_port_restart_waits_like_a_fresh_attach`), **not verified on hardware**.

- **PD Spec Check after the P60 change** (2026-12-12, ee7aa736, 100 W cable into the K2 bottom port, Cable Off read as 5 A, 622 s): score 146 (489 on 2026-12-11 under the 27 ms limit), 42 pass / 12 fail.
  - Offers: 5/9/15 V 3 A, 20 V 3.25 A, PPS 5-11 V 4.5 A, PPS 5-21 V 3 A, SPR AVS 9-20 V 3.25 A.
  - PS_RDY on small PPS steps 30-32 ms (P61 note, 85 moves).
  - The other fails repeat the known toggles near 8 / 14 V, the early PS_RDY on slams, entry and handoff, plus AVS listed after PPS (`pdo_order`).

### Anker Prime 100W (USB-C)
- `placeholder-vid`: identity FFFF:FFFF.
- Locked PD after repeated hard resets; needed a replug.
- 2026-11-04 (5c548f7, bottom port; card 19, fp ADC8AB3D, 6 PDOs, 100 W): PD fixed 5/9/12/15/20 V all pass (5.10-19.79 V). PPS 3.3-11 V 5 A whole range passes. No SPR AVS / EPR fixed / EPR AVS is advertised (the manufacturer's manual lists only the fixed PDOs + PPS).
  - Two full runs were identical (24 pass / 10 fail / 12 skip each), plus one `--units pd` run (9/0/3).
  - Legacy rows: QC2 up to 12.1 V and QC3 up to 11.8 V pass, AFC 9 V pass, SCP detected. FCP 9 V fails "PD active: use QC port". VOOC/SVOOC "needs load", UFCS no response, VIVO 9/11 V not reached, QC3+ no response.
  - No Hard Reset and no lock-up this session. The old "locked PD after repeated hard resets" did not recur.
  - The second run read the cable e-marker (50 V/5 A), yet the source still offers no EPR.
- Also called "Anker IQ4 100W" in run notes (same card fingerprint ADC8AB3D). 2026-11-10 (48adfa1, `--units pd,pd-low`): 12 pass / 0 fail / 3 skip; PPS 3.3-11 V 3 A; **floor 3.3 V -> 3285 mV
  pass**, step walk 7140 -> 7245 mV pass; fixed 20 V read 19.77 V. A OnePlus 15 behind it took only PDO 1 that day: a
  phone-side state, not a charger quirk (see "Sink (phone) behaviour").
- 2026-11-11 (1.0.0-524-7c035f66, self-powered full run; then PC-powered
  `--units fcp,scp` and `--units scp`): FCP 5/9/12 V pass (a PD-silent attach; on 11-04
  "PD active"); SCP detected at 5 V, 10 V 2.25 A not followed and then the output cut (`output-reset-after-unanswered-scp`);
  after FCP 12 V the D+/D- reset did not release (`fc-holds-after-bus-reset`). **QC2 9 V and QC3 above 5 V failed** in the
  self-powered full run although QC2 12.1 V and QC3 11.8 V passed on 11-04: not explained yet (a charger state left by the
  vendor units, or a regression).
- 2026-11-11 late (1.0.0-594-cd569683, idle fix in, PC-powered): `--units qc2,qc3,fcp`
  13 pass / 0 fail; full run 27 pass / 4 fail / 26 skip. QC2 5/9/12 V, QC3 5→12→5 V, QC3B 5/12 V (Class A), FCP 5/9/12 V
  pass and FCP 12 V released: the QC fails above were the K2's old 0.6 V / 0.6 V D+/D- idle, not the charger. PD and PPS
  as before (5.10-19.77 V). SCP 5 V detected, 10 / 12 V skipped `PD active: use QC port`. AFC 9 V `unsupported` at
  5.13 V (it passed on 11-04, then after QC; now it runs after FCP + SCP: order or state unverified). VOOC "needs load",
  VIVO no response, UFCS no handshake, QC3+ none: as on 11-04.
- 2026-11-15 (1.0.2-45-09983f46, PD Spec Check with the PPS sweep, PC-powered):
  25 pass / 1 fail / 7 skip each; the fail is `late-ps-rdy-small-pps-step`. Accept 4.7-7.3 ms, PPS timeout Hard Reset after
  13.3 s of silence, Get_PPS_Status answered clean in 9.3-9.7 ms, detach 223 ms to vSafe0V. PD Stress on 2c76627c: 773 transitions, all clean, no source Hard Reset.

### Baseus EnerCore CJ11 70W (model E0307E)
- 2026-11-07 (65aaeaf, old legacy-first order, HID-powered, Ra spoof armed): legacy units on real handshakes:
  FCP 5/9/12.10 V pass, QC2 5/9/12.11 V pass, QC3 continuous 5/9/12/9/5 V pass, SCP detected + 4.5/5 V pass (10 V timeout),
  QC3+ no response, AFC/UFCS/VIVO no response, VOOC/SVOOC "needs load" (= no frames heard). The run then STOPPED
  "source lost" at the first PD row (step 33/35): the legacy -> PD unit boundary detached and re-attached with the Ra spoof on,
  and VBUS never came back. Unverified which part (Ra at re-attach vs the charger's detach handling) causes it; re-run on
  663b67e with Cable OFF, then with the spoof, to separate them. PD caps not captured yet.
  Re-run 2026-11-07 on 663b67e (new order: vendor modes -> PD -> QC/UFCS, Cable OFF, HID-powered):
  27 pass / 16 fail / 11 skip, completed, no "source lost". 6 PDOs: PD 5/9/12/15 V 3 A, 20 V 3.5 A (70 W), PPS 3.3-11 V
  3.3 A; all PD fixed (5.08-19.94 V) and PPS steps pass; Mi 20V/11V 6A rejected (no 0x2717). FCP 5/9/12 V, QC2 to 12.11 V,
  QC3 continuous, QC3 Class B 5/12 V pass (20 V not reached = Class A), QC2 Class B "Class A only"; SCP detected 4.5/5 V
  (10 V timeout); AFC, VIVO, UFCS no response; VOOC/SVOOC no frames. A spoofed run (`--cable builtin:1`) is refused by the
  Ra guard ("charger through a cable, not on the top plug") in this setup, so the earlier "source lost" most likely came
  from the Ra spoof presented through a cable on the old firmware (no guard decision recorded then).
  Spoofed run 2026-11-07 (a86a139, top plug directly in the charger, EPR 50V 5A identity):
  1 pass / 27 fail / 26 skip. The spoof works: the charger re-announced PPS 3.3-11 V **5 A** (3.3 A without it). Two patterns:
  - ~~`ra-disables-legacy`~~ corrected the same day: the real cause is `legacy-off-on-direct-plug` (table above). Plugged
    straight into the K2's top plug this charger hides all D+/D- protocols (any firmware, fresh charger); through a USB-C cable
    into the bottom port QC2 passes to 12.12 V. The Ra-per-unit change stays but was not the fix.
  - `reannounce-after-cable-discovery`: the run planned from the first caps (3.3 A), the post-discovery re-announce (5 A)
    made the PD rows "offers changed" and skipped the rest. Handling built (k2/ra-per-unit): a list that still offers every
    row is followed (re-plan, or remap when a row already ran). The exact trigger of the re-announce (SOP' query or Ra) is
    not provable from the logs. Both are host-tested with a scripted Baseus-like source; not yet re-run on hardware.

- **Re-validation, built-in USB-C cable** (2026-11-07, 981c831, into the bottom port, Cable off):
  36 pass / 11 fail / 16 skip, no Hard Reset. PD fixed 5-20 V (20 V 3.35 A) and both PPS ranges pass (PPS 5-11 V 5 A, PPS
  5-21 V 3.2 A, 21 V reached); QC2 5/9/12, QC3 continuous, **QC3 Class B 5/12/20/12/5 V pass (19.74 V)**; FCP 5/9/12 V
  pass; SCP detected + 5 V 4.5 A pass, 10 V and 4.5 V 5 A timeout; QC3+ 5 V only. Real negatives: UFCS (no handshake, 3
  tries, `fin=-1`), VIVO, AFC (unsupported). VOOC family "needs load" (= never clocked, see the OnePlus section).
  - `qc3-20v-without-qc2-20v` (new): the QC2 Class B 20 V level (D+ 3.3 V / D- 3.3 V) stays at 5.10 V for 13 s ("voltage
    not reached"), while the QC3 continuous ramp in the same run reaches 19.74 V. The run labels the QC2 row "Class A only
    (12 V max)", which is wrong for this charger: it is Class B, only the discrete 20 V level is missing. Handling (k2/qc2b-label): that row is now a fail, "20 V via QC3 only" (Reason::Qc3Only20V),
    whichever of the two units ran first.

### CUKTECH 10 GaN Ultra 120W (3x USB-C + 1x USB-A)
- 2026-11-11, `5a-without-emarker` (USB-C port -> the Baseus 100 W C-to-C cable (its chip answers only when a source powers it; first logged as "no e-marker") -> K2 bottom port, a K2 reboot before each attach):
  - With the spoof idle, the first Source_Capabilities has fixed 20 V 5 A, PPS 5-11 V 5 A and PPS 5-20 V 5 A (Source_Cap_Ext PDP 120 W). A Request for PDO 5 at 5 A is Accepted (`cuk-A`: 19.94 V, no load).
  - The charger does ask the cable. With the CUKTECH 6 A identity armed and NO Ra mode (`cuk-B-noRa-6a`), it sends one SOP' Discover_Identity about 190 ms after the attach. The spoof answers, and the PPS APDOs become 6 A (fixed 20 V stays 5 A).
  - So on this port an unanswered cable query still gives 5 A, and the e-marker only adds the 6 A.
  - Ra mode cannot be used through a cable whose CC wire lands on CC1 (`pd-reread --ra on`: attach_failed, the Rd goes on CC2 alone). The spoof alone is enough here.
  - See the status note in the FH22 section: the cable is the Baseus 100 W cable, chipped though silent alone, and the result is path-dependent.
Ports (operator, 2026-11-10): C1 and C2 are the 120 W ports (20 V 6 A with the Xiaomi auth), C3 is an 11 V 4.2 A port, plus one USB-A.

- Top port (C1), 2026-11-04 (cf064ec): 7 PDOs - 5/9/12/15 V 3 A, 20 V 5 A (100 W), PPS 5-11 V 5 A, PPS 5-20 V 5 A. No EPR fixed / SPR AVS / EPR AVS.
  - `--units pd`: 15 pass / 0 fail / 3 skip. Full runs: 20/22/9, identical across three runs (EPR cable and 6 A cable). PD fixed 5.20-19.94 V and both PPS ranges all pass. Legacy rows read "no handshake" (PD-only port).
  - The QC2/QC3/QC3+/VIVO 5 V rows that counted as passes in these runs were an artifact, not detection. QC 5 V passed on a single vSafe5V reading before any D+/D- handshake. The VIVO 5 V pass is most likely the K2's own request frame coming back through the DCP short (hypothesis, not proven on hardware).
  - Since the fix, a plain 5 V source passes no legacy row, so on this port every legacy unit reads "No reply".
  - No Hard Reset, no unsafe abort.
  - Source identity VID 0x2B01 with SVID 0x2717 (Xiaomi). It also answers the Cuktech SVID 0x2E87 signature.
  - Reproduced identically on merged main 5f6a9a3 (2026-11-04: 20/22/9, no Hard Reset, no QC4+/QC5 label as designed for non-Qualcomm VID).
- `xiaomi-120w-auth-implemented`: ports C1 and C2 are published as 20 V 6 A (120 W, PD 3.1).
  - The 120 W PDO is NOT advertised initially, neither with a standard EPR 50 V/5 A cable nor with the included 6 A cable. The 6 A cable has no readable e-marker (e-marker valid=False).
  - The Xiaomi Mi Turbo Charge auth handshake unlocks the extended range (SVID 0x2717 VDM sequence 0x27170201..0x2717020A, measured on the wire). After the K2 answers with the correct VDM responses, the charger re-announces Source_Capabilities including a 20 V 6 A (120 W) PPS APDO.
  - The VDM reply logic lives in `pd_sink` (SVID 0x2717 activates it).
  - **UNLOCKED on hardware 2026-11-04 (build e39af46, C1).** The auth chain is SINK-initiated (reverse-engineered from the wire):
    - After the Discover-SVIDs exchange shows 0x2717, the sink sends the 1-DO opener `0x27170101` on SOP (~200 ms paced).
    - The charger then drives the full 9-step unstructured VDM chain `0x27170201..0x2717020A`. The step-1 reply must be `0x27170102`. `0x27170106` makes the charger skip to step 06 and NOT unlock.
    - After `0x2717020A` the charger re-announces Source_Capabilities with both PPS APDOs raised to 6 A: PPS 5-11 V 6 A (66 W), PPS 5-20 V 6 A (120 W).
    - The identity ACK uses the recorded bytes (`0xFF00A041, 0x05C02717, 0x00000000, 0x0000A486`).
  - The unlocked contract is accepted end-to-end: `pd-reread`, then `pd attach 20000 6000 --confirm` gives PDO 7 (PPS 5-20 V) at 20 V 6 A, VBUS 19.94 V, hard_resets=0 (build 647a87b, 2026-11-04). At that build the `--confirm` flag did not exist. Above 5 V it is required now.
  - Earlier deadlock cause: our sink waited passively for `0x271702xx` while the charger waited for the phone-side opener.
  - Port C3 answers Not_Supported to Discover SVIDs and never initiates identity, so no 0x2717 flow runs there. The box's 11 V 4.1 A on C3, if real, is not reachable this way (unverified).
  - Known limitation: the proactive Discover-SVIDs REQ is default-on (647a87b). A scripted full run on an auth-capable charger therefore completes the chain mid-run, and the charger re-announces the 6 A caps. The row in flight then fails "offers changed" (observed: the run stopped "source lost" after the re-announce). To read the unlocked offers, use `pd-reread` + `pdos`/`pd attach` (5 V default, `--confirm` above it).
- `auth-capped-by-cable` (2026-11-04, 3-cycle validation): the auth chain runs to completion every time (RX 0x2717020A each cycle, after a hard reset too), but the re-announced PPS APDO carries 6 A only when the cable e-marker is unreadable (the included 6 A cable) - over a cable whose e-marker the charger reads as 5 A (an EPR cable identified as Xiaomi 5 A) the charger caps the APDO at 5 A, so 20 V works but the contract stays 100 W. Cable current limit, not an auth failure.
- `xiaomi-chain-killed-by-sink-request` (2026-11-06, CUKTECH 120 W C1 with its 6 A cable): a sink-initiated Request sent 35 ms after the last 0x2717 VDM (the Runner's first row on a re-attach) makes the charger drop the chain.
  - Afterwards no further 0x2717 VDM, no 0x2717020A, no Get_Source_Cap and no 6 A caps arrive for the rest of the session. The 6 A hunt rows are Rejected on the 5 A list.
  - Signature: source listed SVID 0x2717, not authed, 0x2717 VDMs younger than ~300 ms.
  - Handling (`pd::Sink::xiaomi_chain_active`): hold back every sink-initiated Request, EPR entry and Get_Source_Cap while the chain runs. Release when authed and the re-announced caps arrived (1 s at most), when the chain was quiet for 600 ms, or 2.5 s after the SVID listing. The CUKTECH pauses up to ~336 ms between two of its own steps, so 300 ms was too short.
  - Answers to the source's own messages (re-announced caps) are never held.
  - Verified 2026-11-06 (f1b0944): with the guard, `Mi 11V 6A` (11.00 V) and `Mi 20V 6A` (19.95 V) both pass on the PPS APDOs.
- USB-A port, 2026-11-06 (76d7e3d, card #8): the user confirms it is this CUKTECH 120W charger, so the
  charger has a USB-A port (port layout now under the heading). USB-A to C
  cable into the K2's bottom port, HID unplugged (the K2 runs on this port, bus-powered). Real handshakes: QC2 5/9.10/12.13 V,
  QC3 5/8.9/11.7/9.1/5 V (continuous mode), FCP 5/9.10 V (12 V no response), SCP detected + 4.6/5 V (10 V timeout); AFC,
  VIVO no response; QC3+ no response; VOOC/SVOOC need load. Patterns:
  - `usb-a-no-load-auto-off`: with nothing drawing current (K2 powered over HID) the port switches VBUS off every ~6.5 s
    (about 3-4 s at 5.12 V, then ~3.95 V) and re-probes; with the K2 itself as the load (bus-powered) it stays on.
    2026-11-11 (1.0.0-524): this cycling kept the inline latch set, so the charger test refused "load attached" at
    0 mA. Handling (dee4041c, `pd::Link`, host-tested, hardware check pending): a cut (VBUS below 4.75 V within 3 s of
    being at or above it) is neither proof nor evidence of a sink behind the K2. The inline quiet window pauses through
    the cut (and through a short detach) instead of restarting at re-attach, a far-Rd CC level counts only while VBUS is
    up (the VBUS-fed Rp sweeps the sink band as it collapses), and clearing waits 2 s after any pause. Current drawn and
    sink Requests still latch through the cuts. `tools/ct_start.py` polls VBUS after its PD rescan instead of refusing
    on one sample taken inside a cut (76fbc6b5).
  - `floating-cc2-reads-sink-band` (not a charger quirk, a K2 reading; 2026-11-15): behind
    this port's A-to-C cable with the top port empty, the K2's CC2 reads about 1.76 V (1.761-1.762 V, steady) while CC1
    carries the Rp at 3.305 V, so the far-Rd rule saw a sink and latched `far rd`; in a cut CC1 falls to 6 mV and CC2
    follows the collapsing VBUS (2.06-2.46 V at 2.0-2.4 V VBUS, 3.307 V at 5.1 V), and the latch held through ~7 s
    cycles. Handling: since the latch policy of 2026-11-15 a Rd level never latches (only a load or a sink Request),
    so the charger test runs here without a waiver.
  - ~~`ufcs-cuts-a-port-power`~~ **WITHDRAWN 2026-11-07**: recorded under the doubled USART2 baud. Re-run on 32a279f
    (HID-powered): UFCS 5/9/11/5 V pass on this port, one mode 5.00-11.00 V
    0.30-3.00 A (33 W), handshake answered after the D- release (`fin=9132 us`), no VBUS cut during the UFCS rows.
  - `usb-a-cuts-on-low-dpdm` (2026-11-07, 32a279f, HID-powered; same with the OnePlus A-to-C cable and a plain USB3 A-to-C
    cable, so the port, not the cable): when D+/D- sit near 0 V for about a
    second or more (SCP detect-only 5 V row, SCP 5 V 4.5 A, VOOC listen, one VIVO row) the port sags VBUS to ~2.0-2.5 V and
    comes back by itself in ~4 s. Brief lows (FCP, AFC, QC2/QC3 handshakes, SCP 4.5 V 5 A, UFCS) do not trigger it. Through
    an A-to-C cable the CC Rp is fed from VBUS, so each sag is also a CC detach/attach (a new attach session). The VOOC sag
    stopped the full runs ("source lost") because the new session arrived after the row had finished. Runner fix a76a207
    (adopt the tail session for 5 s after a legacy recovery); **verified** 2026-11-07 (981c831, plain cable): the full run completed (18/13/16, done) through six sags (SCP 5 V, SCP 4.5 V,
    VOOC, SVOOC, SVOOC65, VIVO 11 V). AFC 9 V read "unsupported" in that run, right after the SCP sags; alone
    (`--units afc` twice, 114979e, `cuktech-usba-afc{1,2}.log`) AFC 9 V and 12 V pass both times (12 V newly, via the
    f4920bc retarget). So the full-run miss is the port still settling after a sag. Open: a longer settle before the next
    unit after a sag recovery. With HID power and no load the port did NOT auto-off in these runs
    (`usb-a-no-load-auto-off` not reproduced: VBUS held 5.12 V for 10+ s before each start).
  - Re-validation results on 32a279f (units run without the sag rows): QC2 5/9/12 V, QC3 continuous, QC3B 5/12 V pass
    (20 V "Class A only"); FCP 5/9 V pass, 12 V refused (write 0x2C REFUSED); AFC 9 V pass, 12 V unsupported; SCP 4.5 V 5 A
    pass; QC3+ 5 V pass, 9 V no response; VIVO no response (real negative).
  - `no-afc-fcp-after-qc3` (2026-11-11, v1.0-390 and v1.0-410): after a QC3 session
    this port answers no AFC and no FCP until its output cycles. `--units afc,fcp` first: AFC 9 V / 12 V pass, FCP 5 V /
    9 V pass. `--units qc2,qc3,qc3+,afc,fcp` (QC3 first): QC2 and QC3 pass, then AFC 9 V "unsupported at 5.12 V" (12 V
    skipped) and FCP 5 V "unsupported" or "source lost at 2.47 V" (one each on the two builds). The default unit order runs
    AFC / FCP before QC3 and avoids it; a custom order with QC3 first gets "no response" rows that are the charger's, not a
    finding. See the pattern table.
  - The K2's own ~95 mA through the shunt read as "Load attached" / "PD or load active" when bus-powered; fixed (8ed1cae,
    0ec2477: a 150 mA self-supply allowance without a USB host).
- **UFCS on C1, 60 W** (2026-11-07, branch k2/ufcs-hs-early on b18f861, K2 top plug directly in C1, Cable off): the earlier "no handshake" on this port was our bug, not the charger. Patterns:
  - `ufcs-answer-inside-tdet4` (new): the source ends its D+/D- short and pulls D+ high 6.0 ms into the 4th handshake
    signal (D- still low; `fin=6006 us`, three runs), i.e. at tDet4's minimum. The old check demanded D+ low at the end of
    that 8 ms and failed it every time (`run1..3`, `fin=0 ok=0`). A sink may start the D+ high watch at the 4th
    signal's start, so the handshake now watches from there (D- held low keeps a plain DCP short low, no false pass) and
    releases D- only if nothing answered inside it (the Baseus FH22 answers ~1 ms after that release). Up to 3 tries.
  - Output_Capabilities: mode 1 5.00-11.00 V 0.50-3.00 A, mode 2 5.00-20.00 V 0.50-3.00 A. The 5-11 V 5 A mode some
    lists show for CUKTECH chargers is not offered here (no cable info; this run had no cable at all).
  - **Hardware pass, one session** (two runs): 5 V 5.005, 9 V 8.999, 11 V 10.995, 5 V 5.005,
    12 V 11.991, **20 V 3 A 19.941 V**. The 20 V Request on the wire `AA 34 09 02 08 20 00 00 00 07 D0 01 2C` (mode 2,
    20.00 V, 3.00 A) got ACK, Accept, Power_Ready: a 60 W UFCS contract. No load, so the 3 A is a contract, not a draw.
- USB-A port SCP limits (2026-11-15, the Medium run on the retry build; the same block in
  `medium2-stream` and in the 2026-11-11 `stream2`): the SCP session reads registers 0x90..0x97 = 99 99 B7 CA 5E 99 14 32,
  decoded (inferred) 5.5 to 10 V and 0.3 to 2.5 A. The first runner of the retry build replanned the unit on that block and
  skipped 4.5 V (under the decoded minimum) and 5 V 4.5 A (over the decoded maximum) as `no offer`, with or without a port-cut retry
  of the first row (`stream2` shows the same two skips after an unretried pass); when the first SCP row failed instead, nothing was
  replanned and the fixed rows ran, and the 5 V 4.5 A row "passed" in `medium2-stream` with its current lowered to the reported 2.5 A
  by `Engine::patch_scp_current` (registers 0xB2/0xB3 = 09 C4). The port takes a 5 V target below its decoded minimum of 5.5 V, so
  the decoded minimum is no floor this port enforces, and the replan no longer reads it: the SCP rows follow only the reported maximum
  voltage and current, and the 4.5 V and 5 V rows ask min(row current, reported max) and run (host-pinned,
  `tests/test_charger_test.cpp`, retried first row). The port never answers a 10 V target (timeout / unsupported), the top level it
  reports (open). Row labels (2026-11-16, `medium2-stream` on 6429a696 against `medium5-stream` on a19874f0): the limit registers are
  identical in both runs, and every low-voltage row wrote Iset high byte 0xB2 = 0x09 (2500 mA = 0x09C4; 4500 mA would be 0x11) in both:
  the 5 V 4.5 A row that passed in `medium2-stream` (request 4500 mA in the log) already went out at 2.5 A, because the engine lowers
  every SCP current to the reported maximum, and the 4.5 V row of that run never reached its write (lost to a cut, "source lost").
  The old "4.5V 5A" / "5V 4.5A" names were the fixed plan's labels; the replanned rows now name the 2.5 A that is asked (nothing was
  lost; host-pinned in `tests/test_fc_engine.cpp`, CUKTECH register values).
- **Re-validation, C1 full run** (2026-11-07, 32a279f, top plug direct, Cable off):
  23 pass / 16 fail / 24 skip, no Hard Reset, no reboot. PD fixed 5-20 V 3 A and both PPS ranges pass (5.20-19.93 V, 3 A
  without a cable: no Ra at the attach, as `cable-look-at-attach`); **UFCS 5/9/11/5/12/20 V all pass in the full sequence**; VIVO "no
  response" on every row now with the right baud (so a real negative); QC2/QC3/QC3+/QC3B "no handshake" and FCP/SCP/AFC
  unsupported (C1 is PD + UFCS only on D+/D-); VOOC family needs load; Mi 6 A rows skipped (3 A cable).
- Identity on C1, 2026-11-07 (32a279f, `pd-reread --mask 6`, top plug direct): VID 0x2B01, PID 0, bcdDevice 0xA819, ID header
  0x05C02B01 (DFP power brick, modal operation, USB-C receptacle), SVID 0x2717 and the 9-step Mi chain. Same VID and bcdDevice
  as the Xiaomi 20K bank (`shared-pd-firmware-0xa819`, see that section).
- Spoofed identities on C1, 2026-11-07 (2c70fa6, K2 top plug directly in C1, fresh mains power per run, `--units pd`): the built-in CUKTECH 6A identity (now Xiaomi 6A) unlocks PPS 5-11 V and 5-20 V at 6 A and both Mi rows pass
  (11.00 V and 19.94 V at 6 A) with no real cable. The Kowsi X1 "Mi 6A" clone (VID 0x2717, sniffed identity only) gets
  PPS 5 A and the Mi rows read "not unlocked"; the charger also sends that cable identity Xiaomi-specific SOP' requests the
  clone does not answer. Rule: when a built-in identity and a sniffed clone cover the same vendor, the built-in is listed
  first / used by default. The Kowsi "Nubia 6A" clone (VID 0x2E87, the CUKTECH family SVID) also gets PPS 5 A only, Mi rows
  "not unlocked", and the charger sends it no vendor cable requests at all: the family VID alone does
  not unlock 6 A. Display bug seen in these runs: the Mi rows said "(3 A cable)" although the spoofed identity is a 5 A cable;
  fixed (host-tested, not yet re-run on hardware): a spoofed identity's own cable VDO limits are the cable limit used, and the rows now read
  "not unlocked (vendor not accepted)" (detail 158).
- C1 re-confirmed 2026-11-10 (top plug, no real cable):
  - 72c2e28, `--units pd,pd-low --cable builtin:cuktech-6a`: 21 pass / 0 fail / 3 skip, 7 PDOs, both PPS APDOs at 6 A,
    **Mi 11V 6A pass (11.00 V), Mi 20V 6A pass (19.95 V)**: the 6 A unlock works through the spoof alone.
  - Without the spoof (c700284 / 14f9d24): PD 17-19 pass, Mi 6A rows skip "not unlocked (3 A cable)" (correct here).
  - Accuracy (card 55, be71f10): PPS 5-11 V +10/+20/+8/-12 mV, PPS 5-20 V +6/+3/-9/-49 mV; fixed 20 V 19.93 V. PPS
    20 mV step walk passes (8000 -> 8109, 12500 -> 12590 mV). Both APDOs start at 5 V, so there is no low-edge (3.3 V) row.
- C3/C4 are 30 W ports per the manufacturer's manual (5/9 V 3 A, 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A, PPS) - not tested yet.
- Port C3, 2026-11-04 (cf064ec): 5 PDOs - 5/9 V 3 A, 12 V 2.5 A, 15 V 2 A, PPS 5-11 V 3 A (no 20 V fixed). The "11 V mode" is the PPS 5-11 V APDO: `--units pd` 9/0/3 with the 11 V row passing (8/11/11->8/8->6.5/6.5->5 V all pass). Full run 25/13/7: PD fixed 5.12-15.16 V all pass; legacy better than C1 here (FCP 5/9 V, SCP 5 detected/4.5/5, QC2 5/9/12 V, QC3 all pass); fails are capability rows (FCP 12, SCP 10 timeout, AFC, VOOC/SVOOC need load, VIVO 9/11 V). No Hard Reset, no unsafe. Note: during the UFCS rows VBUS sagged to ~2.4 V (no reset, recovered).
  Re-run 2026-11-06 (65aaeaf, HID-powered, honest legacy rows): 23 pass / 16 fail / 7 skip. PD 5/9 V 3 A,
  12 V 2.5 A, 15 V 2 A all pass (5.12-15.16 V); PPS 5-11 V 3 A all steps pass; Mi 11 V 6 A rejected (no 0x2717 on C3);
  QC2 5/9/12.13 V and QC3 continuous all pass on real handshakes; FCP 5/9 V pass, 12 V no response; SCP detected, 4.5/5 V
  pass, 10 V timeout; QC3+, AFC, UFCS, VIVO no response; VOOC/SVOOC need load. No UFCS power cut on this C port (only "no
  response"), unlike the USB-A port.
- **Re-validation, C3 full run** (2026-11-07, 32a279f, top plug direct, Cable off):
  30 pass / 11 fail / 14 skip, no Hard Reset. PD 5/9 V 3 A, 12 V 2.5 A, 15 V 2 A and PPS 5-11 V 3 A all pass; QC2 5/9/12 V,
  QC3 continuous, QC3B 5/12 V pass (20 V: "Class A only"); FCP 5/9 V, SCP detected + 4.5 V 5 A + 5 V 4.5 A pass (unchanged
  fails: FCP 12 V no response, SCP 10 V timeout); QC3+ 5 V pass, 9 V no response; AFC unsupported; VIVO "no response" on
  every row (real negative now). **UFCS works on C3**: one mode 5.00-11.00 V 0.30-3.00 A (33 W, not the 44 W some lists
  give this port), 5/9/11/5 V pass, 12 V unsupported. The C3 answers the handshake **after** the D- release (`fin=8804 us`,
  like the Baseus FH22), C1 inside tDet4: two answer timings on one charger, both handled by 4a95bbf. The earlier "UFCS no
  response" and the ~2.4 V VBUS sag during the UFCS rows did not recur.
- `cable-look-at-attach`, first seen (2026-11-05, K2 top captive plug, receiver fixed): Source_Caps stop at 20 V 3 A (PDO1-5 fixed 5/9/12/15/20 V 3 A, PPS 5-11 V and 5-20 V 3 A, both power-limited) while its SCEDB PDP is 120 W; the K2 answers with a Request 1.8 ms after the caps. A fresh Rd attach with the spoof armed and ENSOP1 on produced **no SOP' Discover Identity** (the charger needs Ra at attach to query a cable, and the plug shows none). This is a real negative, unlike the blind 2026-11-04 sweep below.
- `cable-look-at-attach` (2026-11-09, C1, builtin "CUKTECH 6A" identity 0x2B01:0x4051, passive or HID-powered, no load): Ra raised BEFORE the Rd (the HID path's order): SOP' Discover Identity request 213 ms after the K2's
  Active CC detect, ACK within 0.6 ms, Source_Capabilities 8 ms later with PPS 6 A / 120 W. Ra raised AFTER the Rd (160 ms
  later, 290 ms before VBUS-on): no SOP' request, 3 A caps. Also no look for an Ra 12 s into a live contract or after a
  Soft_Reset re-announce. Timing: Rd to VBUS-on about 450 ms; Rd removed: VBUS falls about 350 ms later, 0 V by 650 ms. So a
  self-powered K2 (PLUS boot) cannot get the 6 A caps from its first boot: its own boot follows the charger's VBUS (the
  planned re-attach below gives it a second attach). Before this, a self-powered
  arming was refused outright by the K2's own self-hold contract (`[EMKRA] refused: contract`, footer "Ra mode refused;
  tool busy"); the self-hold no longer counts as a contract. Not tested: Data_Reset, and a charger that reads the cable only
  before an EPR entry.
  **Look after a Hard Reset: none.** The charger's own Hard Reset (VBUS cut, caps again) is not an attach: the Rp stays on CC,
  the sink's Rd stays, and no SOP' look follows. Only a real Rd edge (the sink's Rd gone, Rp seen alone, Rd
  back) is a new attach, and the charger samples the Ra at that edge, so the Ra must be on CC1 BEFORE the Rd comes back.
  **Planned re-attach (lab recipe, `pd-reread --rd-glitch MS`):** arm the spoof and the Ra, drop the Rd
  for 30 ms, put it back. The charger cuts VBUS; the self-powered K2 dies in the dark (VBUS below 4 V for about 165 ms). The
  comeback boot keeps the Rd from instruction one and raises PC13; the FUSB302, the Ra and the spoof are initialised by about
  49 ms; the charger's cable look comes at about 136 ms of the new uptime; the caps become PPS 5 A, and after the 0x2717 auth
  chain PPS 6 A. In the charger test this is the first thing a qualifying START does (before any row), announced on the
  confirmation footer ("Press again. K2 blinks once"); a K2 with a host on the other port survives the gap and the run
  continues. The marker is written to the volume and read back before the Rd drops; if it cannot be, there is no blink.
  Stale marker: the K2 cannot tell a Hard Reset comeback from a fresh plug-in with a dead charger or a bare unplug. The
  comeback judges itself (500 ms with no Rp on any line, or 1500 ms with no capabilities: Rd, Ra, spoof and marker released),
  so one boot at most carries a stale marker. Open: a `.noinit` canary or a "run in progress" flag could tell the two apart.
  **Hold-up is infeasible** (measured floor with the K2 running): full 0.58 W, panel off 0.38 W,
  HCLK/512 0.076 W, HICK/512 0.053 W, all clocks low plus the FUSB302 at POWER=0x01 and the INA226 off 0.038 W; the VBUS dark
  is about 165 ms below 4 V, which no hold-up capacitance that fits could bridge at those draws (inferred). So the comeback
  boot, not a hold-up, is the route.
  **Apple-like PD 2.0 charger, self-powered, mid-run death** (2026-11-09): the run died at step
  16/49 (VBUS lost) and the K2 stayed dead, because nothing recorded that it should come back. Cause not proven: the K2 takes
  no VBUS action at that boundary (the legacy to PD hand-over keeps the Rd; `unit_hold(false)` is a detach plus Soft_Reset with
  the Rd kept), so the loss is the source's reaction (silent-sink reset after a long PD-silent legacy period, or the
  Soft_Reset). Mitigation shipped: the charger test keeps the run's identity in the marker for the whole run
  (`rdcomeback::set_run_cable`), so a mid-run VBUS loss comes back pinned with the journal resuming; no planned reboot for
  that charger (no 0x2717 list). To find the cause: a Black Box trigger-frozen capture across the boundary
  (`pd_trace.py captures`).
  Mid-contract looks tried with a pinned Rd (HID-kept-alive, self-powered stand-in, 2026-11-09): a VCONN role round trip (`k2_remote debug vconn roundtrip`: the K2 takes the VCONN role without driving it, then hands it back; the charger Accepts both swaps and drives VCONN onto the Ra, CC1 323 mV -> 3.29 V) draws no SOP' look, nor does a Soft_Reset afterwards; Data_Reset (`debug vconn data-reset`) is answered Not_Supported. This charger reads the cable at its attach only; the 6 A rows need the Ra on CC1 at a real attach: a K2 powered from the left port, or the planned re-attach below.
- `vconn-swap-accept-then-vbus-drop` (2026-11-05, same setup): sink VCONN_Swap -> **Accept** 6.1 ms later.
  - The K2 then put VCONN on the non-active net (`SWITCHES0=0x25 PDWN1 MEAS_CC1 VCONN_CC2`, PC13 on, net read 3292 mV, the ADC ceiling).
  - Within ~3 ms the charger's CC dropped (BC_LVL 1) and PS_RDY retries failed. VBUS fell to 0 in ~320 ms with **no Hard Reset message**. A re-attach recovered.
  - Signature: Accept to VCONN_Swap, then a CC fault as soon as the sink drives its own VCONN onto the net where the charger still shows Rp.
  - Handling: `vconn_sync` allows VCONN only when the other net reads above 2000 mV (an open-Rp-like line). That is exactly the state that collapsed this charger. So the VCONN_Swap route stays a debug-only action, and nobody should use it on this charger family outside a test.

### Power strip with 65W GaN charger CCGAN65-1ACE (2C2A; USB2 A port: 5/9/12 V 3 A, 20 V 3 A)
- USB-C, **PD Spec Check full run** (2026-12-12, 1.4.2-573-ee7aa736, the Baseus 65 W power strip (assumed this unit) -> real
  EPR e-marked cable -> K2 bottom port, `--cable off`, no load, 248 s): score 18, 35 pass /
  4 fail. Offers: 5/9/12/15 V 3 A, 20 V 3.25 A, PPS 3.3-11 V 5 A, PD 3.0 header. PPS PS_RDY 20.7 ms on every step size; PPS timeout
  13.4 s; Hard Reset clean. Fails:
  - After a detach the source takes 2.2 s to come back (`reattach` 2203 ms, limit 750 ms; one try).
  - `pps_step` 58 mV on a 20 mV step down to 10.1 V (2 of 494).
  - `pdp_fixed` / `pdp_pps`: the caps power rules flag 12 V and 9 V as out of spec for a 65 W PDP; the "?A over cable" part of
    the headline is the known Cable Off 3 A assumption (ROADMAP "Current bugs"), not the charger.
- USB2 (A), 2026-11-07 (92d8b60, C-to-C cable + C-female-to-A-male adapter into the bottom port; D+/D- pass through it,
  orientation as first plugged): 11 pass / 16 fail / 20 skip. **QC2 Class B
  20 V pass (20.13 V)** (also in a `--units qc2` run, 5/9/12/20 V all pass); QC3 continuous 5/9/12/9/5 V pass; FCP 5/9 V
  pass, 12 V unsupported; QC3+ 5 V only; SCP, AFC, UFCS, VIVO real negatives; VOOC family never clocked.
  - `qc-redetect-after-reset` (as AFC 12 V on the Baseus 140W): QC2 12 V failed "no handshake" when it
    started 0.7 s after the 9 V row's reset (it passed in the qc2-only run), and QC3 Class B 5 V failed when it started 0.5 s
    after the QC3 unit's last reset, right after QC3 passed. Handling (host-tested, not yet re-run on hardware): one HVDCP
    handshake per unit. QC2 5 V opens the session; 9 V, 12 V and the Class B 20 V row are retargets in it (Class B selected
    alone opens its own). The QC3 Class B ramp continues the QC3 session (the engine takes 20 V in a QC3 session). A failed
    level skips the later levels of the same algorithm; a Class B row after it still runs (fresh session) and keeps its
    "Class A only" / handshake-failure labels. Since 94d35faf the engine's 500 ms re-detection hold covers every legacy
    protocol (AFC, VOOC / SVOOC, UFCS and vivo returned before it and opened inside the previous reset's window); since
    78416967 the FCP 9 V and 12 V rows are retargets in the 5 V row's session, as the AFC 12 V row already was.

### TOPADRE GaN 65W RCE-6507ACXL (C1 cable + C2 + A; A: 5/9 V 3 A, 12 V 2.5 A)
- USB-A, 2026-11-07 (92d8b60, C-to-C cable + C-female-to-A-male adapter into the bottom port): 19 pass / 9 fail / 19 skip. QC2 5/9/12 V, QC3 continuous, QC3 Class B 5/12 V,
  FCP 5/9/12 V, AFC 9/12 V pass; SCP detected + 4.5 V 5 A + 5 V 4.5 A pass, 10 V timeout; QC3+ 5 V only. Class B 20 V
  "Class A only" on both QC2 and QC3 (matches the label, 12 V max). UFCS, VIVO real negatives; VOOC family never clocked.
- USB-A deep runs, 2026-11-16: after the SCP unit's own port cut (`usb-a-cuts-on-low-dpdm`) the AFC 9 V row read unsupported and the 12 V row was skipped. Not a restart of the charger: with D+ at 0.6 V the port holds its BC1.2 short closed for 1.25 s and ignores a ping sent inside it (`afc-dcp-short-open`, fixed in the AFC settle, hardware check pending). The first SCP register answer after a comeback came 4.2 s late in one run; whether that is a restart or SCP's own handshake and retries is not known.

- USB-C1 (own cable), 2026-11-07 (92d8b60, bottom port):
  32 pass / 11 fail / 14 skip. PD 5/9/12/15 V 3 A pass, PPS 3.3-11 V 5 A steps pass incl. 3.3 V; FCP 5/9/12, AFC 9/12, QC2
  5/9/12, QC3 continuous, QC3B 5/12 V pass (20 V "Class A only"); SCP detected, 10 V timeout, then "PD active" (the source
  started PD during the SCP unit); VIVO real negative. **UFCS not on the label but works: 5/9/11/5/12/20 V all pass**,
  three modes 3.4-5.5 V, 5.5-11 V, 11-21 V, all 1-3 A (63 W); handshake answered 7.8 ms into the 4th signal (inside tDet4).
  - `burst-mode-ripple-at-20v`: the PD 20 V 3.35 A row times out although the contract is fine (Accept, PS_RDY): with
    no load VBUS swings 18.39-20.70 V at 20 Hz (mean 19.80 V, sigma 0.70 V, 22 % of samples outside the +-5 % band;
    a 20 V hold capture), so the row never holds in band for 500 ms. Light-load burst mode. Handling: a PD fixed row
    above 5 V (SPR and EPR) is judged on a running mean of VBUS with a 250 ms time constant (`VbusMean`, `kBandTauMs`), recorded as the
    row's measured value; one sample beyond 15 % of the level fails at once, and OverCap / CableLimit still read the raw sample.
  - The Mi 11 V 6 A hunt got a source Hard Reset (`hard-reset-on-6a-over-offer`) and the list came back without the PPS
    APDO (5 fixed PDOs), so PPS 11 V 3 A read "offers changed"; the hunt-Reject list adoption (a92f0af) covers a Reject, not
    a Hard Reset.

### ASUS AD2166020 30W (1C; PD 5/9 V 3 A, 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A, PPS 3.3-11 V 3 A)
- 2026-11-07 (f88efcb, own cable into the bottom port): 11 pass / 16 fail / 30 skip,
  no Hard Reset. PD fixed 5-20 V all pass (5.12-20.03 V); PPS 3.3-11 V 3 A all steps pass incl. the 3.3 V edge and the
  11 V 3 A full-current row. PD-only charger: QC2/QC3/QC3+/UFCS no handshake, FCP/SCP/AFC unsupported, VIVO no response,
  VOOC family never clocked. The QC2 Class B row now reads "no handshake" (not "Class A only"), as the 40ea773 label fix
  intends.
- 2026-11-11 (top plug): Source_Caps_Ext PDP 30 W, best offer 33 W (PPS 11 V 3 A):
  not `cable-limited-offer` (the claim is under best + 10 W), so a START with a 5 A identity plans no blink. No SVIDs.

### NOVOO RG100 100W (1C; PD 5/9/15/20 V 3 A, PPS 5-21 V 3 A; with a 5 A cable identity 20 V 5 A, PPS 5-21 V 5 A)
- 2026-11-11 (top plug direct): Source_Caps_Ext PDP 100 W; no cable identity:
  5/9/15/20 V 3 A and PPS 5-21 V 3 A (60 W fixed, 63 W PPS); with the generic 5 A spoof (Ra on at the attach): 20 V 5 A and
  PPS 5-21 V 5 A (100 W / 105 W). It reads the cable only at its attach. No SVIDs in Discover Identity. VID 0x2FE6 in
  Source_Capabilities_Extended and 0x2F16 in Discover Identity (labels, never behaviour).
- Pattern `direct-plug-one-line-wake`: on the top plug the scan picked CC1 and the charger stayed dark for 7.5 s
  (`attach_failed=1`); Rd on CC2 (`--line 2`, or the + key held) gave caps 210 ms after the Rd. Handling is the line
  fallback (Rd moves CC1 -> CC2 after 1.5 s), no key held.
- Pattern `cable-limited-offer`: 100 W claim over a 63 W offer with nothing above 3 A, so a self-powered START with a 5 A
  identity plans the blink although the charger lists no SVID 0x2717 (the old rule needed it, so the NOVOO was tested at 3 A).
- Host-tested only (2026-11-11 build `k2/cable-limited`); hardware check pending: plain boot on HID power, charger-test START
  with no key held (footer "CC1 picked. Waking charger", then "Now on CC2. Waking charger", then a contract); self-powered PLUS
  boot with the generic 5 A identity (one blink, then 20 V 5 A rows).

### NOVOO GaN 100W 2C1A (2x USB-C + 1x USB-A)
- **Port C2 cycled every 14.4 s and cut the A port each time** (2026-12-16, 1.4.2-1040-9b93eb65, the K2 top plug direct into
  C2, a phone charging on the A port). Pattern `vbus-cut-rp-stays`. With the phone on A the port ran plain 5 V: Rp at the
  1.5 A level (CC1 ~920 mV under our Rd), the Apple 2.4 A levels on D+/D-, no PD frame. About 8.1 s after VBUS came up the
  charger raised its Rp to the 3 A level and dropped VBUS to 0 V, which then crept to a 2.34 V plateau. The K2 sent nothing
  (no TX in the trace) and kept its Rd on CC1. One loop:
  - 1 s after the cut the VBUS-low detach fired with the Rp still on CC1 (1661 mV); the unattached scan put Rd on both lines
    for ~520 ms, then re-attached on CC1 with VBUS dark (2.34 V is under 3 V).
  - On that dark attach the direct-plug line fallback moved the Rd CC1 -> CC2 at 1.5 s and back at 3.0 s.
  - The charger read the move as the sink leaving: VBUS went to 0 V, and 1.82 s after a single Rd sat on the line again the
    port was back at plain 5 V, with the A port restarting too. 8.1 s later it cut again.
- With the Rd held on CC1 (`pd-reread` with the line pinned) the port stayed at 2.34 V and the phone on A charged steadily.
  Once the charger restarted the port by itself (about 3 s after a pinned re-read, no K2 register write in between), so
  the charger can restart on its own: a fix stops the K2's share of the cycle, not every restart.
- Handling since `k2/shared-port` (host-tested, not verified on hardware): the cut marks the line, the re-attach holds it,
  no line trial; the Link page reads `VBUS cut`.

### Chicony W20-045N1B 45W (Steam Deck LCD charger, built-in cable; PD 5/9/15 V 3 A, 20 V 2.25 A)
- 2026-11-07 (f88efcb, built-in cable into the bottom port): 4 pass / 16 fail / 30
  skip. PD fixed 5/9/15 V 3 A and 20 V 2.25 A all pass (5.00-20.13 V); no PPS, no 12 V. Every D+/D- protocol is a real
  negative (QC no handshake, FCP/SCP/AFC unsupported, VIVO no response, VOOC never clocked).
  - `dcp-pullup-false-ufcs-handshake` (new): UFCS read "no response" instead of "no handshake". D+ rose 0.64 ms after our
    D- release (`fin=8641 us`, which passes the handshake) although the charger has no UFCS, and every frame we sent came
    back through its D+/D- short (`AA 20 08 00 63` = our own Ping, receiver address 001 = source); the engine ACKed its own
    echoes. Verdict right by luck. Fixed in 70cca1d (frames not addressed to the sink are ignored, an echo-only session is
    "no handshake"); **verified** 2026-11-08 on 6fce997: the handshake still
    passes falsely (`fin=10081 us`), the log then reads `echo: own frames only, D+/D- shorted (no UFCS)` and the row is
    "no handshake". The 6 A hunt row is gone (no 0x2717).

### GaN3 65W Adapter A2412-65CC (2C; PD 5/9/12/15 V 3 A, 20 V 3.25 A, PPS 5-20 V 3 A)
- 2026-11-08 (b14139c, C-to-C e-marked cable into the bottom port; also tried on the top plug directly):
  - `--units pd`: 11 pass / 0 fail / 3 skip. PD fixed 5-20 V pass (20 V 3.25 A with the
    5 A cable, 19.86 V), PPS 5-21 V 3 A steps pass incl. 21 V. The 6 A hunt rows are gone from the card (no SVID 0x2717:
    the 2026-11-07 hunt rule, verified).
  - `pd-stays-in-silent-attach` (new): the full run ends "unsafe (5V release failed)" before any row, three times, cable
    and direct: in the PD-silent attach of the first legacy unit the source keeps sending Source_Capabilities (48 repeats),
    then ~0.4 s into the legacy 5 V check a "Rescan requested: Cycling CC lines" drops Rd and VBUS, and the check calls the
    self-inflicted drop unsafe. Fixed in 36d1617 / 8be051b (a revival sag in the
    first silent Baseline waits; unplug acknowledges Unsafe), but the full run still ends unsafe on 6fce997
    (Black Box t 478157-491705): ~1.2 s into the legacy 5 V check VBUS sags to 4.1 V, the K2 sees
    "Detach: VBUS low" and VBUS stays at 0 V. `silent-sink-output-off` (new): the GaN3 switches its output OFF when the
    sink stays silent on PD (no D+/D- fallback), it does not come back until a PD attach. Wanted handling: end the legacy
    units with an honest reason ("PD only: output off on a silent sink"), re-attach PD and run the Pd unit; never Unsafe.
    **Verified** 2026-11-08 on 15b7bfd (a04a702): full run **done**, 11 pass /
    0 fail / 44 skip; PD 5-20 V and PPS 5-21 V all pass; every D+/D- unit "PD only (output off)"; never Unsafe.
    Done (host-tested, not yet on hardware): in a Legacy attach, VBUS under 1 V past the first Baseline's adopt window
    (kRecoverMs from its start) before any legacy row has a Pass/Fail verdict is the charger's answer. Every legacy unit of
    the run is skipped as `Reason::PdOnly` ("PD only (output off)"; no second silent attach), the sink detaches and the
    next unit is the normal PD attach, so the run ends Done. A legacy source that loses VBUS after a row (the USB-A sag
    tail, `usb-a-cuts-on-low-dpdm`) or sags without going dark (stuck at 3 V) keeps the old recover / Lost / Unsafe path (since the
    REMAX 10K fix a level that stays under vSafe5V clears Unsafe as Stopped after one second, see that charger's section).

- Re-check on b14139c (2026-11-08): 30 pass / 10 fail / 15 skip. **PD 20 V
  3.35 A now passes (19.80 V)** (the 250 ms band mean, e5ac2b7) and **PPS 11 V 3 A passes** (no 6 A over-ask, so no Hard
  Reset; the hunt rows are gone, no 0x2717). New: UFCS 11 V "voltage not reached": the source's Accept was read 65 ms late,
  4 retries in one buffer, then Soft_Reset (`ufcs-accept-missed-on-loop-stall`, `gan3-rec4` t 348761-349431). The K2's main
  loop stalled after the Request (a blocking LCD redraw is the likely cause; nothing polled UFCS during it). Fixed:
  0a7af11 serves UFCS from the LCD DMA-wait idle hook and ACKs identical retries once; 1cbe4c9 re-opens the exchange after
  a source Soft_Reset in any live phase. **Verified** on 24119bc and 6fce997 (one run each): full runs 31 pass, UFCS 5/9/11/5/12/20 V all pass, PD 20 V and PPS 11 V 3 A pass.

### Lenovo 65W ADLX65YGSST3B (PN SA10R17017, built-in cable; label: 5/9/15 V 3 A, 20 V 3.25 A)
- 2026-11-08 (15b7bfd, built-in cable into the bottom port): 16 pass / 16 fail / 30 skip.
  PD 5/9/15 V 3 A, 20 V 3.25 A pass (no 12 V, as labelled); **PPS 5-11 V 3 A and 5-21 V 3 A, not on the label**, all steps
  pass incl. 21 V. PD-only on D+/D- (QC/UFCS no handshake, FCP/SCP/AFC unsupported, VIVO no response).
  - `source-asks-sink-svids` (new): the brick sends its own Discover SVIDs REQUEST to the sink (`hdr=0xFF00A002`). The K2
    answered listing 0x2717 and also marked the SOURCE as Xiaomi (pd_sink.cpp note_xiaomi_svid on a REQ), so the 6 A rows
    read "not unlocked (chain unfinished)" instead of being dropped. Fixed in bc0781d: only an SVIDs ACK listing 0x2717 or a 0x2717
    chain VDM from the source marks it Xiaomi. **Verified** 2026-11-08 on ed9e7bf (`--units pd`): 16 pass / 0 fail / 3 skip, the 6 A rows are gone.

### Baseus PowerCombo Tower power strip CCGAN35-S3ACE (35 W; C1/C2 5/9 V 3 A, 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A; USB-1 A 5/9 V 3 A, 12 V 2.5 A; USB-2 A 5 V 1 A)
- C1, 2026-11-08 (15b7bfd, K2 top plug directly in the port): 11 pass / 16 fail / 28
  skip, no reset. PD 5/9 V 3 A, 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A all pass (5.19-20.11 V); **PPS 3.3-11 V 3 A, not in the
  web specs**, all steps pass incl. 3.3 V and 11 V 3 A. No D+/D- protocol on the C port (QC/UFCS no handshake,
  FCP/SCP/AFC unsupported, VIVO no response). No 6 A rows (no 0x2717).
- USB-1 (A), 2026-11-08 (15b7bfd, A-to-C cable into the bottom port): 22 pass /
  10 fail / 15 skip. FCP 5/9/12 V, AFC 9/12 V, QC2 5/9/12 V (one HVDCP session, retargets: **the QC continuity fix
  08ff03d verified**), QC3 continuous, **QC3 Class B 5/12/20/12/5 V pass** although the specs say 12 V max on USB-1;
  QC2 Class B 20 V reads **"20 V via QC3 only"** (8f76d13 verified: the discrete QC2 20 V level stays at 12.14 V while the
  QC3 ramp reaches 20 V); SCP detected + 4.5 V 5 A + 5 V 4.5 A pass, 10 V timeout; QC3+ no response; UFCS, VIVO real
  negatives.

### JT-P18 30W (1C1A; C: PD 5-20 V + PPS 3.3-11 V 3 A; A: 5-20 V, QC Class B per the label)
- USB-A, 2026-11-07 (92d8b60, plain A-to-C cable into the bottom port, HID-powered):
  23 pass / 9 fail / 15 skip. **QC2 Class B 20 V pass (20.16 V)** and **QC3 Class B 5/12/20/12/5 V pass**; QC2 5/9/12, QC3
  continuous, FCP 5/9/12 V, AFC 9/12 V pass; SCP detected + 4.5 V 5 A + 5 V 4.5 A pass, 10 V timeout; QC3+ 5 V only. UFCS,
  VIVO real negatives; VOOC family never clocked.
- USB-C, 2026-11-07 (92d8b60, K2 top plug directly in the port, Cable off): 11 pass /
  18 fail / 29 skip. PD 5 V 3 A, 9 V 3 A, 10 V 2.25 A, 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A all pass (5.16-20.15 V); PPS 3.3-11 V
  3 A steps pass incl. 3.3 V. Every D+/D- protocol fails on this port (QC2/QC3/QC3+/UFCS no handshake, FCP/SCP/AFC
  unsupported, VIVO no response), matching the label (QC only on the A port); a direct top-plug run cannot rule out
  `legacy-off-on-direct-plug`, a cable run would. The 6 A hunt row got a Reject and a re-announced list; the PPS 11 V 3 A
  row after it was then skipped "offers changed" (runner follow-up). QC2 Class B read "Class A only" although QC2 had no
  handshake at all (label follow-up).
- `usb-a-cuts-on-low-dpdm`, mild form: every row's own 0 V reset sags VBUS (2 s samples 3.6-3.9 V; the fast reading dips to
  0.65 V for an instant) and drops the A-to-C cable's Rp. The first three runs stopped at the SCP -> AFC boundary, each a
  different way: "source lost" in the next 5 V check (a76a207's window only opened after a Lost row), "source lost" on the
  sub-1 V dip, "5V release failed" (VBUS below vSafe5V with the session unchanged). Fixed in three steps (a708f8a mid-row
  session change opens the window, 43ae3b0 sub-1 V dips wait, 92d8b60 the 5 V check waits for any VBUS outside vSafe5V,
  all inside the 5 s window); the fourth run completed.

### Anker Nano II 100W (A2145, USB-C)
- 2026-11-04 (5c548f7, bottom port): 5 PDOs - 5/9/15 V 3 A, 20 V 5 A, PPS 3.3-16 V 5 A 80 W (matches the manufacturer's manual). No SPR AVS / EPR advertised. `--units pd` clean: 8 pass / 0 fail / 3 skip (PD fixed 5.16-19.97 V, PPS 9.64/16/16->9.64/9.64->6.46 V all pass).
- `hard-reset-after-legacy-timeout` (2026-11-04, Black Box hard_reset capture, run 8): the full run passed FCP 5/9/12 V and SCP 5 V (detected) / 4.5 V / 5 V. The SCP 10 V row timed out at 5.15 V.
  - VBUS then collapsed to ~2.2 V, and the source sent a Hard Reset ~1.2 s later (after a SOP' Discover_Identity exchange). The runner's 5 V release failed, and the run aborted `unsafe (5V release failed)` with the remaining 38 rows skipped.
  - The K2 handled the Hard Reset correctly (latched I_HARDRST, PD_RESET, sink idle). The abort is the runner's safe response, not a firmware bug.
  - The source self-recovered afterwards (PD answers again, VBUS 5.15 V), so no mains replug was needed this time.
  - After a replug a full run completed normally (25 pass / 13 fail / 7 skip). PD fixed 5/9/15/20 V and PPS 3.3-16 V all pass. The legacy fails are capability rows: AFC/UFCS no response, VOOC/SVOOC need load, VIVO 9/11 V not reached, SCP 10 V timeout, QC3 9->5 V outside band.

### Anker 2-way USB-C splitter (fed by the Baseus 140 W; from 2026-11-10 also a CUKTECH C3 and an Anker Prime 100W; splitter output -> cable -> K2 bottom receptacle) (2026-11-09)
- `rp-after-rd-on-cc1`: HID-powered K2, plain boot (no Rd). The passive scan read CC2 above 1230 mV (BC_LVL 3) and CC1 low and reported `attach CC2`. `pd-reread` then wrote PDWN2 + MEAS_CC2: STATUS0 BC_LVL 0, `detach CC2` after 500 ms, "no Source_Capabilities came back"; CC1 was never tried (three rereads, same result). The splitter shows its Rp on CC1 only, and only once it sees an Rd.
- Pinned path (`pd-reread --pin 2 --no-run`, scans with Rd on): attach CC1 BC_LVL 3 within ~20 ms, Source_Capabilities 260 ms later: 5/9/15 V 1.5 A + 20 V 2.5 A.
- Cause in code: the passive pick is unverified (no Rd on any line while it read), and the active features put the Rd only on that line. The CC2 high reading with no Rd is plausibly the PLUS-key coupling (see "PLUS key is coupled to CC2"), not a source. Handling and the decision not to change the passive pick: see the pattern row. Fixed in d615f3e, hardware check pending (recipe in `docs/ROADMAP.md`, Current bugs).
- `budget-reannounce-mid-run` (2026-11-09, Black Box and run journal; charger test "PD only", HID-powered K2): the K2 held 15 V. At 94454.6 ms the splitter re-announced a shorter list (5 V 1.5 A, 9 V 3 A, 15 V 3 A). The sink answered Request PDO 3 at 94456.3, Accept at 94472.4. 1.7 ms later the runner's release made the sink send a SECOND Request, PDO 1, before the first one's PS_RDY (94596.2); VBUS stayed 14.85 V. The sink then reported Ready at 5 V (Accept and PS_RDY of Request 1 were taken for the second Request's), its later release calls were no-ops, and the run ended `unsafe (5V release failed)` with 15 V on the port.
- Causes in code: (1) two requesters: `Sink::release()` called `begin_abort()` while a Request was unanswered, and PD forbids a Request during a pending negotiation; (2) the 5 V release was never checked against VBUS, so a contract that said 5 V while the port sat at 15 V was believed. Handling: see the pattern row (single gate, hand-back deferred until PS_RDY/Reject/Wait, VBUS verification with bounded retries, then a sink Hard Reset unless `never_hard_reset`).
- `budget-reannounce-mid-run`, second finding (2026-11-09, same capture set, charger test "PD only"): the same re-announce dropped the 20 V PDO.
  - The runner's `follow_list` was all-or-nothing. The first row it could not place (a 20 V row) made it return without following anything. The per-row check then set `CapsChanged`, and `skip_unit` ended every remaining PD row of the unit, the still-offered 15 V row included (5 V pass, 9 V pass, then 15 V and both 20 V rows "skip (offers changed)").
  - Fixed by the per-row re-plan described in the table row: 15 V follows the new 3 A word and passes, both 20 V rows read `Withdrawn` ("withdrawn by source"), and the unit goes on.
  - Host-tested (`tests/test_charger_test.cpp`): the splitter sequence replayed between rows and with the 15 V row in flight, the row-in-flight withdrawal with its 5 V release, the revive of a withdrawn PDO, several re-announces in one run, and the still-`CapsChanged` cases. Hardware check pending.
- `budget-reannounce-mid-run`, third finding (2026-11-17, Anker 2-way splitter, K2 1.0.3-19-16cd85ec): caps 5/9/12/15/20 V at 1.5 A.
  - Source_Capabilities came again 6.6 s after the first (an identical list). 4.0 s after that the splitter re-split to 5 V 1.5 A + 9 V 3 A (the other port took the budget) right after the 9 V row passed.
  - Every pending row (12 V, 15 V, 20 V, the Mi 20 V 6 A row) was gone, so the old limit "a list that places no row is a different charger" fired. Rows 2..5 ended Skip reason=CapsChanged, and the unit detached 1.2 s later with no settle and no recheck.
  - Now the four rows are `Withdrawn`, the re-split is counted, and the unit idles at 5 V for `kWithdrawnWaitMs` (15 s) for the offer to come back. A list that returns inside the wait revives the rows (they run at the new slot/word; the passed 5 V and 9 V rows do not run again). After the wait the unit closes with them Withdrawn, and a later list changes nothing.
  - A `spec_rev` change is still `CapsChanged`.
  - Host-tested (`tests/test_charger_test.cpp`, `test_resplit_*`: never back, back inside the wait, back after the unit closed, another spec revision). Hardware check pending.
- `shared-bus-split` (2026-11-09 output in the session log; charger test with a OnePlus 15 on the splitter's other output, PPS ~8.7 V, during the unit detach): the unit's re-attach got the re-split list 5/9/12/15 V 1.5 A + 20 V 2.5 A.
  - The K2 Requested PDO 1 and got Accept + PS_RDY, but VBUS read 7.55-7.60 V the whole time (149.57 s on). The other output's PPS voltage sets both ports, so the 5 V contract is not honoured.
  - At 151.73 s the splitter cut VBUS and Rp (the K2 detached at 152.24 s, "no Rp"). At 152.73 s `kAttachContractMs` ran out.
  - The old code failed all six PD rows `NoReattach` with "measured 1633 mV" (a VBUS reading mid-decay). The card said "no PD after re-attach at 1.63 V", which was false: PD came back, and the voltage was wrong.
  - Handled as the pattern-table row: `Reason::WrongVoltage` with the highest VBUS of the wait. A source-side Rp drop during the attach wait restarts the wait once (`slow-rp-wake`).
  - Fixed in 7d892ed, host-tested, hardware check pending.
- `pps-off-at-no-load` (suspected, 2026-11-10, charger test run 9): the splitter list 5/9/12/15 V 3 A, 20 V 5 A, PPS 3.3-11 V 5 A, EPR 28 V 5 A.
  - Every fixed row and EPR 28 V passed. All five PPS rows failed "source lost" (~1.8 V).
  - On the wire: Request PDO 6 (PPS) -> Accept -> VBUS falls from ~46 ms after the Accept, ~2 V within ~250 ms at 0 mA, no PS_RDY, port restart ~2.3 s later.
  - Manual requests (5.0 V 1 A, 5.5 V 2 A, 7.2 V 3 A, EPR bit cleared, after Discover_Identity, from a 5 V 3 A contract) collapse the same way. A phone that draws current holds PPS 5.5-9.24 V on the same port.
  - Handled as the pattern-table row: `Reason::NeedsLoad`, a skip.
  - Not proven yet: whether current flowing is the trigger (Step 1 of the ROADMAP row). Host-tested, hardware check pending.
- 2026-11-10 hardware, behind a CUKTECH C3 and an Anker Prime 100W:
  - `slow-rp-wake` signature confirmed: sleeping port = standby Rp ~3.04 V on CC (awake and waiting: 3.29-3.30 V), VBUS 0;
    under a sink Rd the standby level collapses to ~0 V; a steady Rd wakes it: ~1.1-1.7 s behind the Baseus 140 W and
    the CUKTECH C3 (2026-11-09/10), **~3.9 s behind the Anker Prime 100W** (wake3 log: both 2 s idle-wake dwells on the
    same line, CC1 at 35913 and 37915 ms, Rp answered at 39773 ms, then 6 PDOs). The wake time depends on the feed.
  - With a device on the other output the port stays awake (3.30 V): a plain re-read gets PD at once; a few seconds
    later it re-announced 5 -> 4 PDOs (`budget-reannounce-mid-run`, shared-budget re-split).
  - No shared-bus voltage and no PPS collapse behind these two chargers: `shared-bus-split` and `pps-off-at-no-load` were
    seen only behind the Baseus 140 W top port (which balances its ports by cutting power, see its section).

### Huawei SuperCharge 100W HW-200500C02 (USB-C: PD 5/9/12/15 V 3 A, 20 V 2.25 A, PPS 3.6-11 V 6 A and 3.6-20 V 6 A; USB-A: QC2/QC3/QC3+, FCP, SCP, AFC)
- 2026-12-17, 1.4.2-1094-0194b8f2, K2 HW Q7.03 (INA237), K2 top plug straight into the port, nothing else on the charger. Medium run: 38 pass / 1 fail / 17 skip. Deep run: 39 pass / 3 caution / 3 fail / 20 skip. QC2 / QC3 / FCP / AFC pass; SCP 5 / 10 / 20 / 4.5 V pass.
- QC3+ 12 V (Medium) and 9 V (Deep) failed "overvoltage" (pattern `qc3plus-steps-per-burst`): the open-loop bound fired at 12.20 V (bound ~12.11 V, learnt step 11 mV) and 9.29 V (bound ~9.10 V, learnt 10 mV); the 110 % guard (13.2 / 9.9 V) did not. The K2 over-pulsed; the charger followed.
- QC3 deep sweep failed at 4.2 V after rebasing to its 4.01 V floor, and the SCP deep sweep timed out at 3.4 V with VBUS at 3.99 V (pattern `no-load-output-floor`). PPS 3.6 V levels off at ~4.0 V (caution).
- USB-A port, 2026-12-17, same build, the charger's own A-to-C cable into the K2 bottom receptacle, cable identity off, Deep run: 24 pass / 3 fail / 13 skip. QC2, QC3 5/9/12/9, FCP, AFC and SCP 5/10/20/4.5/5 V pass. QC3+ 5/9/12/9 V pass, 5 V failed "voltage not reached" (row 4.79 V, 4.02 V at the end; pattern `qc3plus-steps-per-burst`, down pulses). The QC3 sweep's 3.6 V point timed out at 4.03 V with no floor named, and the SCP sweep's 3.4 V point at 3.99 V (pattern `no-load-output-floor`).
- SCP registers after the FCP join: 0x80 = 0x90, 0x7E = 0xF9, 0x90..0x97 = F8 00 A2 D5 5E BC 14 32. The inferred limits (0x92..0x95) decode to 3.4-21 V and 0.3-6 A, no cable step needed; 0x90, 0x91, 0x96, 0x97 are logged, not decoded. The rows' "10V 22.5W" / "20V 45W" are the K2's own asks (2.25 A), not the adapter's; the plan has no 10 V 4 A, 11 V 6 A or 20 V 5 A row.
- VOOC on the USB-A port (PD-silent attach with the OnePlus cable identity; VBUS stayed up between units): the burst wake heard frame 0x150 (ident 0xA8) 66 ms after the start, where OPPO adapters answer 495-555 ms after it; the SuperVOOC stage then clocked 6 commands (5 answered) in 392 ms and stopped off-script, at 5.08 V. Both lines were floating inputs while listening, and a D+/D- short reads every frame as all ones, so the frame was driven by the charger. Whether it speaks VOOC or something that decodes as its ident is not settled: the run has no D+/D- edge record.

### OnePlus / OPPO SUPERVOOC chargers
- **NOVOO 100W QC3, no floor** (2026-12-16, 1.4.2-1040-9b93eb65, port C1, K2 top plug direct, EPR spoof, Deep run): the QC3 sweep reached 3604 mV, no `[QC3] floor` line, no caution. A control for `qc3-floor-above-3v6`.
- **OnePlus 120W QC3 floor at 5.0 V** (2026-12-15, 1.4.2-1023, Deep run): the QC3 sweep asked 3.6 V from 9 V. VBUS fell to 5.025 V and down pulses moved it no further (pattern `qc3-floor-above-3v6`). The row failed with "deep sweep (0 points) at 5.15 V" on that build; the QC3 5 / 9 / 12 V rows pass.
- **USB-A port speaks SVOOC with a phone** (2026-11-11, v1.0-427, OnePlus 15 at ~85 %,
  the brick's own A-to-C cable, K2 inline and passive): two plug-ins, two full sessions, 3,473 frames (1,732 adapter
  commands, 1,730 phone replies, no bad frame). Each session: the phone's 40-clock wake burst through the brick's closed
  D+/D- short, 0.54-0.56 s of both lines low, then the brick opens the short and clocks ident 0xA8 (first one unanswered,
  the second answered 0x00D), a ~1 s handshake, then a steady 0x82 poll every 44.2 ms. VBUS 5.34 V 0.88 A -> 8.65 V 2.0 A
  -> 9.0 V 3.6 A within seconds, then 8.95 -> 9.08 V at 3.60 A. The passive classifier read "VOOC WARP", then "SVOOC".
  Decoded facts and the guessed command names: `docs/protocols/FASTCHARGE_PROTOCOLS.md` (inline capture subsection).
- **No phone** (2026-11-11, v1.0-415, charger test): every K2 wake read
  `[VOOC] no frame x1, D+ falls in 3 ms: PA7=0 PB0=0`, then `[VOOC] cmd 0xFF frame 0x1FF`, ~0.54 s after the wake: the
  old frame start missed the ident, which starts with D+ already held low, and caught the reply slot where nobody drives
  D-. VOOC ended "no response" (3 tries), and SVOOC and SVOOC65 repeated the same train (33 s of the run). The brick
  clocked a frame with no load at all, 0.54 s after the wake, the delay of the ident in the phone capture (that it was
  the ident is inferred), so this port does not need current to start clocking. Since k2/vooc-detect the frame start
  takes either D+ edge, 0x1FF counts as nothing heard, the first ident ends the session as "detected" with nothing
  answered, and one session decides all three rows. Hardware check pending: expected VOOC/SVOOC/SVOOC65 all Pass
  "detected", VBUS within 5.0-5.5 V throughout.
- `needs-load` (older wording, pre-2026-11-11): the "needs load" seen on this brick meant "never clocked", not a VOOC
  answer (see the re-validation notes below).
- `rd-rd-debug-accessory-latch` (2026-11-06, 120 W brick on the top plug, K2 on HID power): Rd on CC2 alone (PLUS boot, or `pd-reread --line 2`) gives VBUS 5.26 V within ~150 ms. Rd on both lines (the retired widen, 300 ms after reset) made the brick turn its Rp off on both pins and stay off until the plug was pulled.
- `acked-caps-without-request` (same day, `pd-reread` attach): the first Source_Capabilities got our GoodCRC, no Request followed, the brick sent a Hard Reset 26-27 ms later and VBUS fell to ~0.37 V for ~650 ms before it came back. Fixed by the acked-caps rule (see the pattern table).
- `caps-retry-window` (same day, PLUS boot on the top plug, K2 charger-powered, Auto-CRC off): the brick sent Source_Capabilities every ~150 ms, got no GoodCRC, and gave PD up after 7-10 s.
  - VBUS stayed 5 V, but no caps ever came again. START found `pdo_count 0`, and every PD row said "not advertised".
  - Only a detach or a Hard Reset brings PD back, and either one kills a self-powered K2.
  - Handled by taking a plain 5 V contract as soon as the first caps arrive. The window is the first 7-10 s of the attach, and a key-mode boot is inside it only when the firmware is up within that time. The self-hold: a self-powered K2 keeps a plain 5 V contract.
  - If PD is gone anyway, the START reason is "PD gave up before START" instead of "not advertised".
  - Not verified on hardware yet (T23 part B0). The window length comes from one log. Measure it on other chargers before relying on it.

- **Re-validation, 120 W brick C port** (2026-11-07, 56b3e7e, its own OnePlus C-to-C cable into the bottom port, Cable off): 21 pass / 12 fail / 24 skip, no Hard Reset, no Rd-Rd latch. Caps: 5/9/12/15 V
  3 A, 20 V 3.25 A, PPS 5-21 V 3.25 A (68 W); Discover SVIDs lists **0x22D9 (OPPO)** only. PD fixed 5-20 V and PPS
  13/21/13/9/5 V pass (21.04 V); QC2 5/9/12, QC3 continuous, QC3B 5/12 V pass (20 V "Class A only"); QC3+ 5 V only.
  Real negatives with the right baud and the 4a95bbf handshake: **UFCS no handshake** (3 tries; D+ follows the pulses in
  1-2 us, never rises: a DCP short), **VIVO no response**; FCP/SCP/AFC unsupported. **VOOC/SVOOC/SVOOC65 "no response"**
  on this C port (frames read as cmd 0xFF / 0x1FF, D+ falling in 3 ms), not the "needs load" of the earlier runs: the D+/D-
  VOOC path is not what this port speaks over C-to-C; the 120 W path is presumably behind the OPPO SVID 0x22D9 (not
  implemented, unverified). The 6 A hunt row got a Reject and a re-announced list ("offers changed").

- **Re-validation, USB-A port** (2026-11-07, 56b3e7e, OnePlus C-to-A cable into the bottom port):
  11 pass / 11 fail / 25 skip, legacy-only (no PD). QC2 5/9/12, QC3 continuous, QC3B 5/12 V pass; QC3+ 5 V only. UFCS no
  handshake, VIVO no response, FCP/SCP/AFC unsupported. VOOC/SVOOC/SVOOC65 "no response" with the same 0x1FF frames as the C
  port. No run has ever decoded a real VOOC frame from any charger, and the old "needs load" label also appears on
  non-VOOC chargers (Baseus, CUKTECH, Xiaomi), so it was never evidence of a VOOC answer: VOOC is unverified on hardware.
- Label (model **OSABBCBBAE**, 1C1A, read 2026-11-07): rated by mains input. 200-240 V: Type-C 5/9/12/15 V 3 A, 20 V 3.25 A
  (65 W), PPS 5-21 V 3.25 A (65 W), SUPERVOOC 11 V 11 A = **120 W**; USB-A 5/9/12 V 3 A and 11 V 11 A (120 W). 100-130 V:
  20 V 3 A, PPS 5-21 V 3 A, 11 V 7.3 A = **80 W**. The PD list read on EU mains matches the 200-240 V line exactly (20 V
  3.25 A, PPS 3.25 A). No UFCS on the label (a 2C sibling, OSABBCBBAC, is listed elsewhere with UFCS 44 W; this 1C1A unit
  showed none on either port). The 120 W path (11 V 11 A) is SUPERVOOC only: not reachable without VOOC.

- **VOOC wake investigation (parked 2026-11-07)**, USB-A port, OnePlus
  C-to-A cable:
  - Idle, the brick does **not** short D+/D-: D+ ~0.72 V (its own), D- ~0 V.
  - OP15 at plug-in (20 Hz ADC + edge capture): BC1.2 on the pair (+0.3-0.9 s), then a **wake burst of 40 x 300 us high /
    300 us low** on the shorted pair (`wake-op15.edges`), then D+ = D- ~0.32 V for ~0.5 s while the phone ramps to ~2 A, then
    (+1.45 s) the brick opens the short and raises D+ to 3.1 V (the VOOC clock line); VBUS 7.85 V at +2.45 s, then the phone
    took 8.25 A at 8.7 V for 25 s through the K2 (10.6 A peak, no harm to the K2).
  - The K2 with the phone's burst (3.3 V) and a 0.6 V plateau: the brick **closes** its short (D+ = D- = 0.65 V) but never
    opens it into VOOC mode. Hypothesis
    (unproven): the brick needs ~2 A of load current at 5 V before VOOC. Next step when a quiet ~2 A 5 V load (no D+/D-
    activity, e.g. behind a USB-C PD trigger) is available: repeat the branch's wake with the load on the K2 top plug.
  - A wake train of 13 pulses (506/510/1010/1510 us) never made any charger clock; no run ever decoded a VOOC
    frame from a charger.
  - Update 2026-11-11: the load hypothesis is in doubt. In the no-phone charger-test run the brick clocked a frame
    0.54 s after the K2's wake, with no load (see "No phone" above); the old decoder could not read it. The 2026-11-11
    `[FC] dcp check ... result=2` also found the pair shorted at idle on this port, against the "does not short" reading
    above; not reconciled.

- **PD Spec Check, full run** (2026-12-12, 1.4.2-553-095b605e, K2 top plug straight in, `--cable vendor:4` (the built-in
  OnePlus identity), no load, 323 s): score 99, 29 pass / 6 fail / 35 skip. The brick read the
  identity (SOP' reply sent) but kept 6 PDOs at 3 A: no 20 V 3.25 A and no PPS 5-5.9 V 5.1 A, unlike the 2026-11-15 run
  (7 PDOs). PPS PS_RDY 17-18 ms on every step size (pass); PPS timeout 14.1 s (pass). Fails:
  - Fixed steps down undershoot: 20 -> 12 V to 9.12 V (`overshoot`, 9 of 20 transitions; 2026-11-15: 20 -> 15 V to 11.93 V).
  - PS_RDY before the level: 12 -> 5 V at 5.43 V (`ps_rdy_early`); the PPS 21 -> 5 V slam at 10.27 V, then a dip to 4.08 V.
  - PPS levels depend on direction: down legs about 50 mV high at 17-20 V (`pps_backlash` 54 mV, 11 fails), 116 mV spread at
    5.5 V on 500 mV steps down (`pps_stable`, 10 fails).
- **PD Spec Check with the plain EPR spoof** (2026-12-12, 93b7e51e, top plug, `--cable epr`, 327 s): score 108, 30 pass / 7 fail. The EPR identity also unlocks the 7-PDO list (Get_Source_Cap answered 7), so PPS 5-5.9 V 5.1 A is offered over a 5 A EPR cable too: `pdp_pps` "5.1A over cable" stays a fail with either identity. Repeats: overshoot 20 -> 12 V to 9.09 V, early PS_RDY at 5.55 V, PPS slam PS_RDY at 10.04 V, backlash 54 mV, pps_stable 157 mV.
- **Charger test with the OnePlus identity** (2026-12-12, 93b7e51e, `ct_start.py --cable builtin:oneplus`): every PD unit attach asks Get_Source_Cap after the cable read and gets 7 PDOs; 26 pass / 0 fail (PD 20 V 3.25 A, PPS 5-5.9 V 5.1 A, PPS 5-21 V 3.25 A, QC2/QC3 to 12 V); VOOC blocked by PD, UFCS/FCP/SCP/AFC/VIVO no reply.
- `extra-apdo-on-get-source-cap` (2026-12-15, 1.4.2-1023-34a9aacd, 49-test mixed soak, K2 top plug straight into the USB-C port, no cable, A port empty, K2 Ra mode and spoof off): the attach list was 6 PDOs at 3 A (20 V 3 A, PPS 5-21 V 3 A). Every Get_Source_Cap on a held contract (`pd-reread` get-cap only, `pd-reread` with identity and SVIDs, `pd-rescan` twice) listed 7, adding PPS 5-5.9 V 3 A. Each of the next re-attaches read 6 again. With a cable identity the added APDO reads 5.1 A (the 2026-12-12 runs above).

### VIA Labs dock (042B:0211, via TB3 dock tests)
- `pd2-ama-identity`: ID header product type 5 (AMA), AMA VDO 0x0000000A = USB 3.2 Gen1+Gen2.
- Advertises DP and TB SVIDs; hosts without TB enter DP only.

### Xiaomi 120W MDY-14-EE, USB-A port (its own USB-A to C cable, K2 bottom receptacle) (2026-12-17, 1.4.2-1094-0194b8f2, PC-powered)
- The cable's CC wire lands on the K2's CC1 (this plug orientation). Passive ADC: cc1 3308 mV (the open Rp), cc2 1694 mV (the PLUS-coupled bias net, not an Rp). The passive scan latched that bias net as an attach on CC2 (`sw=3:-/3`), so `active_cc` read 2 and `pd attach` first put its Rd on CC2, then the Rd seek moved it to CC1 after 200 ms with no Rp.
- No sink: VBUS pulses ~140 ms on, ~180 ms off (5.14 V peaks). After the first Rd on CC1 it stays at 5.14 V, also through a 1.5 s Rd-off gap. Pattern `usb-a-sink-probe-pulse`: on 1.4.2-1109 with the K2 passive, `ct_start --level medium` got no run ("run id still 0", no `[TEST]` line, 5 OK presses), the Review band flickered `no source` and Home repainted at every pulse; after `pd attach` the same run started.
- Offers at attach: 5/9/15 V 3 A, 20 V 3.25 A (4 PDOs). After the sink's Discover_SVIDs (0x2717) and the 0x2717 chain, Get_Source_Cap gives 6 PDOs: + PPS 3.6-11 V 6 A, PPS 3.6-20 V 6 A, with no cable read (pattern `auth-raises-offer`). No SOP' from the charger in any attach.
- A re-attach after a 1.5 s Rd gap with VBUS up gets Source_Capabilities ~1.1 s after the Rd, with no Hard Reset (run 4, every unit). No Hard Reset anywhere in the recording.
- Ra mode (EPR 50V 5A default, Xiaomi 6A): pattern `ra-on-the-cable-cc`. Every Ra-mode attach scan read `sw=3:1/- -> none` until the unit's wait ran out: PD rows "no PD after re-attach at 5.14 V", Xiaomi "auth skipped (no PD)". The 4 PDOs on that card were heard un-acked in the Legacy units' plain-Rd attaches on CC1; a `--units pd,pd-low` run has no Legacy unit and shows 0 PDOs. The VOOC unit's OnePlus identity sat on the same dead line, so its "no answer" says nothing. Since the fix the run drops the identity after ~0.5 s under the Ra and goes on with plain Rd on CC1 (not verified on hardware).
- `--cable off --units pd,pd-low`: 17 pass, 0 fail; both 6 A PPS ranges track; Mi 66W / Mi 120W skip "physical cable limit" (unread cable).
- QC2/QC3 Class A pass; QC3+ 9 V not reached at 6.50 V.

### NoName 30W (USB-A)
- QC Class B (20 V) present; QC2 12 V "source lost at 7.37 V" once.
- FCP rejects the current-limit write (reg 0x2D NACK) but switches voltage fine.

### Cable note: Baseus 100 W C-to-C (VID 0x2E99): answers only a PD 3.x header with SVDM 1.0
- Pattern `cable-svdm1-only` (reverse-engineered from the 2026-11-11 hardware captures): the cable acknowledges an SOP' Discover Identity only when the PD header says PD 3.x (0x108F) and the VDM header is SVDM 1.0 (0xFF008001); it gets no GoodCRC for PD 3.x + SVDM 2.0 (0xFF00A001) or for PD 2.0 + SVDM 1.0 (the two attempts the K2 scan used to make), and it answers with an SVDM 2.1 VDM header (0xFF00A841).
- Handling: the cable read walks the attempt table PD 3.x + SVDM 2.0, PD 3.x + SVDM 1.0, PD 2.0 + SVDM 1.0 per orientation (`k2/pd/emk_variant.hpp`) and keeps the answered variant, header revision and SVDM version, for the Discover SVIDs / Modes / seed requests of the same session. Detected by the answer, never by VID.
- Pattern `cable-chip-charger-powered` (reverse-engineered, 2026-11-11). The first fix (STATUS0 VBUSOK or contract inputs) never selected the attached mode on hardware. The inputs changed 2026-11-11, hardware check pending.
  - The chip is powered from the charger side only (VCONN or VBUS through the cable), not from a K2 that reads the cable alone.
  - It is silent to a K2 that reads the cable alone (no source, K2-supplied VCONN: no GoodCRC to any variant).
  - It answers the charger. It acknowledges the K2 (GoodCRC for PD 3.x + SVDM 1.0) when a source is attached and the K2 keeps its Rd.
  - The old scan dropped its Rd (SWITCHES0 0x24 / 0x18 carry no pull-down). The charger saw a detach and took VBUS and VCONN away mid-scan, so the chip starved after it had acknowledged the first query.
  - With `active_cc=2` the old 0x24 also put VCONN on the live CC2 wire.
- Handling (detected by the situation, never by VID): a source is attached when the Rd is on the active CC line, any one of the power monitor's VBUS readings is at vSafe5V or above, valid source caps exist, and the sink engine is not idle.
  - The e-marker scan then keeps the Rd for the whole scan, tries only the orientation whose BMC line is the live CC line, and puts VCONN only on the idle line. The attach survives (`k2/pd/emk_attached.hpp`, `fusb302::last_cable_read()`; see "E-marker scan with a source attached" in `docs/architecture/ARCHITECTURE.md`).
  - A cable that is silent with the source attached is reported as such (`attached: true`, `acks`, outcome `acked-no-answer` when the chip acknowledged but never answered). This differs from silent alone (`attached: false`).
- Pattern `cable-chip-silent-alone` (reverse-engineered, hardware-measured 2026-11-11): a cable whose chip pulls its supply pin down (an Ra to ground on the VCONN pin) but gives no answer to the K2's VCONN-powered query when the cable is read alone. It answers once a source powers it (the Baseus 100 W cable above is the known case).
  - Signature: after an alone scan with no answer, the pull-down probe finds one of two shapes, with no source, contract, Rd or VBUS present.
    - A collapsed CC2 idle bias and CC2 at about 2.64 V under VCONN (chip on CC2).
    - An intact bias and CC1 at about 2.64 V under VCONN (chip on CC1).
  - A chipless cable or an empty port shows neither (idle CC2 about 1.67 V, CC1 about 2.87 V and CC2 about 3.27 V under VCONN).
  - A CUKTECH 6 A cable also pulls the undriven CC2 to about 1.26 V while CC1 is driven, and lets CC1 creep from 2.64 to 2.68 V over 100 ms. The classifier never reads the undriven line, and its CC1 threshold sits 92 mV above that creep.
  - The probe detects it, never VID.
  - Handling: the Cable tab and the START log call it "chip silent" instead of "no e-marker" / "not read" (`k2/pd/cable_fact.hpp`). Nothing else changes: an unread cable keeps the 3 A / 20 V default in the limits.
  - Read such a cable with the charger attached (the scan keeps its Rd, see above) or from its other end.
  - `k2_remote emarker probe --json` logs the raw numbers.

### E-marker response faking (quirk table and learn, 2026-11-06, host-tested only)
- Why: the OnePlus brick (cable VID 0x22D9, PID 0x0015) sends an SOP' Discover Identity and then an SOP' "SVID-specific command 31, REQ, SVID 0x22D9" about 17.4 ms later. The old spoof answered only the Discover Identity with a fixed 66-byte record and GoodCRC'd the rest, and the brick settled on 3 A offers. The reply to command 31 is unknown until captured.
- Framework: each saved clone carries an ordered quirk table (first match wins). Matching is by header and data-word value/mask, never by VID:PID in code. Unmatched SOP'/SOP'' requests are logged (`[EMK] unmatched ...`) and the last 4 are readable with `k2_remote.py emarker unmatched`.
- Capture: `k2_remote.py emarker learn [--seed 22D9:31] [--sweep] --save` with the cable alone in the bottom port (no charger).
  - The K2 powers the cable, replays Discover Identity, Discover SVIDs and Discover Modes per SVID, sends the seeds, and records every reply.
  - The first seed guess was header `0x22D9A01F` (SVID 0x22D9, structured, command 31). The brick's real request has position 1 (`0x22D9A11F`) and six VDOs (the first two zero, four random words).
  - `--seed-raw HEADER[:VDO...]` sends an exact header word with up to 6 VDOs, e.g. `emarker learn --seed-raw 22D9A11F:0:0:0E4AD139:2F2DF86F:50111FA6:70F446DC`. A reply of up to 7 objects is kept whole in the transcript (`emarker learned`).
  - One request frame carries 57 option bytes, so one full raw seed fits per run (reverse-engineered).
- SOP'' (S7, host-tested, not measured on hardware): the FUSB302 hook now delivers SOP' and SOP'' with a kind argument (1 or 2); the passive profile has always listened on both, and the e-marker read now listens on both even with Auto-CRC on. The spoof ignores SOP'': the quirk flag `kQSopPP` stays "not done", so the K2 never poses as cable plug 2 and never GoodCRCs a SOP'' frame.
- Not done: a SOP'' reply (cable plug 2 answer) and a per-row reply delay.

### E-marker spoof activation (2026-11-04, build be291b6)
- `debug cc-matrix <0-7> [--modes HEX]` (remote) sweeps the PC13/14/15 CC matrix levels and pin modes.
  - It swept 13 level/mode combos (incl. InPull-down on the non-active CC) with the spoof armed (`cuktech-120w`, id 5) and a hard-reset re-attach each: **0 SOP' Discover Identity requests in every combo**.
  - **Corrected 2026-11-05: this sweep was blind.** With Auto-CRC on, SOP' receive (CONTROL1 ENSOP1) was clear even with the spoof armed (fixed in 636bdd3), so the FUSB302 would have dropped any SOP' frame. "0 requests" says nothing, and the conclusion written here ("no Ra path on its CC lines") is not supported by it.
  - What stands is the hardware fact: the FUSB302 has only Rd pull-downs (no Ra, ~1 kΩ, no Rp source), and PC13/14/15 drive switch inputs. So no combo can create an Ra resistor (`docs/hardware/PORTS.md`, C3).
  - The spoof reply path itself is built and host-tested. It fires only if something on the FUSB302 port sends SOP'.
  - The charger reads the e-marker from the real cable plugged into it (VID 0x2B01 = "Xiaomi 6A"), so 120 W needs the real cable. The clone stays saved as id 5 for the library/record.
  - The 2026-11-05 top-plug runs with the fixed receiver are the first valid negative: no SOP' goes to the dumb captive plug (CUKTECH, Baseus above).

### E-marker spoof over a "dumb cable" (2026-11-04, build ecd43f6) — unreconciled
- **Status 2026-11-05: reported, not reproduced, evidence not kept.** The commit message of the note
  (`bc4d78a`) has no log, the cable's e-marker status and the port were not recorded, and the same
  charger sent no SOP' to the top captive plug on 2026-11-05 with the receiver fixed. Two explanations
  fit: (a) the PLUS/OK key coupling (a ~5 kΩ extra pull-down on CC2, see the PLUS section below; OK on
  CC1 not measured) gave the charger an Ra-like level at attach; (b) the "dumb" cable was e-marked and the
  K2 heard the charger's SOP' on the shared CC wire. A repeat with a known-dumb cable on the bottom
  port and the fixed receiver tells them apart (`docs/hardware/PORTS.md`, C3 proposal).
- PLUS- and OK-boot both engage a CC resistor, the CUKTECH then sends SOP' Discover Identity on
  re-attach and the armed spoof (saved clone id 5 or builtin `cuktech-240w`) answers with the full
  VDO set; the charger GoodCRCs and continues (SVIDs 0x2E99). The Xiaomi 0x2717 auth chain also
  completes (RX 0x2717020A). Still the re-announced PPS APDO stays 5 A and a 20 V/6 A request lands
  at 5 A: the 6 A decision is a physical property of the real cable (its plug termination), not the
  e-marker identity content. Spoofing the cable identity alone does not unlock 120 W on this
  charger; the real 120 W cable is required.
  **CORRECTED 2026-11-06:** the paragraph above is wrong. It came from the blind-receiver period
  (ENSOP1 off under Auto-CRC). Measured 2026-11-06 [measured]:
  - **Real cable.** The bundled CUKTECH 6 A cable DOES carry a readable e-marker: VID 0x2B01,
    PID 0x4051, 50 V 5 A EPR, VDOs `FF00A041 18602B01 00000A2E 40516910 000A2640`. Through it, the
    Xiaomi auth re-announces PPS 5-11 V 6 A and 5-20 V 6 A, and 20 V 6 A (19.95 V) and 11 V 6 A
    (11.00 V) are accepted.
  - **No cable.** CUKTECH directly on the K2 TOP plug, Ra mode (PC13 high = Ra on CC1, Rd on CC2),
    spoof = the byte-exact clone or the built-in "CUKTECH 6A". The charger sends SOP' and the spoof
    answers. Result: 20 V 5 A plus PPS 6 A (66 W / 120 W); 20 V 6 A and 11 V 6 A accepted, and the
    charger's own display shows "Xiaomi 6A".
  - **Control, spoof off, fresh attach.** Everything is 3 A.
- `cable-discovery-once-per-power-up` (CUKTECH C1, 2026-11-06) [measured]:
  - After its first cable check, the CUKTECH sends no SOP' on later attaches. This holds through
    physical replugs, K2 reboots (VBUS to 0) and a ~15 s mains unplug. Its CC still sees our Ra
    (0.32 V) and it attaches normally, but it caps at 3 A.
  - Only a long mains power-off brings cable discovery back. The user confirmed both CC lines fell
    to 0 V before re-plugging. The next attach then sent SOP' and the spoof unlocked 6 A.
  - A spoof test on this charger therefore needs a "power the charger fully off first" step.
  - REFINED 2026-11-06 03:36-03:40:
    - It is not "once per power-up" and not a negative cache. After a full power-off, the sequence
      spoof, spoof, spoof, control (no Ra), spoof gave 6 A, 6 A, 6 A, 3 A, 6 A, with an SOP' query
      every spoof attach.
    - Then, about 40 s later, it stopped querying with nothing unusual in between. A 20 V 6 A
      contract was not the trigger: the stop came before it.
    - Two candidates remain:
      - (A) a budget of about 4 cable discoveries per power-up;
      - (B) a time window of about 2 min after power-up.
    - Discriminating test: power off, wait 4 min with the K2 passive, then one spoof attach.
    - The 12/12 real-cable 6 A cycles can't tell them apart, because a
      positive result may be reused.
  - VCONN was NOT seen on CC1 even in the successful run (CC1 stayed at 0.32 V). The CUKTECH asks
    SOP' without visibly powering VCONN, so "no VCONN on CC1" does not mean "no cable check".

### 6 A hunt rows, every PD source, 2026-11-05
- **Rule since 2026-11-07: a hunt row sends its 6 A Request only against a list that advertises it.** Hardware never produced a grant without an advertised 6 A (Reject, a shorter list or a source Hard Reset). The one unlock is the CUKTECH SVID 0x2717 chain, after which the source re-announces its PPS APDOs at 6 A.
  - The source lists 0x2717: the chain runs and the row waits for it. It then asks if the re-announced APDO covers the target at 6 A (a fixed 20 V row asks only if a fixed PDO really offers 6 A).
  - No 0x2717 and no advertised 6 A: the row is dropped from the plan at run time, quietly (no skip, nothing on the card or in the counts, no Request).
  - 0x2717 listed but the list stays at its own limit: a neutral skip, "not unlocked" with the missing link (no 6 A is ever sent).
  - The over-ask text below is the plan as it was until then.
- (Until 2026-11-07, then gated by the rule above:) the PD plan always grows explicit 6 A probe rows (not gated on SVID 0x2717 - every charger gets interrogated): fixed 20 V 6 A, PPS 11 V 6 A and PPS 20 V 6 A where the PDO/APDO ranges cover them (the RDO carries the full 6000 mA, above the advertised limit; a pass is the source's Accept + PS_RDY at the target voltage, not the granted amps - over a 5 A cable the plain 20 V / 11 V rows still pass at 19.94 V / ~11 V). A Reject is the clean "not granted" answer.
- CUKTECH 120 W on C1 over a dumb cable, sink mode, 2 runs (2026-11-05): plain rows all pass (20 V at 19.94 V, PPS 5-11 V and 5-20 V full ramps); every 6 A hunt row is **Rejected** by the charger (RDO pos 6/7 at 11000/20000 mV 6000 mA -> Reject). So the 11 V 6 A (66 W) and 20 V 6 A (120 W) modes are NOT granted over a dumb cable even with the auth chain complete - they need the real 6 A cable (its plug termination), matching `auth-capped-by-cable`. With the real cable the APDOs re-announce at 6 A after auth and the same rows pass.

### Hardware quirk: PLUS key is coupled to CC2 (2026-11-05, measured)
- The PLUS button (PA13) is galvanically coupled to the CC2 net on this board. Runtime firmware has no PLUS-to-CC path (PLUS is UI-only; boot-time PLUS = Rd on CC2 per `bootmode.hpp`); the coupling is pure hardware.
- Measured with raw ADC ch5 (CC2, 12-bit, 3.3 V ref), unplugged: CC2 idles at 2114-2119 raw (1.707 V), CC1 ~9 raw (~7 mV). PLUS held ~13 s: CC2 clamped at 1-4 raw (~2 mV, hard low) with ~1 Hz spikes to 4065 raw (3.28 V, FUSB302 measurement pulses during the hold). Release: back to ~2119. CC1 never moved.
- With a charger attached (Apple 60 W on the top port, CC2 active): a PLUS tap only sags CC2 to ~592 raw (477 mV) / the FUSB302 comparator dips BC_LVL 660-1230 mV -> 200-660 mV for ~185 ms, then recovers. The charger ignores it: VBUS stable at 5215 mV, caps unchanged, no Hard Reset, no re-advertised Source_Capabilities.
- Consequence: the PLUS coupling is NOT a usable "virtual detach" or CC poke against a live source - with Rp driving the line the pull-down stays above the <200 mV detach threshold. It is a noise source: CC2 readings glitch on every PLUS press, so attach/detach logic must keep its debounce (the 500 ms no-Rp rule already covers it).
- Reading added 2026-11-05 (inferred, one measurement): the Apple 60 W source was a 1.5 A Rp (BC_LVL 2 before the press), so 477 mV on CC2 means Rd || coupling = ~2.65 kΩ and the coupling is ~5.5 kΩ, an extra Rd-class pull-down, not a ~1 kΩ Ra. Together with PDWN2 it reads ~0.88 V at a 3 A Rp, just above the Ra band. A held-PLUS plug-in also keeps a bottom-port charger's VBUS up "with or without our Rd" (measured 2026-11-04), so the coupling is itself a pull-down the charger accepts as a sink. See `docs/hardware/PORTS.md`, C3.
- CC2 ~1.69 V with nothing plugged in (2026-11-10, idle-wake bench): this is the same bias net, not our own measure or pull-up. The comparator reads it true and the ADC level sits inside the Rd window, so a passive scan attaches CC2 (dark attach) on it. By level alone it cannot be told from a 3 A Rp over a sink's Rd (330 uA x 5.1 kOhm), so the firmware does not filter it; it only keeps it from steering the idle wake: while the wake owns the line the sweep is restricted to the held line, and open levels are noted only with no Rd presented and settled (`RdSeek::feed_open`).
- Clean hold result, 2026-11-05 (measured; Baseus 140 W on the top plug, K2 passive so no Rd of ours on the line): at rest cc1 = cc2 = ~3208 mV (raw ~3973, the 3 A Rp). PLUS held ~5 s: CC2 steady 1.72 V (raw 2130), CC1 unchanged, so the coupling alone is ~5.2 kΩ against the 3 A Rp (330 µA), an Rd. The Baseus accepted it as a sink and raised VBUS to 5.12 V at no load, then fell back on release. PLUS also changes the UI page. OK held: no change on either net (minimum 3199 / 3200 mV). This replaces the ~5.5 kΩ estimate above (that tap also had our own Rd on). Neither key presents Ra, so neither opens the cable query on the top plug.

### K2 notes: CC through the K2 (2026-11-10)
- Idle CC2 bias (~1.69 V, dark attach): see the 2026-11-10 bullet in the PLUS section above.
- **Crossed CC** with a cable on each side: the K2 passes CC1 -> CC1 and CC2 -> CC2, so the charger's CC and the device's CC
  can land on different pins (each cable's orientation) and never meet. Signature: VBUS never comes up, the charger's line
  reads 0.2-0.8 V (its Rp loaded only by the far cable's e-marker Ra), the device toggles alone on the other pin. Fix:
  flip one cable. The firmware shows "CC CROSSED / Flip a cable?" (7d1ae17), hardware check pending.
- A dual-role phone alone on the K2 (Pixel, OnePlus) toggles Rp / open about every 100 ms; the K2 reads "Dual-role port"
  (verified be71f10).

### Sink (phone) behaviour, not charger quirks (2026-11-10)
- Recovery after a Hard Reset is phone-dependent: after an inline K2 lab Hard Reset (`pd reset --inline --confirm`,
  e12dcee) a Pixel re-requested 9 V by itself within ~1.5 s (Anker Prime 100W); a OnePlus 15 stayed on PDO 1 5 V after a
  charger-side Hard Reset the night before until a full unplug.
- The OnePlus 15 took only PDO 1 (5 V 3 A) on 2026-11-10 behind or directly on the Anker Prime 100W and the CUKTECH,
  where it had taken PPS 9 V before: a phone-side state, not a charger finding.
