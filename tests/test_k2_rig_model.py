#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/k2_rig_model.py: the lookup behind the page's charger diagram, on steps of real chargers (rig_fixture.py) and on the
simulated ones (sim_charger.py), and that a run writes its page with no other input."""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
sys.path.insert(0, HERE)
import k2_rig as rig  # noqa: E402
import k2_rig_model as model  # noqa: E402
from rig_fixture import load  # noqa: E402
from sim_charger import SimEnv  # noqa: E402
from test_k2_rig_balance import run  # noqa: E402


def moves(b, start):
    return {k: m for k, m in b["model"]["moves"].items() if k.startswith(start)}


def outcomes(m):
    cases = m["cases"] if m["same"] else [c for cs in m["by"].values() for c in cs]
    return [o for c in cases for o in c["outcomes"]]


def splits(b):
    return {r["cond"]: [(s["w"], s["n"]) for s in r["splits"]] for r in b["summary"]["rows"]}


class Real(unittest.TestCase):
    def test_every_answer_is_a_recorded_step_with_its_counts(self):
        for name in ("history", "history-time", "splitter"):
            b = load(name)
            steps = {t["n"]: t for t in b["transitions"]}
            for key, m in b["model"]["moves"].items():
                levels, act, _ = key.split("|")
                seen = [n for o in outcomes(m) for n in o["steps"]]
                self.assertEqual(len(seen), m["n"], key)
                self.assertEqual(len(set(seen)), len(seen), key)
                for n in seen:
                    self.assertEqual(",".join(steps[n]["before"].values()), levels)
                    self.assertEqual(f"{steps[n]['actor']} {steps[n]['action']}", act)
                for o in outcomes(m):
                    self.assertEqual(o["n"], len(o["steps"]))

    def test_what_the_first_port_did_decides_the_join(self):
        b = load("history")
        self.assertEqual(b["schema"], model.SCHEMA)
        (join,) = moves(b, "idle,off|B attach|").values()
        self.assertFalse(join["same"])
        self.assertEqual({o["ports"]["B"]["w"] for c in join["by"]["A:n"] for o in c["outcomes"]}, {60.0})
        soon, late = join["by"]["A:R"]
        self.assertLess(soon["to"], late["from"])
        self.assertEqual([o["ports"]["B"]["w"] for o in soon["outcomes"] + late["outcomes"]], [40.05, 60.0])
        (held,) = moves(b, "max,off|B attach|").values()
        self.assertTrue(held["same"] and held["strict"])
        said = held["cases"][0]["outcomes"][0]["say"]
        self.assertRegex(said, r"^P2 plugged in: P1 kept 60 W and lost EPR after 0\.2\d s; P2 got 40 W\.$")
        self.assertEqual(b["summary"]["kind"], "history")
        self.assertEqual([len(r) for r in splits(b).values()], [1, 2, 1])
        self.assertIn("EPR is offered only while one port is in use.", b["summary"]["lead"])

    def test_recordings_that_disagree_are_counted_likeliest_first(self):
        b = load("history-time")
        (join,) = moves(b, "idle,off|B attach|").values()
        soon, late = join["by"]["A:R"]
        self.assertEqual((soon["from"], soon["to"], soon["n"]), (6.3, 6.3, 1))
        self.assertEqual([(o["label"], o["n"]) for o in late["outcomes"]], [("P2 60 W", 5), ("P2 40 W", 2)])
        forget = b["summary"]["forget"]
        self.assertEqual(len(forget["dots"]), 8)
        self.assertIn("no fixed limit", forget["title"])
        self.assertIn("60 W in 5 of 7", forget["text"])

    def test_an_even_splitter_has_no_history_and_no_dot_plot(self):
        b = load("splitter")
        self.assertTrue(all(m["same"] and not m["strict"] for m in b["model"]["moves"].values()))
        self.assertEqual((b["summary"]["kind"], b["summary"]["forget"]), ("even", None))
        self.assertEqual(list(splits(b).values()), [[([17.0, 17.0], 23)]])
        self.assertIn("so its contract went from 20 V 1.75 A to 20 V 0.85 A", " ".join(o["say"] for m in b["model"]["moves"].values() for o in outcomes(m)))

    def test_only_measured_stops(self):
        stops = load("splitter")["model"]["stops"]["A"]
        self.assertEqual([(s["level"], s["mv"], s["w"], s["epr"]) for s in stops],
                         [("off", [], 0, False), ("idle", [5000], 15.0, False), ("max", [20000], 35.0, False)])

    def test_a_best_offer_above_20_v_is_an_epr_stop(self):
        b = load("splitter")
        for t in b["transitions"]:
            for u, e in t["units"].items():
                if t["after"][u] == "max" and e["contract_after"]:
                    e["contract_after"] = {"pos": 8, "mv": 28000, "ma": 5000}
        stop = model.extend(b)["model"]["stops"]["A"][-1]
        self.assertEqual((stop["mv"], stop["w"], stop["epr"]), ([28000], 140.0, True))

    def test_a_run_that_stopped_early(self):
        for n in range(0, 12):
            b = load("history", n)
            self.assertEqual(sum(m["n"] for m in b["model"]["moves"].values()), n)
        b = load("history", 1)
        self.assertEqual([s["level"] for s in b["model"]["stops"]["A"]], ["off"])
        self.assertEqual((b["summary"]["kind"], b["summary"]["rows"], b["summary"]["lanes"]), ("single", [], []))


class Simulated(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name) / "run"

    def charger(self, policy, *extra, **more):
        rc, self.env, self.said, _, b = run(policy, self.out, *extra, **more)
        return b

    def test_the_first_of_three_ports_keeps_more(self):
        b = self.charger("order", n=3)
        self.assertEqual((b["summary"]["kind"], b["summary"]["by"]), ("order", "rank"))
        self.assertEqual([r[0][0] for r in splits(b).values()], [[65.0, 35.0], [65.0, 17.0, 17.0]])

    def test_a_fixed_priority_has_a_row_per_set_of_ports(self):
        b = self.charger("priority", n=3)
        self.assertEqual(b["summary"]["kind"], "port")
        self.assertEqual(splits(b)["A and B in use"][0][0], [100.0, 30.0])
        self.assertIn("A gets more power", b["summary"]["headline"])

    def test_what_is_asked_decides(self):
        b = self.charger("request", "--mid")
        self.assertEqual(b["summary"]["kind"], "ask")
        self.assertEqual([s["level"] for s in b["model"]["stops"]["A"]], ["off", "idle", "mid", "max"])
        self.assertTrue({"A device asks for its best offer", "A device goes back to 5 V"} <= {lane["title"] for lane in b["summary"]["lanes"]})

    def test_a_hard_reset_and_a_cut_say_how_long_it_was_dark(self):
        for policy, words, kind in (("hardreset", "got a Hard Reset after 0.30 s, had no power for 0.77 s", "reset"),
                                    ("cut", "lost power after 0.30 s, for 2.00 s,", "cut")):
            with self.subTest(policy):
                self.out = self.out.with_name(policy)
                b = self.charger(policy)
                (o,) = outcomes(next(iter(moves(b, "idle,off|B attach|").values())))
                self.assertIn(words, o["say"])
                self.assertEqual(o["ports"]["A"]["hit"], kind)
                self.assertEqual(b["summary"]["lanes"][0]["kind"], kind)

    def test_a_port_that_stays_dark_offers_nothing(self):
        b = self.charger("kill")
        dead = [o for m in b["model"]["moves"].values() for o in outcomes(m) if any(p["dead"] for p in o["ports"].values())]
        self.assertTrue(dead)
        self.assertTrue(all(p["w"] is None for o in dead for p in o["ports"].values() if p["dead"]))
        self.assertIn("did not get it back by itself", dead[0]["say"])
        self.assertEqual((b["summary"]["kind"], b["model"]["budget_w"]), ("dead", 100.0))

    def test_no_rule_gives_the_splits_by_count_and_no_dot_plot(self):
        env = SimEnv("history")
        env.window = None
        b = self.charger("history", "--repeats", "3", env=env)
        self.assertEqual((b["summary"]["kind"], b["summary"]["forget"]), ("none", None))
        ((cond, seen),) = splits(b).items()
        self.assertEqual((cond, len(seen)), ("Two ports in use", 2))
        self.assertTrue(all(m["strict"] for k, m in b["model"]["moves"].items() if k.startswith("idle,off|B attach")))

    def test_offers_that_never_settle_are_said_so(self):
        b = self.charger("never")
        self.assertEqual(b["summary"]["kind"], "unsettled")
        self.assertIn("steps the offers were still changing at the end", b["summary"]["lead"])
        still = {t["n"] for t in b["transitions"] if not t["settled"]}
        self.assertFalse(still & {n for lane in b["summary"]["lanes"] for n in lane["steps"]}, "no time from an unfinished change")

    def test_a_run_and_report_write_the_page_by_themselves(self):
        self.charger("even", n=3)
        self.assertIn(f"view: {self.out / 'view.html'}", self.said)
        page = (self.out / "view.html").read_text()
        (self.out / "view.html").unlink()
        old = json.loads((self.out / "balance.json").read_text())
        (self.out / "balance.json").write_text(json.dumps({k: v for k, v in old.items() if k not in ("schema", "model", "summary")}))
        self.assertEqual(rig.main(["report", str(self.out)], env=self.env), 0)
        self.assertEqual(json.loads((self.out / "balance.json").read_text()), old, "an older recording gets the model too")
        self.assertEqual((self.out / "view.html").read_text(), page)
        self.assertIn('id="sim"', page)
        self.assertNotIn("/*RIG_SIM_JS*/", page)


if __name__ == "__main__":
    unittest.main()
