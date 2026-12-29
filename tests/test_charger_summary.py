# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import charger_summary  # noqa: E402

RUN3 = json.loads((Path(__file__).parent / "fixtures" / "charger_run3_baseus.json").read_text())


def test_run3_compact_lines():
    text = charger_summary.summarize(RUN3)
    # the never-offered EPR / AVS placeholders are no skip (the device's Results header leaves them out): 19 - 3
    assert "11 pass, 2 fail, 16 skip" in text
    assert "- PD: 5V 3A, 9V 3A, 12V 3A, 15V 3A, 20V 3.35A, all pass" in text
    assert "- PPS 5-11V 5A: 5V ✓, 5→8V ✓, 8→11V ✓, 11→8V ✗ aborted at 9.19 V, 8→5V skipped" in text
    assert "- PPS 5-21V 3.2A: 5V ✓, 5→13V ✓, 13→21V ✓, 21→13V ✗ aborted at 15.69 V, 13→5V skipped" in text
    assert "- QC2, QC3, QC3+: skipped, PD active: use QC port" in text
    assert "- Not advertised: EPR fixed, SPR AVS, EPR AVS" in text


def test_empty_run():
    assert "0 pass, 0 fail, 0 skip" in charger_summary.summarize(
        {"run_id": 0, "state": "idle", "reason": "none", "evidence": {}, "steps": []})


def _skip_run(protocols, reason="PD active: use QC port"):
    steps = [{"protocol": p, "pos": 0, "result": "skip", "reason": reason, "detail_reason": "none", "target_mv": 5000,
              "measured_mv": 0, "continuous": False, "raw_pdo": 0} for p in protocols]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_light_run_levels_nobody_asked_are_skipped():
    # User 2026-12-23: a level that was not run is skipped, whatever the reason; only a PD offer a Light run listed is named apart.
    def step(protocol, mv, result, reason="none"):
        return {"protocol": protocol, "pos": 1 if protocol.startswith("pd") else 0, "result": result, "reason": reason, "detail_reason": "none",
                "detail": 0, "target_mv": mv, "measured_mv": mv if result == "pass" else 0, "request_ma": 2250, "continuous": False, "raw_pdo": 0}
    run = {"run_id": 3, "state": "done", "reason": "none", "evidence": {}, "level": "light", "steps": [
        step("pd3x-fixed", 9000, "skip", "advertised"), step("qc3", 5000, "pass"), step("qc3", 9000, "skip", "light run: not asked"),
        step("scp", 10000, "skip", "advertised"), step("scp", 12000, "skip", "advertised")]}
    text = charger_summary.summarize(run)
    assert "1 pass, 0 fail, 3 skip, 1 advertised, not asked (Light run)" in text, text
    assert "9V advertised" in text or "advertised, not asked" in text
    assert "- QC3: 5V ✓, 9V skipped" in text, text
    assert "- SCP: skipped, light run: not asked" in text, text


def test_vendor_protocols_have_friendly_names():
    protos = ["vooc-5v-handshake", "svooc-5v-handshake", "svooc65-5v-handshake", "ufcs", "vivo"]
    text = charger_summary.summarize(_skip_run(protos))
    assert "- UFCS, VOOC, VIVO: skipped, PD active: use QC port" in text   # the VOOC family is one word, never three versions; display order
    for raw in protos:
        assert raw not in text


