# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/k2_mixsoak.py: the planner, the baseline checker and the verdict comparison, on a fake K2."""
import contextlib
import io
import json
import os
import random
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import k2_mixsoak as ms  # noqa: E402

FIXTURES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures")

# The caps a UGREEN 65 W-like charger lists (k2_remote --json pdos, trimmed to the keys the tool reads).
PDOS = {"valid": True, "num_pdos": 6, "pdos": [
    {"type": "fixed", "min_mv": 5000, "max_mv": 5000, "max_ma": 3000},
    {"type": "fixed", "min_mv": 9000, "max_mv": 9000, "max_ma": 3000},
    {"type": "fixed", "min_mv": 15000, "max_mv": 15000, "max_ma": 3000},
    {"type": "fixed", "min_mv": 20000, "max_mv": 20000, "max_ma": 3250},
    {"type": "pps", "min_mv": 3300, "max_mv": 11000, "max_ma": 5000},
    {"type": "pps", "min_mv": 3300, "max_mv": 21000, "max_ma": 3000}], "stale": False, "inline": False}
CAPS = ms.caps_of(PDOS)


class FakeK2:
    """Answers the k2_remote --json calls the tool makes from a small state; `script` overrides one command's reply."""

    def __init__(self):
        self.t = 1000.0
        self.up = 600000
        self.vbus = 5050
        self.contract = {"mv": 5000, "ma": 3000}
        self.calls = []
        self.busy_seen = []
        self.script = {}
        self.pdos = json.loads(json.dumps(PDOS))
        self.fc_state = "idle"
        self.lease = False
        self.ra = False
        self.spoof = False
        self.busy = []   # session busy words the next state reads answer, one per read, then "none"
        self.survey = []   # survey words the next state reads answer, one per read ("due" / "running"), then idle
        self.cable = ("builtin", 4)   # the charger-test cable choice the device remembers
        self.tool_hook = None

    def clock(self):
        return self.t

    def survey_word(self):
        w = self.survey.pop(0) if self.survey else None
        return {"running": w == "running", "due": w == "due"}

    def sleep(self, s):
        self.t += s
        self.up += int(s * 1000)

    def k2(self, *args, timeout=30):
        args = tuple(map(str, args))
        self.calls.append(args)
        self.sleep(0.3)
        for n in range(len(args), 0, -1):
            if args[:n] in self.script:
                r = self.script[args[:n]]
                r = r(self) if callable(r) else r
                if r.busy:
                    self.busy_seen.append((" ".join(args), r.err))
                return r
        a0 = args[0]
        if a0 == "charger-cable":
            if len(args) > 1:
                kind, _, seq = args[1].partition(":")
                self.cable = (kind, int(seq or 0))
            return ms.Reply(0, {"choice": self.cable[0], "choice_seq": self.cable[1]})
        if a0 == "ping":
            return ms.Reply(0, {"uptime_ms": self.up, "version": "1.4.2-1-abcdef01"})
        if a0 == "state":
            return ms.Reply(0, {"vbus_mv": self.vbus, "inline": False, "busy": self.busy.pop(0) if self.busy else "none",
                                "survey": self.survey_word(), "reset_cause": "power-on"})
        if args[:2] == ("pd", "status"):
            return ms.Reply(0, {"state": "ready" if self.contract else "idle", "result": "ok", "contract": self.contract})
        if args[:2] == ("pd", "attach"):
            self.vbus, self.contract = 5050, {"mv": 5000, "ma": 3000}
            return ms.Reply(0, {"state": "ready", "result": "ok"})
        if args[:2] == ("pd", "request"):
            pos = int(args[2])
            mv = int(args[args.index("--mv") + 1]) if "--mv" in args else self.pdos["pdos"][pos - 1]["max_mv"]
            self.vbus, self.contract = mv + 40, {"mv": mv, "ma": 1000}
            return ms.Reply(0, {"pd_cmd": "request"})
        if args[:2] == ("pd-reread", "--abort"):   # the K2's Rd off: the charger goes dark
            self.vbus, self.contract = 0, None
            return ms.Reply(0, {"state": "idle", "ra": self.ra})
        if a0 == "stop":
            self.spoof = False   # k2/core/stop: the spoof is one of the things it ends
        if args[:2] == ("pd", "release") or a0 == "stop":
            self.vbus, self.contract, self.fc_state, self.lease = 5050, {"mv": 5000, "ma": 3000}, "idle", False
            return ms.Reply(0, {"active": []})
        if a0 == "pdos":
            return ms.Reply(0, self.pdos)
        if args[:2] == ("charger-test", "status"):
            return ms.Reply(0, {"state": "done", "run_id": 3})
        if args[:2] == ("pd-spec", "status"):
            return ms.Reply(0, {"pdspec": {"state": "finished", "stop": "done", "chain": "none"}})   # k2_remote --json wraps the block
        if args[:2] == ("fc", "status"):
            return ms.Reply(0, {"state": self.fc_state, "vbus_mv": self.vbus, "fail": "none", "scan": {"running": False}})
        if args[:2] == ("fc", "trigger"):
            v = float(args[args.index("--volts") + 1])
            self.fc_state, self.vbus = "active", int(v * 1000) + 30
            return ms.Reply(0, {"state": "negotiating"})
        if args[:2] == ("fc", "reset"):
            self.fc_state, self.vbus = "idle", 5050
            return ms.Reply(0, {"state": "idle"})
        if a0 == "lease":
            return ms.Reply(0, {"armed": self.lease, "left_s": 0, "length_s": 30, "ended": "none"})
        if args[:3] == ("emarker", "spoof", "status"):
            return ms.Reply(0, {"emlib": "spoof", "active": self.spoof})
        if args[:3] == ("emarker", "spoof", "off"):
            self.spoof = False
            return ms.Reply(0, {"emlib": "spoof", "active": False})
        if args[:2] == ("pd-reread", "--status"):
            return ms.Reply(0, {"state": "idle", "ra": self.ra})
        if args[:3] == ("pd-reread", "--ra", "off"):
            self.ra = False
            return ms.Reply(0, {"state": "idle", "ra": False})
        if args[:2] == ("transcap", "status"):
            return ms.Reply(0, {"state": "off"})
        if args[:2] == ("blackbox", "status"):
            return ms.Reply(0, {"frozen": False, "used": 100})
        if a0 == "memory":
            return ms.Reply(0, {"psp_now": 7000, "psp_low": 5800, "msp_low": 900, "fs_free": 40, "level": "ok"})
        if args[:2] == ("debug", "loop"):   # the shape k2_remote prints: the figures under "loop"
            return ms.Reply(0, {"loop": {"loop_max_ms": 12, "svc_max_ms": 3, "over_20ms": 0, "worst_stage": "ui",
                                         "worst_stage_ms": 3.6}})
        return ms.Reply(0, {"ok": True})

    def tool(self, script, args, timeout, log_path):
        args = list(map(str, args))
        if script == "ct_start.py" and "--cable" in args:   # ct_start sends the choice; the device remembers it
            self.k2("charger-cable", args[args.index("--cable") + 1])
        if self.tool_hook:
            self.tool_hook(script, args)
        with open(log_path, "w") as f:
            f.write("fake\n")
        return 0


