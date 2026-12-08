# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/charger_import.py: the 1.0.2-128 plan rules it rebuilds steps with, on a small synthetic run stream (no real logs)."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import charger_import as ci  # noqa: E402
import report_card  # noqa: E402

FH22_UFCS = [(3400, 5500, 1000, 3000), (5500, 11000, 1000, 4000)]


class Rules(unittest.TestCase):
    def test_enums_are_todays_wire_values(self):
        self.assertEqual(ci.ALG.index("Ufcs"), 14)
        self.assertEqual(ci.ALG.index("Qc3ClassB"), 21)
        self.assertEqual([ci.GROUP[i] for i in range(4)], ["Pd", "Qc2", "Qc3", "Qc3Plus"])
        self.assertEqual(ci.REASON.index("Capped"), 41)
        self.assertEqual(report_card.REASONS[ci.REASON.index("Request")], "request failed")

    def test_ufcs_mode_word_and_plan(self):
        self.assertEqual(ci.pack_ufcs_mode(3400, 5500, 1000, 3000), 2018536994)   # the word a 1.4.2 card stores for that mode
        modes = ci.ufcs_modes(FH22_UFCS)
        self.assertEqual(len(modes), 7, "5 V, 3.4 / 4.4 / 5.5 V, 8.2 / 11 V (5.5 V not twice), 5 V back")
        self.assertEqual(modes[4], FH22_UFCS[1])
        self.assertEqual(modes[-1], FH22_UFCS[0])

    def test_pdo_power(self):
        self.assertEqual(ci.pdo_mw(410100), 100000)       # fixed 20 V 5 A
        self.assertEqual(ci.pdo_mw(3382981220), 105000)   # PPS 5-21 V 5 A
        self.assertEqual(ci.pdo_mw(3758404084), 100000)   # SPR AVS 15-20 V 5 A


def stream(rows):
    td = tempfile.TemporaryDirectory()
    with open(Path(td.name) / "run.jsonl", "w") as f:
        for t in rows:
            f.write(json.dumps({"text": t, "t_ms": 1000.0, "wall": 0}) + "\n")
    return td


class Steps(unittest.TestCase):
    CARD = {"groups": {"FCP": {"verdict": "fail", "reason": "request failed", "detail": 5}, "PD": {"verdict": "pass"}}}

    def test_bulk_skips_take_the_plan_and_the_group_detail(self):
        td = stream(["row 0 start group=Fcp algo=Fcp pos=0", "row 0 end Fail reason=Request measured=4999 mV",
                     "row 0 request tries=0 5000 mV 0 mA", "rows 1..2 end Skip reason=Request (2 rows)",
                     "row 3 start group=Pd algo=Pd3Fixed pos=1", "row 3 end Pass reason=None measured=5011 mV",
                     "row 3 request tries=0 5000 mV 1000 mA", "run end state=Done rows_finished=5 reason=None"])
        with td:
            rows, end = ci.run_rows(td.name)
        self.assertIsNotNone(end)
        steps = ci.build_steps(rows, 5, self.CARD, [167874860], "", [])
        self.assertEqual([(s["alg"], s["mv"], s["flags"], s["verdict"], s["detail"]) for s in steps[:3]],
                         [(9, 5000, 0, 3, 5), (9, 9000, 1, 4, 0), (9, 12000, 1, 4, 0)])
        self.assertEqual((steps[3]["pos"], steps[3]["pdo"], steps[3]["ma"]), (1, 167874860, 1000))
        self.assertEqual((steps[4]["alg"], steps[4]["verdict"], steps[4]["reason"]), (ci.ALG.index("Epr"), 4, ci.REASON.index("NoOffer")))

    def test_a_ran_level_off_the_plan_is_refused(self):
        td = stream(["row 0 start group=Fcp algo=Fcp pos=0", "row 0 end Pass reason=None measured=5000 mV",
                     "row 0 request tries=0 5200 mV 0 mA"])
        with td:
            rows, _ = ci.run_rows(td.name)
        with self.assertRaises(SystemExit):
            ci.build_steps(rows, 1, self.CARD, [], "", [])

    def test_the_summary_tally_must_match(self):
        steps = [{"verdict": 2, "alg": 9}, {"verdict": 4, "alg": 9}]
        self.assertEqual(ci.check_against_summary(steps, "1 pass, 0 fail, 1 skip"), [1, 0, 1])
        with self.assertRaises(SystemExit):
            ci.check_against_summary(steps, "2 pass, 0 fail, 0 skip")


if __name__ == "__main__":
    unittest.main()