def test_vendor_protocol_pass_rows_use_friendly_names():
    steps = [{"protocol": "vivo", "pos": 0, "result": "pass", "reason": "none", "detail_reason": "none",
              "target_mv": mv, "measured_mv": mv, "continuous": False, "raw_pdo": 0} for mv in (5000, 9000)]
    text = charger_summary.summarize({"run_id": 2, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "- VIVO: 5V, 9V, all pass" in text


def test_svooc_ident_and_ceiling_lines():
    run = _skip_run([])
    # Light / Medium: the detection's ident only (the stage did not run)
    run["svooc"] = {"mode": "off", "end": "not run", "text": "-", "ident": 0xAC}
    text = charger_summary.summarize(run)
    assert "- VOOC family ident 0xAC" in text
    assert "SVOOC ceiling" not in text
    # Deep: the stage's words as the K2's Results row reads them
    run["svooc"] = {"mode": "on", "end": "stopped", "text": "stopped at 3.3s, <=11.0V, 10.9A 120W claimed", "ident": 0xAC}
    text = charger_summary.summarize(run)
    assert "- SVOOC ceiling: stopped at 3.3s, <=11.0V, 10.9A 120W claimed (protocol read, no load)" in text
    # the OPPO test: the cable and the unanswered challenges lead, the stage's words follow in the same line
    run["svooc"] = {"mode": "on", "end": "stopped", "ident": 0xAC, "text": "stopped at 3.3s, <=11.0V, 10.9A 120W claimed",
                    "oppo": {"cable": True, "auth": 2, "text": "cable presented, auth unanswered (2), stopped at 3.3s, <=11.0V, 10.9A 120W claimed"}}
    text = charger_summary.summarize(run)
    assert "- OPPO test: cable presented, auth unanswered (2), stopped at 3.3s, <=11.0V, 10.9A 120W claimed (protocol read, no load)" in text
    assert "SVOOC ceiling" not in text
    # a charger that never spoke VOOC (no ident, no challenge, no stage) shows no OPPO line
    run["svooc"] = {"mode": "on", "end": "not run", "ident": 0, "text": "-", "oppo": {"cable": True, "auth": 0, "text": "cable presented, auth unanswered (0)"}}
    assert "OPPO" not in charger_summary.summarize(run)
    # nothing heard and nothing run (or firmware without the readout): no line
    run["svooc"] = {"mode": "off", "end": "not run", "text": "-", "ident": 0}
    assert "VOOC" not in charger_summary.summarize(run)
    run.pop("svooc")
    assert "VOOC" not in charger_summary.summarize(run)


def _vooc_run(detail="detected", svooc=None):
    steps = [{"protocol": p, "pos": 0, "result": "pass", "reason": "none", "detail_reason": detail, "target_mv": 5000,
              "measured_mv": 5000, "continuous": False, "raw_pdo": 0}
             for p in ("vooc-5v-handshake", "svooc-5v-handshake", "svooc65-5v-handshake")]
    run = {"run_id": 3, "state": "done", "reason": "none", "evidence": {}, "steps": steps}
    if svooc:
        run["svooc"] = svooc
    return run


def test_the_vooc_family_reads_as_watts_levels():
    # Medium: the detection alone, every level not tested; never "SVOOC 65W" for a unit that only answered at 5 V
    text = charger_summary.summarize(_vooc_run())
    assert "- VOOC: ✓ detected" in text
    assert ("- VOOC levels: VOOC 20W not tested, SVOOC 50W not tested, SVOOC 65W not tested, SVOOC 100W not tested, "
            "SVOOC 120W not tested (claimed = the protocol's ask, no load)") in text
    assert "SVOOC65" not in text and "- SVOOC" not in text
    # A level's watts only ever come from the levels line, never as a unit's name
    assert all(ln.startswith("- VOOC levels: ") for ln in text.splitlines() if "65W" in ln)
    assert set(charger_summary.PROTO_NAMES[p] for p in charger_summary.VOOC_FAMILY) == {"VOOC"}
    # Deep, the hardware ceiling (k2_remote.charger_svooc_cap's dict): every SuperVOOC level claimed
    sv = {"mode": "on", "end": "stopped", "ceiling": {"word": 0x06D, "ma": 10900}, "vmax_mv": 11020,
          "text": "stopped at 3.3s, <=11.0V, 10.9A 120W claimed", "ident": 0xAC}
    text = charger_summary.summarize(_vooc_run(svooc=sv))
    assert "SVOOC 65W claimed, SVOOC 100W claimed, SVOOC 120W claimed" in text
    assert "VOOC 20W not tested" in text
    # A ladder that stood at 6.3 A (69 W): the levels above it not reached
    sv = dict(sv, end="judged", ceiling={"word": 0x03F, "ma": 6300}, vmax_mv=11000)
    assert "SVOOC 65W claimed, SVOOC 100W not reached, SVOOC 120W not reached" in charger_summary.summarize(_vooc_run(svooc=sv))


def test_a_vooc_family_line_names_no_5v_level():
    # The K2 asks the family for no voltage (detection only): the line never reads "5V"; the measured volts stay
    run = _vooc_run()
    run["steps"][0].update(result="fail", reason="request failed", detail_reason="no answer")
    for s in run["steps"][1:]:
        s.update(result="skip", reason="request failed", detail_reason="no answer")
    assert "- VOOC: ✗ no answer at 5.00 V" in charger_summary.summarize(run)


def test_a_skipped_sibling_says_the_engine_words_not_request_failed():
    # The Baseus Deep run: VOOC read "no answer", its siblings were skipped with the same detail under the bare reason.
    def row(p, res):
        return {"protocol": p, "pos": 0, "result": res, "reason": "request failed", "detail": 13,
                "detail_reason": "no answer", "target_mv": 5000, "measured_mv": 5000, "continuous": False, "raw_pdo": 0}
    run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [
        row("vooc-5v-handshake", "skip"), row("svooc-5v-handshake", "skip"), row("svooc65-5v-handshake", "skip")]}
    text = charger_summary.summarize(run)
    assert "request failed" not in text and "no answer to either wake, unloaded" in text
    # the siblings alone (the family's first row not in the run): the skip list names the engine's words
    run["steps"] = run["steps"][1:]
    text = charger_summary.summarize(run)
    assert "request failed" not in text and "VOOC: skipped, no answer to either wake, unloaded" in text
    # the same for a unit that is not in the family
    run["steps"] = [dict(row("scp", "skip"), detail_reason="acked, no change", detail=16)]
    text = charger_summary.summarize(run)
    assert "request failed" not in text and "SCP: skipped, acked, no change" in text
    # FH22 USB-A, 1.4.2-115-55e57bff: the mixed line names why each raise was skipped
    def scp(mv, res, why, detail):
        return {"protocol": "scp", "pos": 0, "result": res, "reason": "request failed" if res == "skip" else "none", "detail": detail,
                "detail_reason": why, "target_mv": mv, "measured_mv": 5008, "continuous": False, "raw_pdo": 0}
    run["steps"] = [scp(5000, "pass", "detected", 15), scp(10000, "skip", "set not taken", 17), scp(12000, "skip", "set not taken", 17),
                    scp(4500, "skip", "set not taken", 17), scp(5000, "pass", "none", 0)]
    text = charger_summary.summarize(run)
    assert text.count("skipped: set not taken") == 3 and "✗" not in text, text
    # an SCP set the adapter's readback never showed (FH22 USB-A): a skip with the engine's word, no fail
    run["steps"] = [dict(row("scp", "skip"), detail_reason="set not taken", detail=17)]
    text = charger_summary.summarize(run)
    assert "SCP: skipped, set not taken" in text and "✗" not in text


def test_open_dpdm_lines_say_the_one_cause():
    # Every D+/D- unit skipped under one reason: the summary names both causes once, not a skip line per unit.
    def row(p, res, why):
        return {"protocol": p, "pos": 0, "result": res, "reason": why, "detail": 0, "detail_reason": "none",
                "target_mv": 5000, "measured_mv": 5000, "continuous": False, "raw_pdo": 0}
    open_why = "D+/D- open: flip or data cable"
    run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {"dpdm": "open"}, "steps": [
        row("qc2-5v", "skip", open_why), row("qc3-5v", "skip", open_why), row("ufcs-5v", "skip", open_why)]}
    text = charger_summary.summarize(run)
    assert "- D+/D- open, flip the plug or use a data cable: " in text and "not run" in text
    assert "skipped" not in text and "request failed" not in text