def bstate(k2, over=None):
    """A baseline with the K2 as given; over = script entries."""
    k2.script.update(over or {})
    return ms.Baseline(k2, CAPS).check()


def quiet(fn, *args, **kw):
    with contextlib.redirect_stdout(io.StringIO()):
        return fn(*args, **kw)


class PlanTest(unittest.TestCase):
    def test_same_seed_same_plan(self):
        p1, _ = ms.make_plan(7, CAPS, count=60)
        p2, _ = ms.make_plan(7, CAPS, count=60)
        self.assertEqual(p1, p2)
        self.assertNotEqual(p1, ms.make_plan(8, CAPS, count=60)[0])

    def test_ceiling_follows_the_monitor_chip(self):
        caps = [("fixed", 5000, 5000, 3000), ("fixed", 20000, 20000, 5000), ("fixed", 48000, 48000, 5000)]
        try:
            for monitor, top in (("INA226", 36000), ("INA237", 48000), ("INA228", 48000), (None, 36000)):
                ms.set_ceiling(monitor)
                self.assertEqual(ms.CEILING_MV, top)
                apdo = ms.draw_apdo(random.Random(1), [("avs", 15000, 48000, 5000)], 1)
                self.assertTrue(apdo["mv"] <= top)
            ms.set_ceiling("INA237")
            self.assertEqual(ms.draw_apdo(random.Random(1), [("pps", 5000, 60000, 5000)], 1)["mv"] <= 48000, True)
        finally:
            ms.set_ceiling("INA226")

    def test_two_coverage_passes_then_weighted(self):
        plan, skip = ms.make_plan(3, CAPS, count=80)
        use, _ = ms.kinds_for(CAPS)
        n = len(use)
        self.assertEqual(sorted(t["kind"] for t in plan[:n]), sorted(use))
        self.assertEqual(sorted(t["kind"] for t in plan[n:2 * n]), sorted(use))
        self.assertEqual(len(plan), 80)
        self.assertEqual(set(skip), {"ct-deep", "pdspec-full"})   # long kinds only with --long
        self.assertEqual([t["i"] for t in plan], list(range(1, 81)))

    def test_long_adds_deep_and_full_spec(self):
        use, skip = ms.kinds_for(CAPS, long=True)
        self.assertIn("ct-deep", use)
        self.assertIn("pdspec-full", use)
        self.assertEqual(skip, {})

    def test_only_and_exclude(self):
        use, skip = ms.kinds_for(CAPS, only=["pd-fixed", "fc-trigger"], exclude=["fc-trigger"])
        self.assertEqual(use, ["pd-fixed"])
        self.assertEqual(skip, {"fc-trigger": "excluded (--exclude)"})

    def test_no_caps_drops_the_pd_kinds(self):
        use, skip = ms.kinds_for([])
        for k in ("pd-fixed", "pd-apdo", "pd-attach", "pdspec-subset"):
            self.assertNotIn(k, use)
            self.assertIn(k, skip)
        self.assertIn("fc-trigger", use)

    def test_params_stay_inside_what_is_offered(self):
        rng = random.Random(1)
        for _ in range(500):
            p = ms.draw_params("pd-apdo", rng, CAPS)
            t, lo, hi, ma = CAPS[p["pos"] - 1]
            self.assertEqual(t, "pps")
            self.assertTrue(lo <= p["mv"] <= hi, p)
            self.assertEqual(p["mv"] % 20, 0)
            self.assertLessEqual(p["ma"], ma)
            f = ms.draw_params("pd-fixed", rng, CAPS)
            self.assertEqual(CAPS[f["pos"] - 1][0], "fixed")
            self.assertEqual(f["mv"], CAPS[f["pos"] - 1][2])
            q = ms.draw_params("fc-trigger", rng, CAPS)
            self.assertLessEqual(q["volts"], ms.QC_MAX_V)
            c = ms.draw_params("ct-medium", rng, CAPS)
            self.assertEqual(c["level"], "medium")
            self.assertEqual(len(set(c["units"])), len(c["units"]))
            s = ms.draw_params("pdspec-subset", rng, CAPS)
            self.assertTrue(1 <= len(s["families"]) <= 3)
            self.assertEqual(s["cable"], "off")

    def test_avs_voltage_and_step(self):
        caps = [("fixed", 5000, 5000, 3000), ("avs", 15000, 28000, 5000)]
        rng = random.Random(2)
        for _ in range(200):
            p = ms.draw_params("pd-apdo", rng, caps)
            self.assertTrue(15000 <= p["mv"] <= 28000)
            self.assertEqual(p["mv"] % 100, 0)

    def test_ceiling_keeps_high_fixed_pdos_out(self):
        caps = [("fixed", 5000, 5000, 3000), ("fixed", 48000, 48000, 5000)]
        rng = random.Random(4)
        self.assertTrue(all(ms.draw_params("pd-fixed", rng, caps)["pos"] == 1 for _ in range(50)))

    def test_variants_repeat_and_replay(self):
        plan, _ = ms.make_plan(7, CAPS, count=200, variants=3)
        self.assertEqual(plan, ms.make_plan(7, CAPS, count=200, variants=3)[0])
        for kind in ("ct-light", "ct-medium", "pdspec-subset"):
            got = [json.dumps(t["params"], sort_keys=True) for t in plan if t["kind"] == kind]
            self.assertLessEqual(len(set(got)), 3, kind)
            self.assertGreater(len(got), len(set(got)), kind)       # a variant ran more than once
        apdo = {}
        for t in plan:
            if t["kind"] == "pd-apdo":
                apdo.setdefault(t["params"]["pos"], set()).add(t["params"]["mv"])
        self.assertTrue(apdo and all(len(v) <= 4 for v in apdo.values()), apdo)
        fresh, _ = ms.make_plan(7, CAPS, count=200, variants=0)
        self.assertGreater(len({json.dumps(t["params"]) for t in fresh if t["kind"] == "ct-medium"}), 3)

    def test_hours_budget(self):
        plan, _ = ms.make_plan(5, CAPS, hours=0.5)
        est = sum(ms.KINDS[t["kind"]]["est"] + ms.BASELINE_EST_S for t in plan)
        self.assertLessEqual(est, 0.5 * 3600 + 60)
        self.assertGreater(est, 0.5 * 3600 * 0.8)
        self.assertNotIn("pdspec-full", {t["kind"] for t in plan})

    def test_plan_text_lists_seed_caps_and_skips(self):
        plan, skip = ms.make_plan(9, CAPS, count=3)
        text = ms.plan_text(plan, 9, CAPS, skip)
        self.assertIn("seed 9", text)
        self.assertIn("2:fixed 9V 3A", text)
        self.assertIn("5:pps 3.3-11V 5A", text)
        self.assertIn("not in the pool: ct-deep (long (needs --long))", text)


