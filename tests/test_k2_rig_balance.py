#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/k2_rig.py balance without a K2: the coverage walk, and against a simulated multi-port charger (sim_charger.py) the
explorer and every finding it may report, with the findings each charger must not get."""
import json
import os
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


class Findings(unittest.TestCase):
    def test_a_race_that_ends_differently_is_named(self):
        race = {"n": 9, "cause": "race: A attaches and B asks its best, 40 ms apart", "state": "A idle at 5 V, B holding its best offer",
                "seen": "A 65 W, B 35 W", "expected": "A 50 W, B 50 W", "same": False, "settled": True}
        text = "\n".join(balance._find_races([race]))
        self.assertIn("A race ended differently (step 9, A attaches and B asks its best, 40 ms apart)", text)
        self.assertNotIn("All 1 races", text)


class Sim(unittest.TestCase):
    """One run per charger, shared by its checks."""

    cache = {}

    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="k2_bal_"))

    @classmethod
    def tearDownClass(cls):
        cls.cache.clear()
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def get(self, policy, n=2, *extra, detach=True):
        key = (policy, n, extra, detach)
        if key not in self.cache:
            out = self.tmp / f"r{len(self.cache)}"
            self.cache[key] = (*run(policy, out, *extra, n=n, detach=detach), out)
        return self.cache[key]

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
                self.assertRegex(words, r"^(pd attach|pd release|pd detach|reboot|pd request [1-7] --confirm)$")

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


if __name__ == "__main__":
    unittest.main()