def test_scp_and_ufcs_rows_read_watts():
    steps = [{"protocol": "scp", "pos": 0, "result": "pass", "reason": "none", "detail_reason": "none", "target_mv": mv,
              "measured_mv": mv, "continuous": False, "raw_pdo": 0, "request_ma": ma} for mv, ma in ((5000, 0), (10000, 2250))]
    text = charger_summary.summarize({"run_id": 4, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "- SCP: 5V, 10V 22.5W, all pass" in text


def test_scp_sweep_row_reads_its_range():
    # FH22 USB-A deep run, 1.4.2-181-6debcb6c: the sweep row read "12V 36W"
    def scp(mv, ma, **kw):
        return dict({"protocol": "scp", "pos": 0, "result": "pass", "reason": "none", "detail_reason": "none", "target_mv": mv,
                     "measured_mv": mv, "continuous": False, "raw_pdo": 0, "request_ma": ma, "detail": 0}, **kw)
    steps = [scp(10000, 2250), scp(12000, 3000, sweep=True, detail=161, raw_pdo=12000 << 16 | 4500, detail_reason="deep sweep (76 points)")]
    text = charger_summary.summarize({"run_id": 4, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "- SCP: 10V 22.5W, sweep 4.5-12V, all pass" in text and "36W" not in text


def test_card_summary_folds_the_vooc_family_into_one_line_and_its_levels():
    card = _card({"VOOC": {"verdict": "pass", "max_mv": 5000, "why": "detected"},
                  "SVOOC": {"verdict": "pass", "max_mv": 5000, "why": "detected"},
                  "SVOOC65": {"verdict": "pass", "max_mv": 5000, "why": "detected"}})
    card["deep"] = {"svooc": {"end": "time cap", "asks": 4, "ceiling_ma": 10900, "vmax_mv": 11000, "stop_ms": 3300}}
    text = charger_summary.summarize_card(card)
    assert "- VOOC: ✓ detected" in text
    assert "SVOOC 120W claimed" in text
    assert "SVOOC65" not in text
    silent = _card({n: {"verdict": "skip", "reason": "PD active: use QC port"} for n in ("VOOC", "SVOOC", "SVOOC65")})
    assert "- VOOC: skipped, PD active: use QC port" in charger_summary.summarize_card(silent)
    failed = _card({"VOOC": {"verdict": "fail", "fail_mv": 5000, "reason": "request failed", "why": "overvoltage"}})
    assert "- VOOC: ✗ overvoltage" in charger_summary.summarize_card(failed)   # never "✗ 5 V"


def test_card_summary_names_the_scp_sweep_and_its_untaken_setpoints():
    card = _card({"SCP": {"verdict": "pass", "max_mv": 11000, "why": ""}})
    card["deep"] = {"graphs": [{"range": 4, "alg": "Scp", "lo_mv": 4500, "n": 66, "step_mv": 100, "unit_mv": 4, "buckets": [], "untaken": 5}]}
    assert "- SCP sweep 4.5-11 V, 5 set not taken" in charger_summary.summarize_card(card)
    card["deep"]["graphs"][0]["untaken"] = 0
    text = charger_summary.summarize_card(card)
    assert "- SCP sweep 4.5-11 V" in text and "not taken" not in text


def test_card_summary():
    import report_card
    fix = Path(__file__).parent / "fixtures" / "report_card_sample.hex"
    text = charger_summary.summarize_card(report_card.decode(bytes.fromhex(fix.read_text().strip())))
    assert "Card 3 · Desk 65W · 5 PDOs · 2 runs · " in text.splitlines()[0]
    assert "1 pass, 2 fail, 1 skip of 4 groups · Complete" in text
    assert "Handover: fell back after 1.5 s" in text
    assert "- PD: ✓ up to 20 V" in text
    assert "- QC2: skipped, not advertised" in text
    assert "- AFC: ✓ up to 9 V, ✗ 12 V (no response)" in text
    assert "- SCP: ✗ no power monitor" in text      # no passing step, no failing target kept: the cause only
    assert "detail" not in text
    assert "- PPS 3.3-21V: ✗ at 15 V, reached 13 V" in text


def test_card_summary_folds_skips_and_lists_each_range():
    card = {"no": 1, "name": "", "pdos": 7, "runs": 1, "vid": 1, "pid": 2, "fw": "0", "state": "Complete", "reason": "",
            "fp": "1", "boots": 1, "uptime_s": 1, "handover": "not tried", "handover_ms": 0,
            "groups": {"PD": {"verdict": "pass", "max_mv": 19951},
                       "QC2": {"verdict": "skip", "reason": "PD active: use QC port"},
                       "QC3": {"verdict": "skip", "reason": "PD active: use QC port"}},
            "ranges": [{"alg": "PPS (PD3.x)", "lo_mv": 5000, "hi_mv": 11000, "max_mv": 11000, "fail_mv": 0},
                       {"alg": "PPS (PD3.x)", "lo_mv": 5000, "hi_mv": 21000, "max_mv": 21000, "fail_mv": 0}]}
    text = charger_summary.summarize_card(card)
    assert "- PD: ✓ up to 19.951 V" in text
    assert "- QC2, QC3: skipped, PD active: use QC port" in text
    assert "- PPS 5-11V: ✓ whole range" in text
    assert "- PPS 5-21V: ✓ whole range" in text


def _card(groups):
    return {"no": 1, "name": "Baseus", "pdos": 7, "runs": 1, "vid": 1, "pid": 2, "fw": "0", "state": "Complete", "reason": "",
            "fp": "1", "boots": 1, "uptime_s": 1, "handover": "not tried", "handover_ms": 0, "groups": groups, "ranges": []}


def test_card_summary_names_the_passing_ceiling_and_the_first_failure():
    # The clean Baseus run: QC2 5/9/12 pass and 20 fails, AFC 9 passes and 12 fails, VIVO only 5 passes.
    text = charger_summary.summarize_card(_card({
        "QC2": {"verdict": "fail", "max_mv": 12000, "fail_mv": 20000, "reason": "request failed", "detail": 8,
                "why": "voltage not reached"},
        "AFC": {"verdict": "fail", "max_mv": 9000, "fail_mv": 12000, "reason": "request failed", "detail": 7,
                "why": "no response"},
        "VIVO": {"verdict": "fail", "max_mv": 5000, "fail_mv": 9000, "reason": "request failed", "detail": 7,
                 "why": "no response"},
        "SCP": {"verdict": "fail", "fail_mv": 5000, "reason": "timeout"},
        "VOOC": {"verdict": "pass", "max_mv": 5000}}))
    assert "- QC2: ✓ up to 12 V, ✗ 20 V (voltage not reached)" in text
    assert "- AFC: ✓ up to 9 V, ✗ 12 V (no response)" in text
    assert "- VIVO: 5 V only, ✗ 9 V (no response)" in text
    assert "- SCP: ✗ 5 V (timeout)" in text            # a pure failure still names the target and a readable cause
    assert "- VOOC: ✓\n" in text + "\n" and "VOOC: ✓ 5 V" not in text   # no level asked: the family never reads "5 V"
    assert "detail" not in text


def test_card_summary_of_a_card_without_failing_targets():
    # A card written before format 1 has the cause but no failing target.
    text = charger_summary.summarize_card(_card({"QC2": {"verdict": "fail", "max_mv": 12000, "reason": "request failed",
                                                          "detail": 8, "why": "voltage not reached"}}))
    assert "- QC2: ✓ up to 12 V, ✗ voltage not reached" in text


def test_run_header_names_the_cable_identity_of_the_dialog():
    run = {"run_id": 2, "state": "done", "reason": "none", "evidence": {"spoof_on": True}, "steps": []}
    assert "SPOOF ON" in charger_summary.summarize(run).splitlines()[0]          # armed by hand, identity unknown
    run["cable_identity"] = {"run": "builtin", "run_name": "EPR 50V 5A"}
    head = charger_summary.summarize(run).splitlines()[0]
    assert head.endswith(" · SPOOF: EPR 50V 5A") and "SPOOF ON" not in head
    run["cable_identity"] = {"run": "off", "run_name": ""}                        # the dialog said OFF
    assert "SPOOF" not in charger_summary.summarize({**run, "evidence": {}}).splitlines()[0]


def test_run_header_says_the_identity_went_on_a_one_wire_cable():
    # pattern ra-on-the-cable-cc (user 2026-12-17): the run dropped its picked identity; the run guard reads 5 (bit 7: started anyway)
    run = {"run_id": 3, "state": "done", "reason": "none", "steps": [], "run_guard": 0x85,
           "evidence": {"physical_cable": {"max_mv": 20000, "max_ma": 3000, "observed": 0}},
           "cable_identity": {"run": "builtin", "run_name": "Xiaomi 6A"}}
    head = charger_summary.summarize(run).splitlines()[0]
    assert head.endswith(" · SPOOF off: one-wire cable") and "Xiaomi 6A" not in head
    assert "cable one-wire, not readable" in head
    assert len("SPOOF off: one-wire cable") <= 30
    run["run_guard"] = 0x83                                                       # a cable reading, identity kept
    assert charger_summary.summarize(run).splitlines()[0].endswith(" · SPOOF: Xiaomi 6A")


def _fixed_pdo(ma, mv=20000):
    return (mv // 50) << 10 | ma // 10          # a fixed supply PDO: 50 mV and 10 mA units


def test_run_header_cable_wording_follows_the_source_offers():
    def head(cable, offers=()):
        steps = [{"protocol": "pd", "pos": i, "result": "pass", "reason": "none", "detail_reason": "none",
                  "target_mv": 20000, "measured_mv": 20000, "continuous": False, "raw_pdo": _fixed_pdo(ma)}
                 for i, ma in enumerate(offers)]
        run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {"physical_cable": cable}, "steps": steps}
        return charger_summary.summarize(run).splitlines()[0]
    assert "cable not read, default limit 20 V/3 A" in head({"max_mv": 20000, "max_ma": 3000, "observed": 0})
    assert "cable not read; source offers 5 A" in head({"max_mv": 20000, "max_ma": 5000, "observed": 0}, (3000, 5000))
    # The firmware assumes a 5 A cable once a source offers more than 3 A: the header names the real offer, not that limit.
    h = head({"max_mv": 20000, "max_ma": 5000, "observed": 0}, (3000, 3250))
    assert "cable not read; source offers 3.25 A" in h and "offers 5 A" not in h
    # No offer in the steps (an empty run): the assumed limit is named as such, never as an offer.
    assert "cable not read, default limit 20 V/5 A" in head({"max_mv": 20000, "max_ma": 5000, "observed": 0})
    assert "cable 20 V/5 A" in head({"max_mv": 20000, "max_ma": 5000, "observed": 1})
    assert "default limit 50 V/5 A" in head({"max_mv": 50000, "max_ma": 5000, "observed": 0})   # EPR-proven, old wording


def test_card_header_names_the_spoofed_cable_identity():
    card = _card({"PD": {"verdict": "pass", "max_mv": 20000}})
    assert "SPOOF" not in charger_summary.summarize_card(card).splitlines()[0]
    card["cable"] = {"seq": 1, "vid": 0x2B01, "pid": 0x1234, "max_mv": 50000, "max_ma": 5000, "kind": 1, "observed": 0, "spoofed": 1}
    assert charger_summary.summarize_card(card).splitlines()[0].endswith(" · SPOOF: EPR 50V 5A")
    for kind, name in ((2, "Xiaomi 6A"), (3, "OnePlus 100W"), (4, "OnePlus 100W")):   # kind 3 = an older card, the retired mag id
        card["cable"]["kind"] = kind
        assert charger_summary.summarize_card(card).splitlines()[0].endswith(f" · SPOOF: {name}")
    card["cable"]["kind"] = 0
    assert charger_summary.summarize_card(card).splitlines()[0].endswith(" · SPOOF: clone 2B01:1234")
    card["cable"]["spoofed"] = 0                                                   # a physical e-marker only
    assert "SPOOF" not in charger_summary.summarize_card(card).splitlines()[0]
    card["cable"]["guard"] = "one-wire"                                            # the run dropped its identity (ra-on-the-cable-cc)
    assert charger_summary.summarize_card(card).splitlines()[0].endswith(" · SPOOF off: one-wire cable")


def test_card_header_says_when_the_charger_powered_the_k2():
    card = _card({"PD": {"verdict": "pass", "max_mv": 20000}})
    assert "self-powered" not in charger_summary.summarize_card(card).splitlines()[0]
    card["cable"] = {"seq": 0, "vid": 0, "pid": 0, "max_mv": 0, "max_ma": 0, "kind": 0, "observed": 0, "spoofed": 0}
    assert "self-powered" not in charger_summary.summarize_card(card).splitlines()[0]
    card["cable"]["self_powered"] = 1
    assert charger_summary.summarize_card(card).splitlines()[0].endswith(" · self-powered")
    card["cable"].update({"spoofed": 1, "kind": 1})                                 # both: the spoof suffix first
    assert charger_summary.summarize_card(card).splitlines()[0].endswith(" · SPOOF: EPR 50V 5A · self-powered")


def _epr_rows(attempts_36):
    rows = [{"protocol": "epr-fixed", "pos": 8, "result": "pass", "reason": "none", "detail_reason": "none",
             "target_mv": 28000, "measured_mv": 28000, "continuous": False, "raw_pdo": 0},
            {"protocol": "epr-fixed", "pos": 9, "result": "pass", "reason": "none", "detail_reason": "none",
             "target_mv": 36000, "measured_mv": 36010, "continuous": False, "raw_pdo": 0, "attempts": attempts_36}]
    return {"run_id": 7, "state": "done", "reason": "none", "evidence": {}, "steps": rows}


def test_a_row_that_passed_on_a_retry_says_so():
    # the firmware counts the first attempt too: 3 attempts = "retry 2" (pattern epr-entry-hard-reset)
    text = charger_summary.summarize(_epr_rows(3))
    assert "36V passed on retry 2" in text
    assert "28V passed on retry" not in text


def test_a_first_try_pass_has_no_retry_note():
    assert "retry" not in charger_summary.summarize(_epr_rows(0))
    assert "retry" not in charger_summary.summarize(_epr_rows(1))


def test_a_folded_row_is_a_caution_not_a_pass():
    # a pass whose reason is "output folds back" (Reason::Folded): counted apart from the passes, named with the level it measured
    run = _epr_rows(0)
    run["steps"][1].update(reason="output folds back", measured_mv=34010)
    text = charger_summary.summarize(run)
    assert text.splitlines()[1].startswith("1 pass, 1 caution, 0 fail, 0 skip")
    assert "36V ⚠ folds to 34V" in text
    assert "all pass" not in text   # the group no longer collapses into the all-pass line
    run["steps"][1]["sweep"] = True   # a sweep row has no single level of its own
    assert "⚠ folds back" in charger_summary.summarize(run)
    assert "caution" not in charger_summary.summarize(_epr_rows(0))   # a clean run keeps the old header


def test_a_dip_is_a_caution():
    # Reason::Dips: a sweep row whose output dipped at one point and climbed back, worded as the device's detail_name ("dips")
    run = _epr_rows(0)
    run["steps"][1].update(reason="output dips", sweep=True)
    text = charger_summary.summarize(run)
    assert text.splitlines()[1].startswith("1 pass, 1 caution, 0 fail, 0 skip")
    assert "⚠ dips" in text


def test_a_step_walk_miss_and_a_transition_flag_are_cautions():
    # Reason::StepResolution (detail = the measured move) and Reason::ProgCheck (detail = flag bits, words in detail_reason): a pass the
    # run counts apart, worded as the device's caution_text does
    run = _epr_rows(0)
    run["steps"][0].update(reason="step resolution", detail=98, protocol="pps", target_mv=5000, measured_mv=5100)
    run["steps"][1].update(reason="transition check", detail=3, detail_reason="overshoot, slow rise", protocol="pps")
    text = charger_summary.summarize(run)
    assert text.splitlines()[1].startswith("0 pass, 2 caution, 0 fail, 0 skip")
    assert "⚠ steps 100mV, not 20mV" in text
    assert "⚠ overshoot, slow rise" in text
    run["steps"][0].update(detail=0, protocol="spr-avs")
    assert "⚠ steps ignored" in charger_summary.summarize(run)
    run["steps"][0].update(detail=60)
    assert "⚠ steps 60mV, not 100mV" in charger_summary.summarize(run)
    run["steps"][0].update(detail=213, protocol="qc3+")   # user 2026-12-17: a QC3+ charger moving in ~200 mV steps
    assert "⚠ steps 210mV, not 20mV" in charger_summary.summarize(run)


def test_a_qc3_floor_is_a_caution_with_the_swept_range():
    # Reason::QcFloor (user 2026-12-15): the QC3 sweep moved up to the charger's 5 V floor; its range word starts there, a caution
    steps = [{"protocol": "qc3", "pos": 0, "result": "pass", "reason": "none", "detail_reason": "none", "target_mv": 5000,
              "measured_mv": 5000, "continuous": True, "raw_pdo": 0, "attempts": 1},
             {"protocol": "qc3", "pos": 0, "result": "pass", "reason": "floor above QC3 min", "detail_reason": "deep sweep (0 points)",
              "target_mv": 5000, "measured_mv": 0, "continuous": True, "raw_pdo": (12000 << 16) | 5000, "attempts": 1, "sweep": True,
              "detail": 161}]
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "sweep 5-12V ⚠ floor 5.0V (QC3 allows 3.6V)" in text, text
    assert "1 caution" in text
    # Reason::ScpFloor (user 2026-12-17): the SCP sweep's first point taken read 4.0 V over a listed 3.4 V; its range word starts there
    steps[1].update(protocol="scp", reason="floor above SCP min", raw_pdo=(20000 << 16) | 4000, target_mv=3400)   # mv = the listed min
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "⚠ floor 4.0V, min 3.4V" in text, text


def test_a_qc3_sweep_that_stops_short_is_a_caution_with_the_level_reached():
    # A QC3 sweep that stopped below its top passes with "capped below target"; a FAIL with that reason stays capped
    step = {"protocol": "qc3", "pos": 0, "result": "pass", "reason": "capped below target", "detail_reason": "deep sweep",
            "target_mv": 13600, "measured_mv": 13560, "continuous": True, "raw_pdo": (20000 << 16) | 3600, "attempts": 1,
            "sweep": True, "detail": 161}
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [step]})
    assert "⚠ top 13.6V (QC3 allows 20V)" in text, text
    assert "1 caution" in text
    step.update(raw_pdo=(12000 << 16) | 3600, measured_mv=7903)
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [step]})
    assert "⚠ top 7.9V (QC3 allows 12V)" in text, text
    step.update(result="fail")
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [step]})
    assert "allows" not in text and "1 caution" not in text, text