class BaselineTest(unittest.TestCase):
    def test_idle_k2_passes(self):
        b = bstate(FakeK2())
        self.assertTrue(b["ok"], b["failed"])
        self.assertFalse(b["woke"])
        self.assertEqual(b["numbers"]["psp_low"], 5800)

    def test_cold_charger_is_woken_first(self):
        k2 = FakeK2()
        k2.vbus, k2.contract = 0, None
        b = bstate(k2)
        self.assertTrue(b["woke"])
        self.assertEqual(b["raw_vbus_mv"], 0)
        self.assertTrue(b["ok"], b["failed"])
        self.assertIn(("pd", "attach"), k2.calls)

    def fc_released(self, dark_after_s):
        """After an SCP trigger: no contract, the K2's Rd off, VBUS still up and gone dark_after_s later (None: it stays, a USB-A port)."""
        k2 = FakeK2()
        k2.contract, k2.vbus, k2.busy = None, 5103, ["fc-release"] * 2
        t0 = k2.t
        state = {}

        def read(k):
            if dark_after_s is not None and not state.get("woke") and k.t - t0 >= dark_after_s:
                k.vbus = 43
            return ms.Reply(0, {"vbus_mv": k.vbus, "inline": False, "busy": k.busy.pop(0) if k.busy else "none",
                                "survey": {"running": False, "due": False}, "reset_cause": "power-on"})

        def attach(k):
            state["woke"] = state["busy_at_wake"] = True
            k.vbus, k.contract = 5050, {"mv": 5000, "ma": 3000}
            return ms.Reply(0, {"state": "ready", "result": "ok"})
        k2.script[("state",)] = read
        k2.script[("pd", "attach")] = attach
        return k2

    def test_a_charger_going_dark_after_a_release_is_woken(self):
        # soak 2026-12-24, tests 57 and 132: VBUS read 5103 and 5006 mV right after the release, the charger went dark a second later and the
        # next trigger ran on 43 and 37 mV
        for after in (1.0, 5.0, 8.0):
            k2 = self.fc_released(after)
            b = bstate(k2)
            self.assertTrue(b["ok"], b["failed"])
            self.assertTrue(b["woke"], after)
            self.assertEqual(k2.vbus, 5050)

    def test_a_port_that_stays_up_without_a_contract_is_not_woken(self):   # USB-A
        k2 = self.fc_released(None)
        b = bstate(k2)
        self.assertTrue(b["ok"], b["failed"])
        self.assertFalse(b["woke"])
        self.assertNotIn(("pd", "attach"), k2.calls)

    def test_a_held_contract_costs_no_extra_wait(self):
        k2 = FakeK2()
        bstate(k2)
        self.assertEqual(len([c for c in k2.calls if c == ("state",)]), 1)

    def test_a_woken_charger_waits_for_the_attach_auto_read(self):
        # the read is due right after the wake's contract and runs a moment later: the next test must not land inside it
        k2 = FakeK2()
        k2.vbus, k2.contract = 0, None
        k2.survey = [None, "due", "due", "running"]   # the cold read first, then the reads after the wake
        b = bstate(k2)
        self.assertTrue(b["ok"], b["failed"])
        self.assertIn("survey_idle", b["settled"])
        self.assertEqual(k2.survey, [])

    def test_held_contract_fails_then_recovers(self):
        k2 = FakeK2()
        k2.vbus, k2.contract, k2.lease = 9040, {"mv": 9000, "ma": 3000}, True
        b = bstate(k2)
        self.assertFalse(b["ok"])
        self.assertIn("contract_5v", b["failed"])
        self.assertIn("vbus", b["failed"])
        self.assertIn("lease_off", b["failed"])
        self.assertTrue(b["recovered"])
        self.assertIn(("stop",), k2.calls)

    def test_busy_answer_fails(self):
        k2 = FakeK2()
        b = bstate(k2, {("fc", "status"): ms.Reply(1, None, "error: command 40 failed: busy")})
        self.assertIn("no_busy", b["failed"])
        self.assertIn("fc status", b["checks"]["no_busy"]["value"])

    def test_running_tools_fail(self):
        k2 = FakeK2()
        b = bstate(k2, {("charger-test", "status"): ms.Reply(0, {"state": "holding"}),
                          ("pd-spec", "status"): ms.Reply(0, {"pdspec": {"state": "running"}}),
                          ("transcap", "status"): ms.Reply(0, {"state": "armed"})})
        self.assertTrue({"ct_idle", "spec_idle", "transcap_idle"} <= set(b["failed"]))

    def test_loop_figures_are_read_under_loop(self):
        n = bstate(FakeK2())["numbers"]
        self.assertEqual((n["loop_max_ms"], n["loop_over_20ms"], n["worst_stage"], n["worst_stage_ms"]), (12, 0, "ui", 3.6))

    def test_a_settling_state_is_polled_not_failed(self):
        k2 = FakeK2()
        k2.busy = ["pd-hold", "pd-hold", "pd-hold"]   # the hold after an attach clears on its own
        b = bstate(k2)
        self.assertTrue(b["ok"], b["failed"])
        self.assertEqual(b["settled"]["session_idle"]["value"], "pd-hold")
        self.assertGreater(b["settled"]["session_idle"]["ms"], 0)
        self.assertNotIn("recovery", b)
        self.assertNotIn(("stop",), k2.calls)
        self.assertEqual(len([c for c in k2.calls if c == ("debug", "loop", "--reset")]), 1)   # the test's figures kept

    def test_a_state_that_never_settles_fails_after_its_time(self):
        k2 = FakeK2()
        k2.busy = ["fc-release"] * 100
        t0 = k2.t
        b = bstate(k2)
        self.assertIn("session_idle", b["failed"])
        self.assertNotIn("session_idle", b["settled"])
        self.assertIn("recovery", b)
        self.assertLess(k2.t - t0, ms.SETTLE_S["session_idle"] + 30)

    def test_caps_compare_within_one_presentation(self):
        k2 = FakeK2()
        base = ms.Baseline(k2)
        b0 = base.check(reattach=True)                             # the start: the plain cable's caps are the reference
        self.assertTrue(b0["ok"], b0["failed"])
        k2.spoof = True                                            # a test leaves the spoof armed: the source sees 5 A
        k2.pdos["pdos"][4]["max_ma"] = 5000
        k2.pdos["pdos"][5]["max_ma"] = 5000
        b = b3 = base.check(after=(3, "pdspec-subset"))
        self.assertEqual(b["pres"], "spoof")
        self.assertTrue(b["checks"]["caps"]["ok"], b["checks"]["caps"])     # another presentation: not compared
        self.assertIn("spoof_off", b["failed"])
        self.assertEqual(b["caps_findings"], ["test 3 pdspec-subset left the cable spoof armed (plain -> spoof)"])
        self.assertEqual(b["after_recovery_pres"], "plain")       # the recovery's stop disarmed it: no finding for test 4
        b = base.check(after=(4, "read-memory"))                  # plain again, the source still holds the 5 A caps
        self.assertEqual(b["caps_findings"], [])
        self.assertIn("caps", b["failed"])
        self.assertIn("reference", b["checks"]["caps"]["value"])
        recs = [{"type": "baseline0", "i": 0, "kind": "start", "baseline": b0},
                {"type": "test", "i": 3, "kind": "pdspec-subset", "params": {}, "baseline": b3},
                {"type": "test", "i": 4, "kind": "read-memory", "params": {}, "baseline": b}]
        _, found, _, _ = ms.derive(recs)                          # report replays the same findings
        self.assertEqual([x["text"] for x in found], b3["caps_findings"])

    def test_asked_caps_have_their_own_reference(self):
        # A source whose Get_Source_Cap on a held contract lists one more PPS APDO than its attach list (seen on a 120 W
        # charger): no caps failure while each read matches its own reference, a trait line, and a change within one fails.
        k2 = FakeK2()
        base = ms.Baseline(k2)
        recs = [{"type": "baseline0", "i": 0, "kind": "start", "baseline": base.check(reattach=True)}]
        attach = json.loads(json.dumps(k2.pdos))
        k2.pdos["pdos"].insert(5, {"type": "pps", "min_mv": 5000, "max_mv": 5900, "max_ma": 3000})
        self.assertEqual(base.ref_caps("pd-rescan"), ms.caps_text(CAPS))    # no asked list yet: the attach one
        seq = [(1, "pd-reread", False), (2, "read-memory", False), (3, "pd-rescan", False), (4, "fc-scan", True),
               (5, "pd-fixed", False)]
        for i, kind, re_ in seq:
            if re_:
                k2.pdos = json.loads(json.dumps(attach))
            b = base.check(after=(i, kind), reattach=re_)
            self.assertNotIn("caps", b["failed"], (kind, b["checks"]["caps"]))
            self.assertEqual(b["caps_findings"], [], kind)
            recs.append({"type": "test", "i": i, "kind": kind, "params": {}, "baseline": b})
        self.assertEqual(base.ref_caps("pd-reread").count(":"), 7)
        k2.pdos["pdos"].insert(5, {"type": "pps", "min_mv": 5000, "max_mv": 5900, "max_ma": 3000})
        b = base.check(after=(6, "pd-attach"))                     # pd attach on a held contract kept the asked list
        self.assertNotIn("caps", b["failed"], b["checks"]["caps"])
        k2.pdos = json.loads(json.dumps(attach))
        b = base.check(after=(7, "pdspec-subset"))                 # a test that re-attached on its own: the attach list
        self.assertNotIn("caps", b["failed"], b["checks"]["caps"])
        self.assertEqual(b["caps_findings"], [])
        self.assertEqual(base.ref_caps("pd-attach").count(":"), 6)
        k2.pdos["pdos"][5]["max_ma"] = 2000                         # a real change within the asked reads still fails
        b = base.check(after=(8, "pd-reread"))
        self.assertIn("caps", b["failed"])
        self.assertIn("asked on a held contract", b["checks"]["caps"]["value"])
        recs.append({"type": "test", "i": 8, "kind": "pd-reread", "params": {}, "baseline": b})
        out, found, _, traits = ms.derive(recs)
        self.assertEqual([x["i"] for x in found], [8])
        self.assertEqual([r["baseline"]["failed"].count("caps") for r in out], [0, 0, 0, 0, 0, 0, 1])
        self.assertEqual(len(traits), 1)
        md = ms.summary_md({"type": "head", "seed": 1, "fw": "x", "planned": 6}, recs)
        self.assertIn("- charger trait (presentation plain): Get_Source_Cap on a held contract lists 7 PDOs, the attach 6 "
                      "(+ pps 5-5.9V 3A)", md)
        lb, a, asked = traits[0]
        self.assertEqual((lb, ms.caps_diff(a, asked)), ("plain", ["+ pps 5-5.9V 3A"]))

    def test_start_takes_a_left_spoof_and_ra_off_and_reattaches(self):
        k2 = FakeK2()
        k2.spoof = k2.ra = True
        done = ms.clean_reattach(k2)
        self.assertEqual(done["ra_was_on"], 0)             # the spoof went with the `stop`; the Ra mode needs its own off
        self.assertFalse(k2.spoof or k2.ra)
        self.assertLess(k2.calls.index(("pd-reread", "--abort")), k2.calls.index(("pd", "attach")))
        self.assertTrue(done["confirmed"])

    def test_start_reattach_not_confirmed_when_the_charger_stays_up(self):
        k2 = FakeK2()
        k2.script[("pd-reread", "--abort")] = ms.Reply(1, None, "error: command 70 failed: busy")
        done = ms.clean_reattach(k2)
        self.assertFalse(done["confirmed"])
        base = ms.Baseline(k2)
        b = base.check(reattach=done["confirmed"])
        self.assertIn("not compared", b["checks"]["caps"]["value"])
        self.assertIsNone(base.ref_caps())

    def test_start_sends_nothing_inline(self):
        k2 = FakeK2()
        k2.script[("state",)] = ms.Reply(0, {"vbus_mv": 5000, "inline": True, "busy": "none"})
        self.assertEqual(ms.clean_reattach(k2), {"inline": True, "confirmed": False})
        self.assertEqual(k2.calls, [("state",)])

    def test_recorded_debug_loop_reply_parses(self):
        with open(os.path.join(FIXTURES, "mixsoak_debug_loop.json")) as f:
            lf = ms.loop_figures(json.load(f))
        self.assertEqual((lf["loop_max_ms"], lf["over_20ms"], lf["worst_stage"], lf["worst_stage_ms"]), (6, 0, "ui", 3.615))

    def test_other_caps_fail(self):
        k2 = FakeK2()
        k2.pdos["pdos"] = k2.pdos["pdos"][:4]
        self.assertIn("caps", bstate(k2)["failed"])

    def test_inline_fails_and_is_not_touched(self):
        k2 = FakeK2()
        b = bstate(k2, {("state",): ms.Reply(0, {"vbus_mv": 5000, "inline": True, "busy": "none"})})
        self.assertIn("inline", b["failed"])
        self.assertNotIn("recovery", b)
        self.assertNotIn(("pd", "attach"), k2.calls)

    def test_reboot_by_uptime(self):
        k2 = FakeK2()
        base = ms.Baseline(k2, CAPS)
        self.assertIsNone(base.check()["reboot"])
        k2.up = 3000
        b = base.check()
        self.assertIn("went back", b["reboot"])
        self.assertIn("no_reboot", b["failed"])

    def test_reboot_hidden_behind_a_long_test(self):
        k2 = FakeK2()
        base = ms.Baseline(k2, CAPS)
        base.check()
        k2.t += 600          # the host waited 10 min, the K2's uptime moved 1 min: it restarted during the test
        k2.up += 60000
        self.assertIn("behind the host clock", base.check()["reboot"])

    def test_slow_reads_after_the_ping_are_no_reboot(self):
        k2 = FakeK2()
        base = ms.Baseline(k2, CAPS)
        self.assertIsNone(base.check()["reboot"])

        def slow(k):   # a loaded host: 30 s between the ping and the end of the reads (2026-12-23, a false reboot)
            k.t += 30
            k.up += 30000
            return ms.Reply(0, {"psp_now": 7000, "psp_low": 5800, "msp_low": 900, "fs_free": 40, "level": "ok"})
        k2.script[("memory",)] = slow
        self.assertIsNone(base.check()["reboot"])
        del k2.script[("memory",)]
        self.assertIsNone(base.check()["reboot"])

    def test_lock_held_elsewhere_ends_the_session(self):
        k2 = FakeK2()
        k2.script[("memory",)] = ms.Reply(2, None, "K2 busy: /tmp/k2-device.lock held by pid 1")
        with self.assertRaises(ms.DeviceAway):
            ms.Baseline(k2, CAPS).check()


