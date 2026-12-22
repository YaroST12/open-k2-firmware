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
        self.assertIn("EPR is offered only while one port is in use. No port was in EPR mode when another one attached.", b["summary"]["lead"])
        self.assertEqual(b["summary"]["total"], "", "100 and 120 W")

    def test_a_time_limit_needs_three_recordings_on_each_side(self):
        forget = load("history")["summary"]["forget"]
        self.assertEqual(forget["title"], "5 recordings, not enough to tell")
        self.assertIn("A time limit needs at least 3 recordings on each side.", forget["text"])

        def joins(soon, late):
            return ([dict(level="max", top="max", since=0.0, w=(60.0, 40.0), joined=1), dict(level="idle", top="idle", since=None, w=(60.0, 60.0), joined=2)]
                    + [dict(level="idle", top="max", since=s, w=(60.0, 40.0), joined=3) for s in soon]
                    + [dict(level="idle", top="max", since=s, w=(60.0, 60.0), joined=4) for s in late])
        for soon, late, title in (((1, 2, 3), (7, 8, 9), "Time counts: the split changed between 3.0 and 7.0 s"),
                                  ((1, 2, 3), (7, 8), "5 recordings, not enough to tell"), ((3,), (9.6,), "2 recordings, not enough to tell"),
                                  ((1, 2, 9), (7, 8, 10), "There is no fixed time")):
            self.assertEqual(model._forget(joins(soon, late), {})["title"], title)

    def test_the_levels_that_leave_the_split_even_are_named(self):
        s = load("levels")["summary"]
        self.assertEqual((s["kind"], s["total"]), ("history", "Both splits add up to 140 W."))
        self.assertEqual(s["rules"], ["If the first port has only been at 5 V or 9 V, both ports get 70 W.",
                                      "If the first port went to 20 V and is lower now, it gets 100 W and the second port 40 W (5 of 7).",
                                      "If the first port holds 20 V, it gets 100 W and the second port 40 W."])
        self.assertEqual([r["cond"] for r in s["rows"]], ["The first port never went above 5 V", "The first port went to 9 V at most",
                                                          "The first port went to 20 V and is lower now", "The first port holds 20 V"])
        self.assertEqual([len(r["splits"]) for r in s["rows"]], [1, 1, 2, 1])
        self.assertEqual(s["forget"]["title"], "There is no fixed time")
        self.assertIn("The times overlap.", s["forget"]["text"])

    def test_the_highest_level_since_the_attach_decides_also_once_it_is_lower(self):
        b = load("highest")
        s = b["summary"]
        self.assertEqual((s["kind"], s["headline"]), ("history", "The highest level the first device asked for decides the split"))
        self.assertEqual([(r["cond"], r["n"], [x["w"] for x in r["splits"]]) for r in s["rows"]], [
            ("The first port never went above 5 V", 3, [[70.0, 70.0]]), ("The first port went to 9 V at most", 8, [[70.0, 70.0]]),
            ("The first port went to 20 V at most and is lower now", 2, [[100.0, 40.05]]),
            ("The first port holds 20 V and went no higher", 8, [[100.0, 40.05]]),
            ("The first port went to 28 V and is lower now", 6, [[100.0, 20.04]]), ("The first port holds 28 V", 19, [[120.12, 20.04]])])
        self.assertIn("If the first port went to 28 V and is lower now, it gets 100 W and the second port 20 W.", s["rules"])
        self.assertIn("120 to 140 W with two ports in use", s["lead"], "120.12 + 20.04 W is the 140 W of 100 + 40.05 W")
        (join,) = moves(b, "idle,off|B attach|").values()
        self.assertEqual({h: [o["ports"]["B"]["w"] for c in cs for o in c["outcomes"]] for h, cs in join["by"].items()},
                         {"A:n": [70.0], "A:R": [40.05], "A:R+": [20.04]})
        joined = next(lane for lane in s["lanes"] if lane["title"] == "A device plugs in")
        self.assertIn("Its current was lowered at the same voltage in 19 of 46.", joined["text"])
        left = next(lane for lane in s["lanes"] if lane["title"] == "A device leaves")
        self.assertTrue(left["text"].endswith(" In 4 of 44 its level was no longer offered (12 V), it went to 5 V."), left["text"])
        said = [o["say"] for k, m in b["model"]["moves"].items() if " detach|" in k for o in outcomes(m)]
        self.assertTrue(any("its level was no longer offered (12 V), it went to 5 V and got 20 V when it asked again" in x for x in said), said)
        self.assertEqual(b["model"]["asks"]["ask"], "asks for its best offer up to 20 V")

    def test_the_level_that_is_held_can_decide_too(self):
        def joins(*seen):
            return [dict(top=top, level=level, w=(60.0, w)) for top, level, w, n in seen for _ in range(n)]
        held = joins(("idle", "idle", 60.0, 5), ("max", "max", 40.0, 5), ("max", "idle", 60.0, 5))
        self.assertEqual(model._decider(held), "The level the first device holds decides the split")
        kept = joins(("idle", "idle", 60.0, 5), ("max", "max", 40.0, 5), ("max", "idle", 40.0, 5))
        self.assertEqual(model._decider(kept), "The highest level the first device asked for decides the split")
        thin = joins(("idle", "idle", 60.0, 5), ("max", "max", 40.0, 5), ("max", "idle", 40.0, 2))
        self.assertEqual(model._decider(thin), "What the first device did decides what the second one gets")

    def test_recordings_that_disagree_are_counted_likeliest_first(self):
        b = load("history-time")
        (join,) = moves(b, "idle,off|B attach|").values()
        soon, late = join["by"]["A:R"]
        self.assertEqual((soon["from"], soon["to"], soon["n"]), (6.3, 6.3, 1))
        self.assertEqual([(o["label"], o["n"]) for o in late["outcomes"]], [("P2 60 W", 5), ("P2 40 W", 2)])
        forget = b["summary"]["forget"]
        self.assertEqual(len(forget["dots"]), 8)
        self.assertEqual(forget["title"], "There is no fixed time")
        self.assertIn("60 W in 5 of 8, 8.8 to 15.0 s after", forget["text"])
        self.assertEqual(b["summary"]["kind"], "thin", "one join each with and without the best offer held")
        self.assertIn("A rule needs at least 3 recordings of each case.", b["summary"]["lead"])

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
        self.assertTrue({"A device asks for 20 V", "A device goes back to 5 V"} <= {lane["title"] for lane in b["summary"]["lanes"]})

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

    def test_epr_is_its_own_state_beside_the_best_offer_up_to_20_v(self):
        b = self.charger("epr", "--epr", "--mid")
        self.assertEqual([(s["level"], s["mv"], s["w"], s["epr"]) for s in b["model"]["stops"]["A"]],
                         [("off", [], 0, False), ("idle", [5000], 15.0, False), ("mid", [9000], 27.0, False), ("max", [20000], 100.0, False),
                          ("epr", [28000], 140.0, True)])
        (join,) = moves(b, "epr,off|B attach|").values()
        (o,) = outcomes(join)
        self.assertEqual((o["ports"]["A"]["w0"], o["ports"]["A"]["w"], o["ports"]["A"]["level"], o["ports"]["A"]["mode"]), (140.0, 120.12, "epr", True))
        self.assertRegex(o["say"], r"^B plugged in: A stayed in EPR mode and went from 140 W to 120 W after 0\.\d\d s, so its contract went "
                                   r"from 28 V 5 A to 28 V 4\.29 A; B got 20 W\.$")
        lead = b["summary"]["lead"]
        self.assertNotIn("EPR is offered only while one port is in use", lead)
        self.assertRegex(lead, r"EPR is offered to a port only while it is the only one in use\. A port already at 28 V stayed there in (\d+) of \1 ")
        self.assertIn("At 28 V a port alone is offered 140 W.", lead)
        self.assertEqual(b["model"]["budget_w"], 140.12)
        self.assertIn(("The first port went to 28 V and is lower now", [[100.0, 20.0]]),
                      [(r["cond"], [x["w"] for x in r["splits"]]) for r in b["summary"]["rows"]])
        self.assertFalse([f for f in b["findings"] if "no simple rule" in f], "the findings do not contradict the page")

    def test_a_join_that_ends_epr_mode_moves_the_port_to_what_it_holds(self):
        b = self.charger("eprdrop", "--epr", "--races", "0")
        (join,) = moves(b, "epr,off|B attach|").values()
        (o,) = outcomes(join)
        self.assertEqual((o["ports"]["A"]["level"], o["ports"]["A"]["hit"]), ("idle", "reset"))
        self.assertIn("lost it every time", b["summary"]["lead"])
        self.assertEqual(b["run"]["covered"], b["run"]["total"], "states the charger does not allow are left out")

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