def test_a_dark_charger_says_what_to_do():
    # A dark charger: live (run_selected bit 27) and on the card (handover "dark"); any other handover says nothing
    words = "Charger went dark. Unplug it from the wall for 3 min"
    run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [], "selection": {"dark": True}}
    assert words in charger_summary.summarize(run)
    run["selection"]["dark"] = False
    assert words not in charger_summary.summarize(run)
    import report_card
    fix = Path(__file__).parent / "fixtures" / "report_card_sample.hex"
    card = report_card.decode(bytes.fromhex(fix.read_text().strip()))
    card["handover"] = "dark"
    text = charger_summary.summarize_card(card)
    assert words in text and "Handover:" not in text, text


def test_offered_current_reads_pd_rows_only():
    # OnePlus 120W Deep, 2026-12-15 (1.4.2-1030): 3 A PDOs, a QC3 sweep moved to its 5 V floor (range word 12000 << 16 | 5000). The header read
    # "source offers 9.04 A" (5000 & 0x3FF = 904 as a fixed PDO's current), and 5.28 A from a 3.6-12 V word; the highest offer is 3 A.
    def pd(mv):
        return {"protocol": "pd3x-fixed", "pos": 1, "result": "pass", "reason": "none", "detail_reason": "none", "target_mv": mv,
                "measured_mv": mv, "continuous": False, "raw_pdo": ((mv // 50) << 10) | 300, "attempts": 1}
    def qc3(lo, reason):
        return {"protocol": "qc3", "pos": 0, "result": "pass", "reason": reason, "detail_reason": "deep sweep (0 points)", "target_mv": lo,
                "measured_mv": 0, "continuous": True, "raw_pdo": (12000 << 16) | lo, "attempts": 1, "sweep": True, "detail": 161}
    ev = {"physical_cable": {"observed": False, "max_mv": 20000, "max_ma": 5000}}
    for lo, reason in ((5000, "floor above QC3 min"), (3600, "none")):
        steps = [pd(5000), pd(9000), pd(20000), qc3(lo, reason)]
        head = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": ev, "steps": steps}).splitlines()[0]
        assert "9.04 A" not in head and "5.28 A" not in head, head
        assert "source offers" not in head, head   # 3 A offers: the 5 A limit is no inference from the offer
    steps = [pd(5000), dict(pd(20000), raw_pdo=(400 << 10) | 500), qc3(5000, "floor above QC3 min")]
    head = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": ev, "steps": steps}).splitlines()[0]
    assert "source offers 5 A" in head, head   # a real 5 A PDO still names itself


def _mi_run(*rows):
    """Mi 6 A rows, each (result, reason, detail_reason, target_mv)."""
    steps = [{"result": res, "reason": why, "detail_reason": detail, "measured_mv": mv if res == "pass" else 0, "attempts": 1,
              "protocol": "pd3x-fixed", "pos": 5, "target_mv": mv, "request_ma": 6000, "raw_pdo": 0x641F4, "continuous": False}
             for res, why, detail, mv in rows]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_6a_rows_the_source_did_not_offer_read_not_unlocked():
    locked = ("skip", "not unlocked", "not unlocked (no OEM chain)")
    text = charger_summary.summarize(_mi_run(locked + (11000,), locked + (20000,)))
    # an older firmware's 6 A probe rows (no "mi" key, no chain row): one Xiaomi line, each row with its cause
    assert "- Xiaomi: Mi 66W skipped: not unlocked (no OEM chain), Mi 120W skipped: not unlocked (no OEM chain)" in text
    assert "PPS" not in text


def test_a_mixed_mi_group_names_each_row_and_the_cause():
    text = charger_summary.summarize(_mi_run(("pass", "none", "none", 11000),
                                             ("skip", "not unlocked", "not unlocked (3 A cable)", 20000)))
    assert "- Xiaomi: Mi 66W ✓, Mi 120W skipped: not unlocked (3 A cable)" in text


def test_a_spoofed_5a_identity_is_not_reported_as_a_3a_cable():
    # Spoofed Kowsi 5 A clone on a CUKTECH C1 (2026-11-07): the cause is the vendor not accepting the identity, never the cable.
    locked = ("skip", "not unlocked", "not unlocked (vendor not accepted)")
    text = charger_summary.summarize(_mi_run(locked + (11000,), locked + (20000,)))
    assert "- Xiaomi: Mi 66W skipped: not unlocked (vendor not accepted), Mi 120W skipped: not unlocked (vendor not accepted)" in text
    assert "3 A cable" not in text


def test_a_refused_6a_row_shows_the_cause_the_firmware_classified():
    run = _mi_run(("fail", "request failed", "rejected", 20000))
    run["steps"][0]["hunt"] = {"cause": "apdo-stale", "explanation": "no caps after the auth"}
    assert "Mi 120W ✗ rejected [apdo-stale: no caps after the auth]" in charger_summary.summarize(run)
    del run["steps"][0]["hunt"]
    assert "[apdo-stale" not in charger_summary.summarize(run)


def _qc3p_run(rows):
    """QC3+ rows, each (result, target_mv, reason)."""
    steps = [{"protocol": "qc3+", "pos": 0, "result": res, "reason": why, "detail_reason": "none", "target_mv": mv,
              "measured_mv": mv if res == "pass" else 0, "continuous": False, "raw_pdo": 0, "attempts": 1}
             for res, mv, why in rows]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_a_charger_without_qc3plus_reads_no_qc3plus_not_a_5v_pass():
    # Blade HD: the 5 V baseline passed, the raised rows are skipped "no QC3+ response" (QC3-sized steps / no movement)
    nq = "no QC3+ response"
    text = charger_summary.summarize(_qc3p_run([("pass", 5000, "none"), ("skip", 9000, nq), ("skip", 12000, nq),
                                                ("skip", 9000, nq), ("skip", 5000, nq)]))
    assert "- QC3+: no QC3+ (5V baseline ✓)" in text
    assert "QC3+: 5V ✓" not in text
    assert "skipped" not in text


def test_a_qc3plus_group_that_really_ran_is_unchanged():
    ok = charger_summary.summarize(_qc3p_run([("pass", 5000, "none"), ("pass", 9000, "none"), ("pass", 12000, "none")]))
    assert "- QC3+: 5V, 9V, 12V, all pass" in ok
    bad = charger_summary.summarize(_qc3p_run([("pass", 5000, "none"), ("fail", 9000, "voltage"), ("skip", 12000, "voltage")]))
    assert "- QC3+: 5V ✓, 9V ✗ voltage, 12V skipped" in bad and "no QC3+" not in bad


def test_a_silent_protocol_reads_skipped_no_reply_on_a_card_and_a_run():
    text = charger_summary.summarize_card(_card({"PD": {"verdict": "pass", "max_mv": 20000},
        "AFC": {"verdict": "skip", "reason": "request failed", "detail": 5, "why": "no reply"},
        "VIVO": {"verdict": "skip", "reason": "request failed", "detail": 7, "why": "no reply"}}))
    assert "- AFC, VIVO: skipped, no reply" in text
    assert "request failed" not in text and "no response" not in text
    # a QC / UFCS unit that never answered its first handshake reads the same; a heard one keeps "no handshake"
    text = charger_summary.summarize_card(_card({"PD": {"verdict": "pass", "max_mv": 20000},
        "QC2": {"verdict": "skip", "reason": "request failed", "detail": 6, "why": "no reply"},
        "UFCS": {"verdict": "skip", "reason": "request failed", "detail": 6, "why": "no reply"}}))
    assert "QC2" in text and "UFCS" in text and "skipped, no reply" in text and "no handshake" not in text
    # the run's step rows: every VIVO row skipped under the first row's no-response, none passed
    def row(p, res, mv):
        return {"protocol": p, "pos": 0, "result": res, "reason": "request failed", "detail": 7, "detail_reason": "no response",
                "target_mv": mv, "measured_mv": 0, "continuous": False, "raw_pdo": 0}
    run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": [row("vivo", "skip", 5000), row("vivo", "skip", 9000)]}
    text = charger_summary.summarize(run)
    assert "VIVO: skipped, no reply" in text and "no response" not in text
    # a vivo charger that answered 5 V and then went silent stays a failed unit with the engine's word
    run["steps"] = [dict(row("vivo", "pass", 5000), reason="none", detail=0, detail_reason="none", measured_mv=5000), row("vivo", "fail", 9000)]
    text = charger_summary.summarize(run)
    assert "no reply" not in text and "no response" in text


def test_a_silent_qc_or_ufcs_run_reads_no_reply_per_unit_and_class_b_too():
    def row(p, res, mv, detail=6, why="no handshake"):
        return {"protocol": p, "pos": 0, "result": res, "reason": "request failed", "detail": detail, "detail_reason": why,
                "target_mv": mv, "measured_mv": 0, "continuous": False, "raw_pdo": 0}
    for protos in (("qc2", "qc2b"), ("qc3",), ("qc3+",), ("ufcs",)):
        run = {"run_id": 1, "state": "done", "reason": "none", "evidence": {},
               "steps": [row(p, "skip", 5000 + 1000 * i) for i, p in enumerate(protos)]}
        text = charger_summary.summarize(run)
        assert "skipped, no reply" in text and "no handshake" not in text, protos
    # QC2 heard (5 V passed), then 9 V fails: the engine's word stays
    run["steps"] = [dict(row("qc2", "pass", 5000), reason="none", detail=0, detail_reason="none", measured_mv=5000), row("qc2", "fail", 9000)]
    text = charger_summary.summarize(run)
    assert "no reply" not in text and "no handshake" in text


def test_card_summary_reads_a_qc3plus_skip_as_no_qc3plus():
    text = charger_summary.summarize_card(_card({"PD": {"verdict": "pass", "max_mv": 20000},
                                                 "QC3+": {"verdict": "skip", "reason": "no QC3+ response", "why": "no QC3+"}}))
    assert "- QC3+: no QC3+" in text
    assert "skipped" not in text


class CardSweepSummary(unittest.TestCase):
    """`cards show` must print a v10 card's deep-sweep summary on the range line (ranges[i].sweep, decoded by
    tools/report_card.py), in the same words the results page uses ("sweep peak ... at ..., folds back to ...")."""

    def test_a_range_with_a_sweep_block_prints_the_sweep_summary(self):
        card = _card({})
        card["ranges"] = [
            {"alg": "PPS (PD3.x)", "lo_mv": 3300, "hi_mv": 21000, "max_mv": 21000, "fail_mv": 0,
             "sweep": {"min_mv": -40, "max_mv": 25, "worst_mv": -40, "worst_at_mv": 20000,
                       "peak_mv": 21000, "peak_at_mv": 21000, "fold_mv": 19420, "fold_from_mv": 20000}},
            {"alg": "PPS (PD3.x)", "lo_mv": 3300, "hi_mv": 11000, "max_mv": 11000, "fail_mv": 0},
        ]
        text = charger_summary.summarize_card(card)
        # a fold on a range that failed nothing is a caution: the note replaces the tick and the fold-back clause
        self.assertIn("- PPS 3.3-21V: ⚠ folds to 19.4V above 19.9V, sweep peak 21.0 V at 21.0 V", text)
        self.assertNotIn("folds back", text)
        self.assertIn("- PPS 3.3-11V: ✓ whole range", text)
        self.assertNotIn("sweep", text.splitlines()[-1])   # a range without a sweep block stays clean

    def test_a_failing_range_keeps_its_fold_back_clause(self):
        card = _card({})
        card["ranges"] = [
            {"alg": "PPS (PD3.x)", "lo_mv": 3300, "hi_mv": 21000, "max_mv": 13000, "fail_mv": 15000,
             "sweep": {"min_mv": 0, "max_mv": 10, "worst_mv": -30, "worst_at_mv": 9000, "peak_mv": 13000, "peak_at_mv": 13000,
                       "fold_mv": 9000, "fold_from_mv": 14000}},
        ]
        text = charger_summary.summarize_card(card)
        self.assertIn("✗ at 15 V", text)   # a failure outranks the caution: the fold stays in the sweep clause, no warning
        self.assertNotIn("⚠", text)
        self.assertIn("folds back to 9.0 V from 14.0 V", text)

    def test_a_failing_range_carries_the_sweep_after_its_verdict(self):
        card = _card({})
        card["ranges"] = [
            {"alg": "PPS (PD3.x)", "lo_mv": 3300, "hi_mv": 21000, "max_mv": 13000, "fail_mv": 15000,
             "sweep": {"min_mv": 0, "max_mv": 10, "worst_mv": -30, "worst_at_mv": 9000,
                       "peak_mv": 13000, "peak_at_mv": 13000}},
        ]
        text = charger_summary.summarize_card(card)
        self.assertIn("- PPS 3.3-21V: ✗ at 15 V, reached 13 V, sweep peak 13.0 V at 13.0 V", text)


class CardVerdictLineIsLabelled(unittest.TestCase):
    """Row B item 4 host side: a card's header counts group verdicts, the run summary counts steps -
    the card line says "of N groups" (mirrors report_card_json.cpp render_summary), so the two agree."""

    def test_verdict_line_says_of_groups(self):
        card = _card({"PD": {"verdict": "pass", "max_mv": 20000},
                      "QC2": {"verdict": "fail", "max_mv": 9000, "fail_mv": 12000, "reason": "request failed"},
                      "QC3": {"verdict": "skip", "reason": "not advertised"},
                      "AFC": {"verdict": "skip", "reason": "not advertised"}})
        text = charger_summary.summarize_card(card)
        self.assertIn("1 pass, 1 fail, 2 skip of 4 groups · Complete", text)


def _light_step(proto, pos, mv, result, reason="none", raw_pdo=0):
    return {"protocol": proto, "pos": pos, "result": result, "reason": reason, "detail_reason": "none",
            "target_mv": mv, "measured_mv": mv if result == "pass" else 0, "continuous": False, "raw_pdo": raw_pdo}


def test_a_light_run_counts_what_it_did_not_ask_apart_from_the_skips():
    # A Light run asks for 5 V only: the PD 9 V row is "advertised" and named apart, the QC2 and AFC 9 V levels nobody asked are
    # skips (user 2026-12-23).
    steps = [_light_step("pd3x-fixed", 1, 5000, "pass", raw_pdo=_fixed_pdo(3000, 5000)),
             _light_step("pd3x-fixed", 2, 9000, "skip", "advertised", raw_pdo=_fixed_pdo(3000, 9000)),
             _light_step("qc2", 0, 5000, "pass"),
             _light_step("qc2", 0, 9000, "skip", "light run: not asked"),
             _light_step("afc", 0, 9000, "skip", "light run: not asked")]
    text = charger_summary.summarize({"run_id": 3, "state": "done", "reason": "none", "evidence": {}, "steps": steps,
                                      "level": "light"})
    assert "2 pass, 0 fail, 2 skip, 1 advertised, not asked (Light run) · done" in text
    assert "- PD: 5V 3A ✓, 9V 3A advertised" in text
    assert "- QC2: 5V ✓, 9V skipped" in text
    assert "Scope: Light run, nothing asked above 5 V, no load" in text
    assert "- AFC: skipped, light run: not asked" in text
    # a results export (k2_remote charger-test results --out) carries the run's level in selection.run_level
    run = {"run_id": 3, "state": "done", "reason": "none", "evidence": {}, "steps": steps,
           "selection": {"run_level": "light", "level": "medium"}}
    assert "Scope: Light run" in charger_summary.summarize(run)
    run["selection"]["run_level"] = "medium"
    assert "Scope: negotiation" in charger_summary.summarize(run)


def test_a_light_card_reads_detected_and_advertised_never_a_tick():
    card = _card({"PD": {"verdict": "pass", "max_mv": 5000}, "QC2": {"verdict": "pass", "max_mv": 5000},
                  "AFC": {"verdict": "skip", "reason": "light run: not asked"}})
    card["level"] = "light"
    card["ranges"] = [{"alg": "PPS (PD3.x)", "lo_mv": 3300, "hi_mv": 11000, "max_mv": 0, "fail_mv": 0}]
    text = charger_summary.summarize_card(card)
    assert "2 detected, 0 fail, 1 skip of 3 groups" in text
    assert "- PD: ✓ advertised" in text and "- QC2: detected" in text   # PD is green ("we have it"), a legacy group is only detected
    assert "- PPS 3.3-11V: ✓ advertised" in text
    assert "- QC2: ✓" not in text
    card.pop("level")   # the same card at Medium keeps its ticks
    assert "- QC2: ✓ 5 V only" in charger_summary.summarize_card(card)


def _xiaomi_run(code, *modes):
    """A run of the unified Xiaomi unit: the chain row (detail = the chain code) and its modes, each (result, reason, mv, ma, raw)."""
    base = {"detail_reason": "none", "attempts": 1, "continuous": False, "mi": True, "pos": 0}
    chain = dict(base, result="pass" if code in (20, 21) else "skip", reason="none" if code in (20, 21) else "Xiaomi chain",
                 protocol="pd3x-fixed", target_mv=0, request_ma=0, measured_mv=0, raw_pdo=0, detail=code)
    steps = [chain] + [dict(base, result=res, reason=why, protocol="pps", pos=6, target_mv=mv, request_ma=ma, raw_pdo=raw,
                            measured_mv=mv if res == "pass" else 0, detail=0) for res, why, mv, ma, raw in modes]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_the_xiaomi_unit_is_one_line_with_the_chain_outcome():
    # a) the 20K bank: PPS 5-11V 3A -> 5A, tested at its new level
    text = charger_summary.summarize(_xiaomi_run(20, ("pass", "none", 11000, 5000, 0xC0DC3264)))
    assert "- Xiaomi: Mi 55W ✓" in text and "auth" not in text.split("- Xiaomi:")[1].split("\n")[0]
    # b) FH22: the chain completes and nothing changes
    assert "- Xiaomi: auth ✓" in charger_summary.summarize(_xiaomi_run(20))
    # c) CUKTECH 120 W on a 5 A cable: the 6 A mode is skipped by the cable
    text = charger_summary.summarize(_xiaomi_run(21, ("skip", "physical cable limit", 11000, 6000, 0xC8DC3278)))
    assert "- Xiaomi: Mi 66W skipped: physical cable limit" in text
    # no SVID, a silent source, a chain that stopped
    assert "- Xiaomi: auth skipped (no 0x2717 SVID)" in charger_summary.summarize(_xiaomi_run(1))
    assert "- Xiaomi: auth skipped (no answer)" in charger_summary.summarize(_xiaomi_run(2))
    assert "- Xiaomi: auth skipped (no PD)" in charger_summary.summarize(_xiaomi_run(0))   # legacy-only run: the chain never ran
    assert "- Xiaomi: auth skipped (failed at step 3)" in charger_summary.summarize(_xiaomi_run(6))


def _qc3b_class_a_run(fail_12v=False):
    """Baseus FH22 (2026-12-08): QC3 Class B on a Class A charger: 5 / 12 V pass, 20 V and the down leg "Class A only"."""
    ca = "Class A only (no 20 V)"
    rows = [("pass", 5000, "none"), ("fail" if fail_12v else "pass", 12000, "voltage" if fail_12v else "none"),
            ("skip", 20000, ca), ("skip", 12000, ca), ("skip", 5000, ca)]
    steps = [{"protocol": "qc3b", "pos": 0, "result": res, "reason": why, "detail_reason": "none", "target_mv": mv,
              "measured_mv": mv if res == "pass" else 0, "continuous": True, "raw_pdo": 0, "attempts": 1, "group": "qc3"}
             for res, mv, why in rows]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_qc3b_on_a_class_a_charger_reads_class_a_not_partial():
    text = charger_summary.summarize(_qc3b_class_a_run())
    assert "- QC3B: Class A" in text
    assert "QC3B: 5V" not in text
    assert "2 pass, 0 fail, 0 skip" in text   # never offered: no skip, as the K2's Results header
    bad = charger_summary.summarize(_qc3b_class_a_run(fail_12v=True))
    assert "- QC3B: 5V ✓, 12V ✗" in bad and "QC3B: Class A" not in bad
    run = _qc3b_class_a_run()   # the plan since 2026-12-08: 20 V first, all three rows "Class A only"
    run["steps"] = run["steps"][2:]
    assert "- QC3B: Class A" in charger_summary.summarize(run)
    for s in run["steps"]:                     # a Class B charger: its three levels, low to high
        s["result"], s["reason"], s["measured_mv"] = "pass", "none", s["target_mv"]
    assert "- QC3B: 5V ✓, 12V ✓, 20V ✓" in charger_summary.summarize(run)
    for s in run["steps"]:                     # QC3 fell short of 12 V: 20 V fails, the down leg skips; never "Class A"
        s["result"], s["reason"], s["measured_mv"] = "skip", "timeout", 0
    run["steps"][0]["result"], run["steps"][0]["measured_mv"] = "fail", 5000
    fell = charger_summary.summarize(run)
    assert "QC3B: Class A" not in fell and "- QC3B: 5V" in fell and "20V ✗" in fell, fell


def test_qc2b_on_a_class_a_charger_reads_class_a():
    """QC2B's lone 20 V level skipped "Class A only": one Class A word, as the K2 and web grids, never a skipped 20V."""
    run = _qc3b_class_a_run()
    run["steps"] = [dict(run["steps"][2], protocol="qc2b", continuous=False, group="qc2")]
    text = charger_summary.summarize(run)
    assert "- QC2B: Class A" in text, text
    assert "0 pass, 0 fail, 0 skip" in text, text


def test_vooc_family_no_vbus_with_oppo_cable_names_the_cause():
    """Reason 56 (coordinator 2026-12-08): the VOOC family skipped because VBUS stayed off for the OPPO identity."""
    steps = [{"protocol": p, "pos": 0, "result": "skip", "reason": "no VBUS with OPPO cable", "detail_reason": "none", "target_mv": 5000,
              "measured_mv": 0, "continuous": False, "raw_pdo": 0, "attempts": 0, "group": p} for p in ("vooc", "svooc")]
    text = charger_summary.summarize({"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps})
    assert "skipped, no VBUS with OPPO cable" in text


def _qc3_climbed(top, class_b=False):
    """QC3 5/9/12/9/5 V pass, then QC3 Class B's 20 V climb ending at `top` mV (2026-12-28: the QC3 maximum)."""
    def row(proto, mv, res, meas, why="none"):
        return {"protocol": proto, "pos": 0, "result": res, "reason": why, "detail_reason": "none", "target_mv": mv,
                "measured_mv": meas, "continuous": True, "raw_pdo": 0, "attempts": 1, "group": "qc3"}
    res, why = ("pass", "none") if class_b else ("skip", "Class A only (no 20 V)")
    steps = [row("qc3", mv, "pass", m) for mv, m in ((5000, 5005), (9000, 8798), (12000, 11794), (9000, 8998), (5000, 5004))]
    steps += [row("qc3b", 20000, res, top, why), row("qc3b", 12000, res, 0, why), row("qc3b", 5000, res, 0, why)]
    return {"run_id": 1, "state": "done", "reason": "none", "evidence": {}, "steps": steps}


def test_qc3_reads_the_climbed_maximum():
    assert "- QC3: max 11.9V ✓\n" in charger_summary.summarize(_qc3_climbed(11944))
    assert "- QC3: max 13.6V ✓\n" in charger_summary.summarize(_qc3_climbed(13561))
    assert "- QC3: max 20V ✓\n" in charger_summary.summarize(_qc3_climbed(19960, class_b=True))
    assert charger_summary.qc3_top_mv(_qc3_climbed(13561)["steps"]) == 13561


def test_qc3_without_a_maximum_keeps_its_levels():
    run = _qc3_climbed(11944)
    run["steps"][1]["result"], run["steps"][1]["reason"] = "fail", "timeout"
    assert "max" not in charger_summary.summarize(run) and "9V ✗" in charger_summary.summarize(run)
    light = _qc3_climbed(11944)
    for s in light["steps"][5:]:
        s["result"], s["reason"], s["measured_mv"] = "skip", "light run: not asked", 0
    for steps in (light["steps"], _qc3_climbed(11944)["steps"][:5], _qc3_climbed(5004)["steps"]):
        assert charger_summary.qc3_top_mv(steps) == 0
    assert "- QC3: 5V" in charger_summary.summarize(light)
