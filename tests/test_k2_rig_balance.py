#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/k2_rig.py balance without a K2: the coverage walk, and against a simulated multi-port charger (sim_charger.py) the
explorer and every finding it may report, with the findings each charger must not get."""
import atexit
import json
import os
import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
sys.path.insert(0, HERE)
import k2_rig as rig  # noqa: E402
import k2_rig_balance as balance  # noqa: E402
import k2_rig_explore as explore  # noqa: E402
from sim_charger import SimEnv  # noqa: E402

QUIET = ("state", "ping", "pdos", "pd status", "identity", "lease")
RUN_DIR = Path(tempfile.mkdtemp(prefix="k2_bal_"))
atexit.register(shutil.rmtree, RUN_DIR, True)
RUNS = {}   # one recording per scenario, for the classes here and tests/test_k2_rig_model.py (tools/py_tests.py runs both in one process)


def recorded(policy, *extra, n=2, detach=True, window="default"):
    """(rc, env, said, rig.json, balance.json, its directory): read only, copy the directory to write in it."""
    key = (policy, extra, n, detach, window)
    if key not in RUNS:
        env = SimEnv(policy, detach)
        if window != "default":
            env.window = window
        out = RUN_DIR / f"r{len(RUNS)}"
        RUNS[key] = (*run(policy, out, *extra, n=n, env=env), out)
    return RUNS[key]


def run(policy, out, *extra, n=2, detach=True, env=None):
    env = env or SimEnv(policy, detach)
    said = []
    env.say = said.append
    units = ["--a", "1-1", "--b", "1-2"] + (["--c", "1-3"] if n == 3 else [])
    args = ["balance", *units, "--out", str(out), "--seed", "7", *extra]
    if "--repeats" not in extra and "--minutes" not in extra:
        args += ["--repeats", "1"]
    if "--races" not in extra:
        args += ["--races", "4"]
    rc = rig.main(args, env=env)
    d = json.loads((out / "rig.json").read_text()) if (out / "rig.json").exists() else None
    b = json.loads((out / "balance.json").read_text()) if (out / "balance.json").exists() else None
    return rc, env, said, d, b


class Plan(unittest.TestCase):
    def test_every_transition_is_taken_the_asked_number_of_times(self):
        for n, mid, count in ((1, False, 5), (2, False, 30), (3, False, 135), (2, True, None)):
            walk = balance.plan(n, mid, 3, 1)
            p = balance.Planner(n, mid, 3, 1)
            state = ("off",) * n
            steps = 0
            while True:
                path = p.path(state)
                if not path:
                    break
                for unit, action in path:
                    p.took(state, unit, action)
                    state = balance.apply(state, unit, action)
                    steps += 1
            self.assertEqual(p.done(), p.total())
            self.assertEqual(steps, walk["steps"])
            self.assertEqual(walk["transitions"], p.total() // 3)
            if count:
                self.assertEqual(walk["transitions"], count)

    def test_the_seed_repeats_the_walk(self):
        def walk(seed):
            p, state, out = balance.Planner(2, False, 1, seed), ("off", "off"), []
            while p.path(state):
                for unit, action in p.path(state):
                    p.took(state, unit, action)
                    state = balance.apply(state, unit, action)
                    out.append((unit, action))
            return out

        self.assertEqual(walk(3), walk(3))
        self.assertNotEqual(walk(3), walk(4))

    def test_a_detach_from_idle_and_from_the_best_offer_are_both_walked(self):
        p = balance.Planner(1, False, 1, 0)
        self.assertEqual(sorted(balance.actions("idle")), ["ask", "detach"])
        self.assertIn("detach", balance.actions("max"))
        self.assertEqual(p.total(), 5)

    def test_a_reboot_detach_takes_longer(self):
        walk = balance.plan(2, False, 3, 7)
        self.assertGreater(balance.estimate_s(walk, 10, "reboot"), balance.estimate_s(walk, 10, "detach"))


class Words(unittest.TestCase):
    def test_a_change_of_many_currents_is_said_once(self):
        a = ["fixed 5 V 3 A", "fixed 9 V 3 A", "fixed 20 V 5 A"]
        b = ["fixed 5 V 1.5 A", "fixed 9 V 1.5 A", "fixed 20 V 2.5 A"]
        self.assertEqual(balance.diff_words(a, b), "less current on 3 offers, such as fixed 20 V 5 A to 2.5 A")

    def test_one_changed_offer_and_a_new_one(self):
        self.assertEqual(balance.diff_words(["fixed 5 V 3 A"], ["fixed 5 V 2 A", "fixed 9 V 2 A"]),
                         "fixed 5 V 3 A to 2 A; gained fixed 9 V 2 A")


class Joins(unittest.TestCase):
    """What the second port got, by what the first had done: the shape of two Baseus 140W runs, where no time limit holds."""

    def test_released_times_that_overlap_make_no_threshold(self):
        def join(since, w, level="idle"):
            return {"since": since, "level": level, "w": (60.0, w), "n": 1}
        joins = [join(s, 40.05) for s in (2.3, 6.3)] + [join(s, 60.0) for s in (8.8, 11.2, 12.8, 13.8, 15.0, 15.8)]
        joins += [join(s, 40.05) for s in (8.4, 11.6, 18.7)]
        said = balance._after_release(joins, lambda w: f"{w[1]:g} W", (60.0, 60.0))
        self.assertEqual(said, "after the first released it, 40.05 W in 3 of 3 up to 8.4 s after; from 8.8 to 18.7 s after, "
                               "60 W in 6 of 8 and 40.05 W at 11.6 and 18.7 s, so there is no fixed time")


class Returns(unittest.TestCase):
    """A port had its watts all along and only its list came back: say what came back."""

    def test_what_came_back_is_named(self):
        full = ["fixed 5 V 3 A", "fixed 20 V 3 A", "pps 5-21 V 3 A"]
        shared = ["fixed 5 V 3 A", "fixed 12 V 3 A", "fixed 20 V 3 A", "pps 5-16 V 3 A"]
        states = [{"ports": {"A": "off", "B": "idle"}, "consistent": True,
                   "variants": [{"w": {"A": None, "B": 60.0}, "offers": {"A": None, "B": full}}]}]

        def left(before_w, offers):
            e = {"role": "other", "w_before": before_w, "w_after": 60.0, "offers_before": offers, "offers_after": full,
                 "epr_before": False, "epr_after": True, "total_ms": 1500.0}
            return {"action": "detach", "part": "cover", "failed": False, "actor": "A", "after": {"A": "off", "B": "idle"},
                    "units": {"B": e}}
        lower = ["fixed 5 V 3 A", "fixed 20 V 2 A"]
        out, told = balance._find_return([left(60.0, shared), left(40.05, lower)], states, {"A": "A", "B": "B"})
        self.assertEqual(told, {("A", "B")})
        self.assertIn("After A leaves, B has its full list again, with the EPR-capable bit and PPS 5-21 V back", out[0])
        self.assertIn("(in place of 12 V and PPS 5-16 V)", out[0])
        self.assertIn("In 1 of 2 its watts came back too (40 to 60 W); in the other 1 it had 60 W all along.", out[0])
        out, told = balance._find_return([left(60.0, shared)], states, {"A": "A", "B": "B"})
        self.assertIn("It had 60 W all along (n=1).", out[0])
        out, told = balance._find_return([left(40.05, lower)], states, {"A": "A", "B": "B"})
        self.assertEqual((out[0].split(":")[0], told), ("After A leaves, B gets its full 60 W back", set()))


class Findings(unittest.TestCase):
    def test_a_race_that_ends_differently_is_named(self):
        race = {"n": 9, "cause": "race: A attaches and B asks its best, 40 ms apart", "state": "A idle at 5 V, B holding its best offer",
                "seen": "A 65 W, B 35 W", "expected": "A 50 W, B 50 W", "same": False, "settled": True}
        text = "\n".join(balance._find_races([race]))
        self.assertIn("A race ended differently (step 9, A attaches and B asks its best, 40 ms apart)", text)
        self.assertNotIn("All 1 races", text)


def unit(volts, rows=()):
    """One unit holding 5 V before t = 10, then these (seconds after 10, mV) VBUS readings."""
    events = [{"unit": "A", "t": 1.0, "event": "contract_made", "pos": 1, "mv": 5000, "ma": 3000},
              {"unit": "A", "t": 1.0, "event": "offers", "new": ["fixed 5 V 3 A"], "new_w": 15.0}]
    trace = [{"unit": "A", "kind": "trace", "t": t, "mv": mv} for t, mv in [(9.0, 5080)] + [(10 + s, v) for s, v in volts]]
    return balance.Unit("A", {}, sorted(trace + list(rows), key=lambda r: r["t"]), events)


def seen(u, own=None):
    return balance.effects(u, 10.0, 15.0, True, True, own, 0.0)


def new_list(s):
    return {"unit": "A", "kind": "trace", "t": 10 + s, "type": "RX", "text": "RX        SOP  Source_Capabilities"}


class Dips(unittest.TestCase):
    """A sag that comes back is not the reaction: the list, the reset or the cut after it is."""

    def test_the_reaction_is_the_new_list_after_the_dip(self):
        ready = {"unit": "A", "kind": "trace", "t": 12.15, "type": "RX", "text": "RX        SOP  PS_RDY"}
        e = seen(unit([(0.052, 4420), (0.252, 5070)], [new_list(2.01), ready]))
        self.assertEqual((e["react_ms"], e["renegotiate_ms"]), (2010.0, 140.0))
        self.assertEqual(e["dip"], {"low_mv": 4420, "at_ms": 52, "ms": 200, "max_ms": None, "res_ms": 50})
        self.assertEqual(e["method"], "new list, contract kept")

    def test_a_dip_alone_has_its_own_method_and_no_times(self):
        e = seen(unit([(0.055, 4400), (0.25, 4920)]))
        self.assertEqual(e["method"], "a VBUS dip, no new list")
        self.assertEqual((e["react_ms"], e["renegotiate_ms"], e["total_ms"]), (None, None, None))
        self.assertEqual((e["dip"]["low_mv"], e["dip"]["ms"]), (4400, 195))

    def test_half_a_volt_is_a_dip_from_either_level(self):
        for low in (4395, 4416, 4420):   # the real sag sits at the 500 mV edge of a level change
            self.assertIsNotNone(seen(unit([(0.05, low), (0.25, 5080)]))["dip"], low)
        self.assertEqual(seen(unit([(0.05, 4900), (0.25, 5080)]))["method"], "nothing")

    def test_a_level_that_stays_down_is_a_move_not_a_dip(self):
        e = seen(unit([(0.1, 4400)]))
        self.assertEqual((e["method"], e["react_ms"], e["dip"]), ("VBUS moved, no new list", 100.0, None))

    def test_a_cut_is_the_reaction_and_takes_the_dip_before_it(self):
        e = seen(unit([(0.05, 4400), (0.3, 1000), (1.0, 5080)]))
        self.assertEqual((e["method"], e["react_ms"], e["dip"]), ("supply cut", 300.0, None))
        self.assertEqual(e["dark_ms"], 700)

    def test_a_sag_only_a_window_s_minimum_saw(self):
        window = {"unit": "A", "kind": "power", "t": 10.2, "valid": True, "vbus_mv": 5080, "vbus_min": 4400, "span_ms": 20}
        e = seen(unit([], [window]))
        self.assertEqual(e["method"], "a VBUS dip, no new list")
        self.assertEqual((e["dip"]["ms"], e["dip"]["max_ms"], e["dip"]["low_mv"]), (None, 20, 4400))


class Sim(unittest.TestCase):
    """One run per charger, shared by its checks."""

    def get(self, policy, n=2, *extra, detach=True):
        return recorded(policy, *extra, n=n, detach=detach)

    def findings(self, policy, n=2, **kw):
        rc, env, said, d, b, out = self.get(policy, n, **kw)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        return "\n".join(b["findings"]), b, d

    def methods(self, b):
        return {m for g in b["timing"] if g["role"] == "other" for m in g["methods"]}

    def assert_none(self, text, *words):
        for w in words:
            self.assertNotIn(w, text)

    def test_an_even_split_is_symmetric_and_cuts_nothing(self):
        text, b, d = self.findings("even")
        self.assertIn("A and B are treated the same: with both in use each offers 50 W", text)
        self.assertIn("What the ports ask does not change the offers", text)
        self.assertIn("A gets its full 100 W back", text)
        self.assertIn("No power was cut on any other port", text)
        self.assert_none(text, "priority", "differed between visits", "supply cut", "Hard Reset", "still changing")
        self.assertEqual(self.methods(b) - {"nothing"}, {"new list, contract kept", "new list, contract changed"})
        self.assertEqual({s["label"] for s in b["splits"]}, {"all ports free", "A 100 W", "B 100 W", "A 50 W, B 50 W"})
        self.assertTrue(all(s["consistent"] for s in b["states"]))
        self.assertEqual(b["run"]["covered"], b["run"]["total"])
        for g in b["timing"]:
            if g["role"] == "other" and g["action"] in ("attach", "detach") and g["react_ms"]:
                self.assertLess(g["react_ms"]["max"], 1500)
                self.assertIsNone(g["dark_ms"])

    def test_an_idle_port_that_sags_is_one_rule(self):
        text, b, d = self.findings("dip")
        self.assertIn("VBUS dips on a port idle at 5 V: every time the other one", text)
        self.assertNotIn("sometimes", text)
        self.assertIn("never when it attaches", text)
        self.assertIn("A port holding its best offer never did", text)
        self.assertIn("down to 4.40 V for", text)
        self.assertIn("a dip may be deeper than read", text)
        self.assertIn("no Hard Reset, and VBUS never went under 4 V", text)
        self.assertNotIn("VBUS moved", text)
        self.assertIn("a VBUS dip, no new list", self.methods(b))
        left = [g for g in b["timing"] if g["role"] == "other" and g["action"] == "detach"]
        self.assertTrue(any(g["dips"] for g in left))
        for g in left:   # the list comes 2 s later: the dip before it is not the reaction
            self.assertGreater(g["react_ms"]["min"], 1900)
        self.assertIn("a VBUS dip in", "\n".join(balance.report_lines(b)))

    def test_a_priority_port_is_named(self):
        text, b, d = self.findings("priority")
        self.assertIn("A has fixed priority over B: with both in use A offers 100 W and B 30 W", text)
        self.assertNotIn("treated the same", text)
        self.assertNotIn("differed between visits", text)

    def test_order_matters(self):
        text, b, d = self.findings("order")
        self.assertIn("the order or the history matters", text)
        self.assertNotIn("fixed priority", text)
        self.assertTrue(any(not s["consistent"] for s in b["states"]))

    def history(self, window):
        rc, env, said, d, b, _ = recorded("history", "--repeats", "3", window=window)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        return "\n".join(b["findings"]), b

    def test_a_split_by_what_the_first_port_did_is_named_with_its_bounds(self):
        text, b = self.history(4.0)
        self.assertIn("With two ports in use the offers depend on what happened before, and it is settled when the second port "
                      "attaches", text)
        self.assertRegex(text, r"the second port to attach gets 60 W in (\d+) of \1 where the first had not asked for its best "
                               r"since it attached; 40 W in (\d+) of \2 where the first held its best; after the first released it, ")
        bounds = re.search(r"40 W in (\d+) of \1 up to ([\d.]+) s after, 60 W in (\d+) of \3 from ([\d.]+) s after", text)
        self.assertLess(float(bounds[2]), 4.0)
        self.assertGreater(float(bounds[4]), 4.0)
        self.assertIn("stays until a port leaves", text)
        self.assert_none(text, "the order or the history matters", "no simple rule", "differed between visits", "fixed time")
        when = [v.get("when", "") for s in b["states"] if not s["consistent"] for v in s["variants"]]
        self.assertTrue(any("B attached: A held its best" in w for w in when), when)
        self.assertTrue(any("A had not asked" in w for w in when), when)

    def test_a_split_by_what_the_first_port_holds(self):
        text, b = self.history(0.5)
        self.assertRegex(text, r"40 W in (\d+) of \1 where the first held its best; after the first released it, 60 W in (\d+) of \2, ")

    def test_no_simple_rule_is_said_so(self):
        text, b = self.history(None)
        self.assertIn("no simple rule", text)
        self.assertNotIn("it is settled when", text)
        self.assertIn("the offers differed between visits", text)

    def test_a_split_by_what_is_asked(self):
        text, b, d = self.findings("request")
        self.assertIn("What the ports ask changes the split", text)
        self.assertNotIn("does not change the offers", text)

    def test_a_supply_cut_with_its_length(self):
        text, b, d = self.findings("cut")
        self.assertIn("supply cut, Rp gone", self.methods(b))
        self.assertIn("VBUS under 4 V for 2 s", text)
        cuts = [g for g in b["timing"] if g["role"] == "other" and g["action"] == "attach" and g["dark_ms"]]
        self.assertTrue(cuts)
        for g in cuts:
            self.assertAlmostEqual(g["dark_ms"]["median"], 2000, delta=100)
        self.assertIn("No power was cut when A detaches or B detaches", text)
        self.assertNotIn("Hard Reset", text)

    def test_a_hard_reset_on_change(self):
        text, b, d = self.findings("hardreset")
        self.assertIn("Hard Reset", self.methods(b))
        self.assertIn("got a Hard Reset", text)
        self.assertNotIn("supply cut", text)

    def test_a_charger_that_never_settles(self):
        text, b, d = self.findings("never")
        self.assertIn("still changing after 15 s", text)
        self.assertNotIn("the order or the history matters", text)

    def test_two_ports_that_take_each_others_supply_stop_the_run(self):
        rc, env, said, d, b, out = self.get("kill")
        self.assertEqual((rc, d["status"]), (1, "failed"))
        self.assertIn("lost its supply a second time", d["reason"])
        attaches = [w for _, w in env.log if w == "pd attach"]
        self.assertLess(len(attaches), 20)
        self.assertTrue(all(r.stopped for r in env.recorders))

    def test_three_ports(self):
        text, b, d = self.findings("even", n=3)
        self.assertIn("All three ports are treated the same: with any two in use each offers 50 W", text)
        self.assertIn("The split follows the number of ports in use, whichever they are: 1 port in use: 100 W each, "
                      "2 ports in use: 50 W each, 3 ports in use: 33 W each", text)
        self.assertNotIn("priority", text)
        self.assertEqual(len(b["states"]), 27)
        self.assertTrue(all(s["consistent"] for s in b["states"]))
        self.assertIn("A 33 W, B 33 W, C 33 W", {s["label"] for s in b["splits"]})

    def test_the_9_v_state(self):
        rc, env, said, d, b, out = self.get("even", 2, "--mid")
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        self.assertTrue(b["run"]["mid"])
        self.assertIn("mid", {level for s in b["states"] for level in s["ports"].values()})
        self.assertTrue(any(s["args"].get("mv") == 9000 for s in d["steps"] if s["action"] == "ask"))

    def test_older_firmware_detaches_by_reboot(self):
        rc, env, said, d, b, out = self.get("even", 2, detach=False)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        self.assertIn(("1-1", "reboot"), env.log)
        for port in ("1-1", "1-2"):   # tried once, then the reboot
            self.assertEqual(env.log.count((port, "pd detach")), 1)
        self.assertEqual({u["detach_with"] for u in d["units"].values()}, {"reboot"})
        self.assertIn("this firmware has no `pd detach`, detaching by reboot", "\n".join(said))
        self.assertIn("A and B are treated the same", "\n".join(b["findings"]))

    def test_only_what_a_normal_device_does(self):
        for policy in ("even", "priority"):
            rc, env, *_ = self.get(policy)
            for _, words in env.log:
                if words in QUIET:
                    continue
                self.assertRegex(words, r"^(pd attach|pd release|pd detach|reboot|pd request 1|pd request [1-7] --confirm)$")

    def test_the_run_ends_with_every_port_at_5_v(self):
        rc, env, said, d, b, out = self.get("even")
        self.assertEqual(d["steps"][-1]["action"], "cleanup")
        self.assertEqual({p: v for p, v in env.want.items() if p != "1-3"}, {"1-1": 5000, "1-2": 5000})
        self.assertEqual(sorted(env.on), ["1-1", "1-2"])

    def test_the_plan_is_said_before_anything_starts(self):
        rc, env, said, d, b, out = self.get("even")
        self.assertIn("seed 7: 2 ports, states off, idle, max; 30 transitions x 1", said[0])
        self.assertRegex(said[1], r"about \d+ min with `pd detach`, \d+ min where a detach needs a reboot")
        self.assertTrue(any(line.startswith("step 2 ") and "covered 2/30" in line for line in said))
        self.assertEqual(b["run"]["seed"], 7)

    def test_the_report_rebuilds_from_the_recording(self):
        rc, env, said, d, b, out = self.get("even")
        before = (out / "balance.json").read_text(), (out / "report.md").read_text()
        rig.build(out)
        self.assertEqual(((out / "balance.json").read_text(), (out / "report.md").read_text()), before)
        self.assertIn("## Balance", before[1])
        self.assertIn(balance.LIMIT, before[1])


class Stops(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="k2_bal_"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_ctrl_c_ends_with_every_port_at_5_v(self):
        env = SimEnv("even")
        sleep, done = env.sleep, []

        def until(s):
            sleep(s)
            if env.t > 1040 and not done:
                done.append(True)
                raise KeyboardInterrupt
        env.sleep = until
        rc, env, said, d, b = run("even", self.tmp / "o", env=env)
        self.assertEqual((rc, d["status"], d["reason"]), (0, "stopped", "interrupted"))
        self.assertEqual(d["steps"][-1]["action"], "cleanup")
        self.assertEqual(sorted(env.on), ["1-1", "1-2"])
        self.assertEqual(env.want["1-1"], 5000)
        self.assertTrue(all(r.stopped for r in env.recorders))

    def test_minutes_stop_the_walk_in_time(self):
        rc, env, said, d, b = run("even", self.tmp / "o", "--minutes", "2", "--races", "2")
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        self.assertLess(d["duration_s"], 2 * 60 + 40)
        self.assertGreater(d["duration_s"], 60)
        self.assertEqual(b["run"]["minutes"], 2)
        self.assertEqual(len([s for s in d["steps"] if s["action"] == "race"]), 2)

    def test_an_idle_port_stays_attached_past_30_s_after_a_release(self):
        env = SimEnv("even")
        rc, env, said, d, b = run("even", self.tmp / "o", env=env)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        sent = [w for _, w in env.log]
        end = next(i for i, w in enumerate(sent) if w == "pd release")
        self.assertIn("pd request 1", sent[:end])
        self.assertEqual(set(sent[end:]) - {"pd release", "pd attach", "lease", "state", "pd status"}, set(), "release only at the end")
        self.assertFalse([t for t in b["transitions"] if t["left"]])
        for port in ("1-1", "1-2"):   # a bare release is still what ends the run: the K2 leaves 30 s later
            self.assertIn(port, env.unused)

    def test_a_port_that_leaves_by_itself_is_noticed_with_the_reason(self):
        env = SimEnv("even")
        send, done = env.run, []

        def forgets(port, words):
            res = send(port, words)
            if words == ["pd", "request", "1"] and not done:   # this K2 lets go at once, hold or not
                done.append(port)
                env.held.discard(port)
                env.unused[port] = env.t + 0.5
            return res
        env.run = forgets
        rc, env, said, d, b = run("even", self.tmp / "o", env=env)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        unit = {"1-1": "A", "1-2": "B"}[done[0]]
        gone = [t for t in b["transitions"] if t["left"]]
        self.assertEqual(len(gone), 1)
        self.assertEqual(gone[0]["left"], {unit: "Contract released: Rd off, unused for 30 s"})
        self.assertEqual(gone[0]["after"][unit], "off")
        text = "\n".join(b["findings"])
        self.assertIn(f"{unit} left the charger by itself 1 time", text)
        self.assertIn("unused for 30 s", text)
        self.assertNotIn("did not go through", text)
        self.assertNotIn("supply", text)
        self.assertTrue(any("left the charger by itself" in n for n in d["notes"]), d["notes"])
        self.assertEqual(env.held, set())

    def cables(self, name, *extra):
        env = SimEnv("even")
        env.needs_cable, env.has_cable = True, {"1-1", "1-2"}
        rc, env, said, d, b = run("even", self.tmp / name, *extra, env=env)
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        return env, d, b

    def test_the_cable_the_ports_presented_is_said(self):
        env, d, b = self.cables("all", "--cable", "epr-50v")
        self.assertEqual(b["cables"], {"A": "EPR 50V 5A", "B": "EPR 50V 5A"})
        self.assertEqual(b["findings"][0], "Every port presented the EPR 50V 5A cable (the K2's own e-marker, no real cable). "
                                           "The charger read it on A and B.")
        alone = next(s for s in b["states"] if s["text"] == "A idle at 5 V")
        self.assertIn("fixed 20 V 5 A", alone["variants"][0]["offers"]["A"])
        self.assertEqual(set(env.cable.values()), {"none"}, "taken off at the end")
        env, d, b = self.cables("none")
        self.assertNotIn("cable", " ".join(b["findings"]))
        alone = next(s for s in b["states"] if s["text"] == "A idle at 5 V")
        self.assertIn("fixed 20 V 3 A", alone["variants"][0]["offers"]["A"])

    def test_ports_with_different_cables_are_never_compared_without_saying_so(self):
        env, d, b = self.cables("one", "--cable-a", "epr-50v")
        self.assertTrue(b["findings"][0].startswith("The ports did not present the same cable (A: EPR 50V 5A, B: none)"),
                        b["findings"][0])

    def test_a_refusal_in_a_race_is_recorded_and_the_walk_goes_on(self):
        env = SimEnv("even")
        pair, turned = env.pair, []

        def scan(port1, words1, port2, words2, gap_s):
            for i, (port, words) in enumerate(((port1, words1), (port2, words2))):
                if words == ["pd", "detach"] and not turned:
                    turned.append(port)
                    other = env.run(*((port2, words2) if i == 0 else (port1, words1)))
                    no = (5, None, "refused: pd detach: a run or scan owns the ports; nothing changed")
                    return [no, other] if i == 0 else [other, no]
            return pair(port1, words1, port2, words2, gap_s)
        env.pair = scan
        rc, env, said, d, b = run("even", self.tmp / "o", "--races", "8", env=env)
        self.assertTrue(turned, "no race tried a detach")
        self.assertEqual((rc, d["status"]), (0, "ok"), d["reason"])
        self.assertEqual(len([s for s in d["steps"] if s["action"] == "race"]), 8)
        text = "\n".join(b["findings"])
        self.assertIn("The K2 refused 1 action in a race, and the walk went on", text)
        self.assertNotIn("did not go through", text)
        t = next(t for t in b["transitions"] if t["refused"])
        self.assertIn("(refused)", t["cause"])
        unit = t["refused"][0][0]
        self.assertEqual(t["after"][unit], t["before"][unit], "a refused action changes nothing")
        self.assertEqual(env.held, set())

    def test_vbus_over_the_abort_limit_stops_the_run(self):
        env = SimEnv("even")
        tell = env.tell

        def hot(port, when, words):
            tell(port, when, words)
            if env.t > 1030:
                env.volts(port, when + 0.05, 60000)
        env.tell = hot
        rc, env, said, d, b = run("even", self.tmp / "o", env=env)
        self.assertEqual((rc, d["status"]), (1, "failed"))
        self.assertIn("abort limit", d["reason"])

    def test_bad_arguments(self):
        env = SimEnv("even")
        for extra in (["--repeats", "0"], ["--minutes", "0"], ["--races", "-1"]):
            self.assertEqual(rig.main(["balance", "--a", "1-1", "--out", str(self.tmp / "o"), *extra], env=env), 2, extra)
        self.assertEqual(env.log, [])

    def test_dry_run_touches_nothing(self):
        env = SimEnv("even")
        said = []
        env.say = said.append
        self.assertEqual(rig.main(["balance", "--a", "1-1", "--b", "1-2", "--out", str(self.tmp / "o"), "--dry-run"], env=env), 0)
        self.assertEqual(env.log, [])
        self.assertFalse((self.tmp / "o").exists())
        self.assertIn("about", said[1])


class Recording(unittest.TestCase):
    def test_a_line_written_in_two_parts_is_read_once(self):
        with tempfile.TemporaryDirectory() as d:
            tail = explore.Tail(Path(d))
            line = json.dumps({"kind": "power", "valid": True, "vbus_mv": 5000, "wall": 3.0}) + "\n"
            with open(Path(d) / "power.jsonl", "w") as f:
                f.write(line[:10])
                f.flush()
                tail.poll()
                self.assertIsNone(tail.vbus)
                f.write(line[10:])
                f.flush()
                tail.poll()
            self.assertEqual((tail.vbus, tail.active), (5000, 3.0))


class Epr(unittest.TestCase):
    """--epr against a charger with an EPR list, one that refuses EPR mode and one without EPR."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name) / "run"

    def test_the_epr_list_is_asked_for_before_the_best_offer_is_picked(self):
        rc, env, said, d, b = run("epr", self.out, "--epr", "--races", "0")
        self.assertEqual((rc, d["status"], d["notes"]), (0, "ok", []))
        sent = [w for p, w in env.log if p == "1-1" and w.split()[0] == "pd" and w not in QUIET]
        first = sent.index("pd request 0 --confirm")
        self.assertEqual(sent[first + 1], "pd request 8 --confirm")
        self.assertIn("pd request 4 --confirm", sent, "20 V stays a state of its own")
        after = sent[sent.index("pd release"):]
        self.assertEqual(after[1], "pd request 1", "it leaves EPR mode, then holds 5 V")
        self.assertEqual(b["run"]["covered"], b["run"]["total"])
        for t in b["transitions"]:
            for u, e in t["units"].items():
                if t["after"][u] == "epr":
                    self.assertIn(e["w_after"], (140.0, 120.12), "the offers of a port in EPR mode are the EPR list's")
        self.assertTrue(any(re.search(r"stayed in it in (\d+) of \1: its offer went from 140 to 120 W", f) for f in b["findings"]))

    def test_the_plan_counts_the_epr_state_and_says_what_a_charger_may_leave_out(self):
        env = SimEnv("epr")
        env.say = (said := []).append
        self.assertEqual(rig.main(["balance", "--a", "1-1", "--b", "1-2", "--epr", "--dry-run", "--seed", "7", "--repeats", "2"], env=env), 0)
        self.assertEqual(env.log, [])
        full, alone = balance.plan(2, False, 2, 7, True), balance.plan(2, False, 2, 7, True, True)
        self.assertEqual((full["transitions"], alone["transitions"]), (64, 54))
        self.assertIn(f"states off, idle, max, epr; with EPR offered in every state: 64 transitions x 2 = {full['steps']} steps", said[0])
        self.assertIn(f"with EPR offered only to a port that is alone in use: 54 transitions x 2 = {alone['steps']} steps", said[2])
        self.assertIn("pd request 0 --confirm", said[-1])

    def test_a_refused_entry_is_said_and_the_walk_goes_on(self):
        rc, env, said, d, b = run("eprno", self.out, "--epr", "--races", "0")
        self.assertEqual((rc, d["status"]), (0, "ok"))
        self.assertTrue(any("EPR mode not entered: no EPR list 5 s after `pd request 0`" in n for n in d["notes"]))
        report = (self.out / "report.md").read_text()
        self.assertIn("EPR was asked for and not reached in 2 of 2 tries", report)
        self.assertIn("no port held more than 20 V", report)

    def test_a_charger_without_epr_is_said(self):
        rc, env, said, d, b = run("even", self.out, "--epr", "--races", "0")
        self.assertEqual(rc, 0)
        self.assertNotIn("pd request 0 --confirm", [w for _, w in env.log])
        self.assertIn("--epr was asked for, but no port offered EPR: nothing above 20 V was asked.", (self.out / "report.md").read_text())
        self.assertEqual(b["run"]["total"], 30, "as without --epr")

    def test_a_scenario_ask_reads_the_epr_list_too(self):
        env = SimEnv("epr")
        env.say = lambda text: None
        rc = rig.main(["run", "ask", "--a", "1-1", "--b", "1-2", "--out", str(self.out)], env=env)
        self.assertEqual(rc, 0)
        self.assertNotIn(("1-2", "pd request 0 --confirm"), env.log)
        env, out = SimEnv("epr"), self.out.with_name("two")
        env.say = lambda text: None
        steps = self.out.with_name("s.json")
        steps.write_text(json.dumps({"steps": [{"unit": "B", "action": "attach"}, {"unit": "B", "action": "ask"}, {"unit": "A", "action": "attach"}]}))
        self.assertEqual(rig.main(["run", str(steps), "--a", "1-1", "--b", "1-2", "--out", str(out), "--epr"], env=env), 0)
        self.assertIn(("1-2", "pd request 0 --confirm"), env.log)
        b = json.loads((out / "balance.json").read_text())
        self.assertEqual([t["after"]["B"] for t in b["transitions"]], ["idle", "epr", "epr"])
        self.assertEqual(b["transitions"][-1]["units"]["B"]["w_after"], 120.12)

if __name__ == "__main__":
    unittest.main()