class ReplyTest(unittest.TestCase):
    def test_classes(self):
        self.assertTrue(ms.Reply(1, None, "error: command 9 failed: busy").busy)
        self.assertTrue(ms.Reply(5, None, "refused: busy").busy)
        lock = ms.Reply(2, None, "K2 busy: held")
        self.assertTrue(lock.lock)
        self.assertFalse(lock.busy)
        self.assertTrue(ms.Reply(2, None, "cannot open K2: no device").lock)
        self.assertFalse(ms.Reply(0, None).ok)


def rec(i, kind, pred, items, nums=None):
    return {"type": "test", "i": i, "kind": kind, "params": {}, "predecessor": pred, "items": items, "nums": nums or {}}


class CompareTest(unittest.TestCase):
    def test_first_run_is_the_reference(self):
        c = ms.compare([rec(1, "pd-fixed", "start", {"pd:2": "reached"}), rec(2, "pd-fixed", "fc-trigger", {"pd:2": "reached"})])
        self.assertEqual(c["diffs"], [])
        self.assertEqual(c["per_kind"]["pd-fixed"]["compared"], 1)

    def test_difference_is_grouped_by_predecessor(self):
        rs = [rec(1, "ct-light", "start", {"ct:light:qc2:1:qc2:9000": "pass"}),
              rec(2, "ct-light", "fc-scan", {"ct:light:qc2:1:qc2:9000": "fail"}),
              rec(3, "ct-light", "pd-attach", {"ct:light:qc2:1:qc2:9000": "pass"}),
              rec(4, "ct-light", "fc-scan", {"ct:light:qc2:1:qc2:9000": "fail"})]
        c = ms.compare(rs)
        self.assertEqual([(d["i"], d["predecessor"]) for d in c["diffs"]], [(2, "fc-scan"), (4, "fc-scan")])
        self.assertEqual(c["suspects"], [{"item": "ct:light:qc2:1:qc2:9000", "predecessors": ["fc-scan"],
                                          "matching_after": ["pd-attach"]}])
        self.assertEqual(c["per_kind"]["ct-light"]["by_pred"]["fc-scan"], {"runs": 2, "differ": 2, "refused": 0})

    def test_scattered_difference_is_no_suspect(self):
        rs = [rec(1, "k", "start", {"x": 1}), rec(2, "k", "a", {"x": 2}), rec(3, "k", "a", {"x": 1})]
        c = ms.compare(rs)
        self.assertEqual(len(c["diffs"]), 1)
        self.assertEqual(c["suspects"], [])

    def test_numbers_within_tolerance(self):
        rs = [rec(1, "pd-apdo", "start", {}, {"apdo:5:err": (40, 150)}),
              rec(2, "pd-apdo", "a", {}, {"apdo:5:err": (150, 150)}),
              rec(3, "pd-apdo", "b", {}, {"apdo:5:err": (300, 150)})]
        c = ms.compare(rs)
        self.assertEqual([d["i"] for d in c["diffs"]], [3])
        self.assertEqual(c["diffs"][0]["tol"], 150)

    def test_new_items_are_references_not_differences(self):
        c = ms.compare([rec(1, "pd-fixed", "start", {"pd:2": "reached"}), rec(2, "pd-fixed", "x", {"pd:3": "reached"})])
        self.assertEqual(c["diffs"], [])
        self.assertEqual(c["per_kind"]["pd-fixed"]["compared"], 0)

    def test_pd_spec_runs_compare_only_with_the_same_families(self):
        def spec(i, fams, checks):
            r = rec(i, "pdspec-subset", "x", checks)
            r["params"] = {"families": fams, "cable": "off"}
            return r
        rs = [spec(1, ["pps"], {"spec:pps_band": "pass", "spec:avs_band": "skip (not selected)"}),
              spec(2, ["avs", "reset"], {"spec:pps_band": "skip (not selected)", "spec:avs_band": "pass"}),
              spec(3, ["pps"], {"spec:pps_band": "fail", "spec:avs_band": "skip (not selected)"})]
        c = ms.compare(rs)
        self.assertEqual([(d["i"], d["item"]) for d in c["diffs"]], [(3, "spec:pps_band [families=pps cable=off]")])
        self.assertEqual(c["per_kind"]["pdspec-subset"]["compared"], 1)

    def test_charger_test_keyed_by_level_and_units(self):
        def ct(i, units, word):
            r = rec(i, "ct-light", "x", {"ct:light:pd:1:pd3x-fixed:5000": word})
            r["params"] = {"level": "light", "units": units}
            return r
        c = ms.compare([ct(1, ["pd", "qc3"], "pass"), ct(2, ["pd"], "fail"), ct(3, ["qc3", "pd"], "pass")])
        self.assertEqual(c["diffs"], [])
        self.assertEqual(c["per_kind"]["ct-light"]["compared"], 1)

    def test_refusal_is_its_own_verdict(self):
        rs = [dict(rec(1, "fc-trigger", "pd-apdo", {"fc:afc:9": "refused: PD or load active"}),
                   verdict="refused: refused: PD or load active (a PD contract or load is behind"),
              dict(rec(2, "fc-trigger", "read-memory", {"fc:qc2:9": "reached"}), verdict="reached, release 5V"),
              dict(rec(3, "fc-trigger", "read-memory", {"fc:qc2:9": "reached"}), verdict="reached, release 5V")]
        c = ms.compare(rs)
        k = c["per_kind"]["fc-trigger"]
        self.assertEqual((k["refused"], k["by_pred"]["pd-apdo"]["refused"]), (1, 1))
        self.assertEqual([(d["i"], d["item"], d["ref"], d["now"]) for d in c["diffs"]],
                         [(2, "fc-trigger:start", "refused: PD or load active", "ran"),
                          (3, "fc-trigger:start", "refused: PD or load active", "ran")])
        self.assertEqual(c["diffs"][0]["predecessor"], "read-memory")
        self.assertEqual(ms.refusal_reason("refused: refused: PD or load active (a PD contract"), "PD or load active")

    def test_score_band(self):
        self.assertEqual([ms.score_band(s) for s in (None, 0, 1, 9, 10, 49, 50, 199, 200)],
                         ["none", "0", "1-9", "1-9", "10-49", "10-49", "50-199", "50-199", "200+"])


STEPS = [{"group": "pd", "protocol": "pd3x-fixed", "target_mv": 5000, "measured_mv": 5080, "result": "pass", "reason": "none"},
         {"group": "qc3", "protocol": "qc3", "target_mv": 5000, "measured_mv": 5060, "result": "pass", "reason": "none"},
         {"group": "qc3", "protocol": "qc3", "target_mv": 9000, "measured_mv": 0, "result": "skip", "reason": "not advertised"},
         {"group": "qc3", "protocol": "qc3", "target_mv": 5000, "measured_mv": 5050, "result": "pass", "reason": "none"}]


class TestKindsTest(unittest.TestCase):
    def test_charger_test_rows_become_items(self):
        k2 = FakeK2()
        k2.script[("charger-test", "results")] = ms.Reply(0, {"run_id": 4, "state": "done", "reason": "none", "steps": STEPS})
        with tempfile.TemporaryDirectory() as d:
            r = ms.t_ct(k2, {"level": "light", "units": ["pd", "qc3"]}, d, {})
        self.assertEqual(r["items"]["ct:light:qc3:1:qc3:5000"], "pass")
        self.assertEqual(r["items"]["ct:light:qc3:3:qc3:5000"], "pass")       # the same level twice: told apart by order
        self.assertEqual(r["items"]["ct:light:qc3:2:qc3:9000"], "skip (not advertised)")
        self.assertEqual(r["nums"]["ct:light:pd:1:pd3x-fixed:5000:mv"], (5080, 250))
        self.assertEqual(r["verdict"], "3 pass, 0 fail, 1 skip · done")

    def test_charger_test_does_not_poll_pd_spec(self):
        # PD Spec and the charger test are separate tests (2026-12-19): the charger test step never waits for a PD Spec run.
        k2 = FakeK2()
        k2.script[("charger-test", "results")] = ms.Reply(0, {"run_id": 4, "state": "done", "reason": "none", "steps": STEPS})
        t0 = k2.clock()
        with tempfile.TemporaryDirectory() as d:
            r = ms.t_ct(k2, {"level": "deep", "units": ["pd"]}, d, {})
        self.assertNotIn("chained_pdspec", r["info"])
        self.assertNotIn(("pd-spec", "status"), k2.calls)
        self.assertLess(k2.clock() - t0, 10)

    def test_charger_test_that_did_not_start(self):
        k2 = FakeK2()   # the status says run 3, and the results still hold run 3: no new run
        k2.script[("charger-test", "results")] = ms.Reply(0, {"run_id": 3, "state": "done", "steps": STEPS})
        with tempfile.TemporaryDirectory() as d:
            r = ms.t_ct(k2, {"level": "medium", "units": ["pd"]}, d, {})
        self.assertEqual(r["items"], {"ct:medium:run": "not started (ct_start exit 0)"})

    def test_attach_releases_its_own_hold(self):
        k2 = FakeK2()
        r = ms.t_attach(k2, {}, None, {"ref_caps": ms.caps_text(CAPS)})
        self.assertEqual(r["items"]["attach:release"], "hold released by the test")
        self.assertIn("hold released by the test", r["verdict"])
        self.assertEqual(k2.calls[-1], ("pd", "release"))
        self.assertEqual(r["items"]["attach:caps"], ms.caps_text(CAPS))

    def test_busy_rescan_says_so(self):
        k2 = FakeK2()
        k2.script[("action", "pd-rescan")] = ms.Reply(1, None, "error: command 6 failed: busy")
        r = ms.t_rescan(k2, {}, None, {"ref_caps": ms.caps_text(CAPS)})
        self.assertEqual(r["items"]["rescan:rc"], 1)
        self.assertIn("rc 1 (busy)", r["verdict"])
        self.assertIn("busy", r["info"]["refusal"])

    def test_fixed_request_reaches_and_releases(self):
        k2 = FakeK2()
        r = ms.t_fixed(k2, {"pos": 2, "mv": 9000}, None, {})
        self.assertEqual(r["items"], {"pd:2": "reached", "pd:2:release": "5V"})
        self.assertIn(("pd", "request", "2", "--confirm"), k2.calls)
        self.assertEqual(r["nums"]["pd:2:err"], (40, 150))

    def test_refused_fc_trigger_is_a_verdict(self):
        k2 = FakeK2()
        k2.script[("fc", "trigger")] = ms.Reply(5, None, "refused: PD or load active")
        r = ms.t_fc(k2, {"proto": "afc", "volts": 9}, None, {})
        self.assertEqual(r["items"], {"fc:afc:9": "refused: PD or load active"})
        self.assertIn(("fc", "reset"), k2.calls)

    def test_qc3_key_ignores_the_random_voltage(self):
        k2 = FakeK2()
        r = ms.t_fc(k2, {"proto": "qc3", "volts": 7.4}, None, {})
        self.assertEqual(r["items"]["fc:qc3"], "reached")


class SessionTest(unittest.TestCase):
    def test_short_session_writes_records_summary_and_leaves_idle(self):
        k2 = FakeK2()
        with tempfile.TemporaryDirectory() as out:
            rc = quiet(ms.main, ["--out", out, "--count", "12", "--seed", "4", "--no-record",
                          "--kinds", "pd-fixed,pd-apdo,fc-trigger,read-memory,pd-attach"], dev=k2)
            self.assertEqual(rc, 0)
            recs = ms.read_records(os.path.join(out, "mixsoak.jsonl"))
            tests = [r for r in recs if r["type"] == "test"]
            self.assertEqual(len(tests), 12)
            self.assertEqual(tests[0]["predecessor"], "start")
            self.assertEqual(tests[1]["predecessor"], tests[0]["kind"])
            self.assertTrue(all(r["baseline"]["ok"] for r in tests), [r["baseline"]["failed"] for r in tests])
            fixed = [r for r in tests if r["kind"] == "pd-fixed"]
            self.assertTrue(fixed and all(v == "reached" for r in fixed for k, v in r["items"].items() if ":" not in k[3:]))
            self.assertEqual(recs[-1]["type"], "end")
            self.assertEqual(recs[-1]["reason"], "plan done")
            self.assertEqual(k2.calls[-4:-2], [("stop",), ("pd", "release")])
            self.assertEqual(k2.calls[-1], ("charger-cable",))          # the cable choice, unchanged: read, not written
            with open(os.path.join(out, "summary.md")) as f:
                md = f.read()
            self.assertIn("## Independence", md)
            self.assertIn("seed 4", md)
            with open(os.path.join(out, "plan.txt")) as f:
                self.assertIn("seed 4", f.read())

    def test_the_cable_choice_is_put_back_after_ct_runs(self):
        k2 = FakeK2()
        with tempfile.TemporaryDirectory() as out:
            rc = quiet(ms.main, ["--out", out, "--count", "2", "--seed", "1", "--no-record", "--kinds", "ct-light"], dev=k2)
            self.assertEqual(rc, 0)
            self.assertIn(("charger-cable", "off"), k2.calls)              # the runs presented no cable
            self.assertEqual(k2.cable, ("builtin", 4))                    # and the device's choice is back
            recs = ms.read_records(os.path.join(out, "mixsoak.jsonl"))
            self.assertEqual(recs[0]["cable_choice"], "builtin:4")
            self.assertEqual(recs[-1]["cable"], {"before": "builtin:4", "left": "off", "after": "builtin:4", "restored": True})
            with open(os.path.join(out, "summary.md")) as f:
                self.assertIn("- cable choice: builtin:4 at the start, off at the end, restored to builtin:4", f.read())

    def test_the_cable_choice_is_put_back_after_an_interrupt(self):
        k2 = FakeK2()

        def hook(script, args):
            raise KeyboardInterrupt   # Ctrl-C inside the first ct run, after ct_start set --cable off
        k2.tool_hook = hook
        with tempfile.TemporaryDirectory() as out:
            rc = quiet(ms.main, ["--out", out, "--count", "2", "--seed", "1", "--no-record", "--kinds", "ct-light"], dev=k2)
            self.assertEqual(rc, 1)
            recs = ms.read_records(os.path.join(out, "mixsoak.jsonl"))
            self.assertEqual(recs[-1]["reason"], "interrupted")
            self.assertTrue(recs[-1]["cable"]["restored"])
        self.assertEqual(k2.cable, ("builtin", 4))

    def test_stops_at_a_reboot(self):
        k2 = FakeK2()
        orig = k2.k2

        def k2_call(*args, timeout=30):
            if args[:2] == ("pd", "request"):
                k2.up = 1000   # the K2 restarted under the request
            return orig(*args, timeout=timeout)
        k2.k2 = k2_call
        with tempfile.TemporaryDirectory() as out:
            rc = quiet(ms.main, ["--out", out, "--count", "6", "--seed", "1", "--no-record", "--kinds", "pd-fixed"], dev=k2)
            self.assertEqual(rc, 1)
            recs = ms.read_records(os.path.join(out, "mixsoak.jsonl"))
            self.assertEqual(len([r for r in recs if r["type"] == "test"]), 1)
            self.assertIn("reboot after test 1", recs[-1]["reason"])

    def test_report_rebuilds_the_summary(self):
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(out, "mixsoak.jsonl"), "w") as f:
                f.write(json.dumps({"type": "head", "seed": 3, "fw": "x", "planned": 1}) + "\n")
                f.write(json.dumps(rec(1, "read-memory", "start", {"read:memory": "ok"})) + "\n")
                f.write(json.dumps({"type": "end", "reason": "interrupted"}) + "\n")
            self.assertEqual(quiet(ms.main, ["report", out]), 0)
            with open(os.path.join(out, "summary.md")) as f:
                md = f.read()
            self.assertIn("ended: interrupted", md)
            self.assertIn("Ran once or nothing to compare (not proven independent): read-memory", md)

    def test_report_rederives_the_dry_run(self):
        """The first hardware dry run (seed 7, UGREEN 65 W, 43 tests), recorded before these fixes: report must re-derive it."""
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(FIXTURES, "mixsoak_dry_ugreen65.jsonl")) as src, \
                    open(os.path.join(out, "mixsoak.jsonl"), "w") as dst:
                dst.write(src.read())
            self.assertEqual(quiet(ms.main, ["report", out]), 0)
            with open(os.path.join(out, "summary.md")) as f:
                md = f.read()
        sec = lambda name: md.split(name, 1)[1].split("\n#", 1)[0]
        # 1: the pd-hold / fc-release / pd-request states are settled states, not failures
        self.assertIn("none", sec("## Baseline failures"))
        settled = [x for x in sec("### States that settled").splitlines() if x.startswith("| ") and x[2].isdigit()]
        self.assertEqual([x.split(" | ")[0][2:] for x in settled], ["1", "11", "17", "19", "20", "24", "31", "39"])
        # 2: one caps change at the re-attach after test 12, not 32 caps failures
        caps = sec("## Cable presentation and caps")
        self.assertEqual(caps.count("caps changed after"), 1)
        self.assertIn("caps changed after test 12 ct-medium", caps)
        self.assertIn("5:pps 5-11V 4.5A", caps)
        # 3: PD Spec subsets with other families are not compared: no "not selected" differences
        self.assertNotIn("not selected", md)
        self.assertIn("| pdspec-subset | 2 | 0 | 0 | 0 |", md)
        self.assertIn("none", sec("### Differences from the reference run"))
        # 4: no loop figure in this recording: said so, not 0 ms
        self.assertIn("top 5: not recorded", md)
        self.assertNotIn("0 ms in test", md)
        # 5: FC refusals are their own verdict, every FC run refused
        self.assertIn("Refused in every run (predecessor-dependent: never ran): fc-scan, fc-trigger", md)
        self.assertIn("| fc-trigger | 3 | 2 | 0 | 3 |", md)
        self.assertNotIn("refused: refused", md)

    def test_relative_out_is_refused(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            ms.parse_args(["--out", "runs/x", "--count", "1"])


class CommandArgsTest(unittest.TestCase):
    def test_out_is_cut_to_its_base_name(self):
        # runs/ is local: the head record keeps only the --out folder's name
        self.assertEqual(ms.command_args(["--out", "/abs/runs/soak-1/", "--seed", "7"]), ["--out", "soak-1", "--seed", "7"])
        self.assertEqual(ms.command_args(["--out=/abs/runs/soak-2"]), ["--out=soak-2"])


class FcScanTest(unittest.TestCase):
    """The fc-scan test reads the scan's results off fc status (a Reply: get(), no subscript; 2026-12-15 every scan ended in a
    TypeError and left the trigger's lease for the baseline)."""

    def test_scan_polls_to_done_reads_the_results_and_releases(self):
        k2 = FakeK2()
        reads = []

        def status(k):
            reads.append(1)
            done = len(reads) >= 3
            res = [{"proto": "QC2", "outcome": "accepted"}, {"proto": "UFCS", "outcome": "no_reply"}] if done else []
            return ms.Reply(0, {"state": "idle", "vbus_mv": k.vbus, "fail": "none",
                                "scan": {"running": not done, "done": done, "step": 2, "results": res}})
        k2.script[("fc", "status")] = status
        k2.script[("fc", "scan")] = ms.Reply(0, {"fc_cmd": "scan"})
        with tempfile.TemporaryDirectory() as d:
            out = ms.t_fc_scan(k2, {}, d, None)
        self.assertEqual(out["verdict"], "accepted QC2")
        self.assertEqual(out["items"]["fcscan:QC2"], "accepted")
        self.assertEqual(out["items"]["fcscan:UFCS"], "no_reply")
        self.assertEqual(out["items"]["fcscan:release"], "5V")
        self.assertIn(("fc", "reset"), k2.calls)
        self.assertGreaterEqual(len(reads), 3)

    def test_a_scan_that_never_started_ends_with_its_reason(self):
        # a dark port: the K2 waits for VBUS first (scan running), then gives up; done never comes
        k2 = FakeK2()
        reads = []

        def status(k):
            reads.append(1)
            up = len(reads) < 5
            return ms.Reply(0, {"state": "negotiating" if up else "idle", "vbus_mv": 20, "fail": "none" if up else "no VBUS",
                                "scan": {"running": up, "done": False, "step": 0, "results": []}})
        k2.script[("fc", "status")] = status
        k2.script[("fc", "scan")] = ms.Reply(0, {"fc_cmd": "scan"})
        t0 = k2.t
        with tempfile.TemporaryDirectory() as d:
            out = ms.t_fc_scan(k2, {}, d, None)
        self.assertEqual(out["verdict"], "failed: no VBUS")
        self.assertEqual(out["items"]["fcscan:start"], "failed: no VBUS")
        self.assertLess(k2.t - t0, 30)


if __name__ == "__main__":
    unittest.main()
