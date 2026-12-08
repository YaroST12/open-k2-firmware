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


def rec(kind, payload):
    b = bytes([0xA5, kind, len(payload), 0]) + payload
    return b + ci.backup_cards.crc16(b).to_bytes(2, "little")


def journal(d, rows, order, fmt=3):
    """A format-3 run journal as tools/lfs_extract.c writes it: rows [(section, 18-byte row)], order = the plan order."""
    secs = [[r for s, r in rows if s == n] for n in range(5)]
    h = bytearray(60 + len(order))
    h[8], h[10:12] = fmt, len(rows).to_bytes(2, "little")
    for n, name in enumerate(ci.JR_SECTIONS):
        body = b"".join(secs[n])
        head = bytes([n, len(secs[n])]) + (0x1000 + n).to_bytes(4, "little")
        (Path(d) / f"jr_{name}.sec").write_bytes(head + ci.backup_cards.crc16(head + body).to_bytes(2, "little") + body)
        h[30 + 6 * n:32 + 6 * n], h[32 + 6 * n:36 + 6 * n] = len(secs[n]).to_bytes(2, "little"), head[2:6]
    h[60:] = bytes(order)
    (Path(d) / "jr_h.rec").write_bytes(rec(1, bytes(h)))
    (Path(d) / "jr_fin.rec").write_bytes(rec(4, b"\x02\x00"))


def row(group, alg, verdict, mv, measured, reason, detail, flags, tries, pdo):
    return bytes([group, alg, 1, verdict]) + mv.to_bytes(2, "little") + (3000).to_bytes(2, "little") + measured.to_bytes(2, "little") + \
        bytes([reason, detail, flags, tries]) + pdo.to_bytes(4, "little")


class Journal(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.rows = [(2, row(1, 3, 3, 9000, 8990, 7, 5, 0, 3, 0)), (0, row(0, 0, 2, 5000, 5011, 0, 0, 0, 0, 167874860))]
        journal(self.td.name, self.rows, [1, 0])   # the plan runs the PD row (section 0, array index 0) after the QC row

    def tearDown(self):
        self.td.cleanup()

    def test_rows_in_plan_order_and_the_run_values_taken(self):
        jr = ci.journal_steps(self.td.name)
        self.assertEqual([(s["alg"], s["measured_mv"], s["detail"], s["tries"]) for s in jr], [(3, 8990, 5, 3), (0, 5011, 0, 0)])
        mine = [dict(s, measured_mv=0, detail=0, tries=0) for s in jr]
        self.assertEqual(ci.take_journal(mine, jr), jr)

    def test_another_runs_journal_is_refused(self):
        jr = ci.journal_steps(self.td.name)
        mine = [dict(s, measured_mv=0) for s in jr]
        mine[1]["verdict"] = 3
        with self.assertRaises(SystemExit) as cm:
            ci.take_journal(mine, jr)
        self.assertIn("journal row 1 is not the run's: verdict 2 != 3", str(cm.exception))
        with self.assertRaises(SystemExit):
            ci.take_journal(mine[:1], jr)

    def test_a_broken_or_other_format_journal_is_refused(self):
        p = Path(self.td.name) / "jr_qc.sec"
        b = bytearray(p.read_bytes()); b[10] ^= 1; p.write_bytes(bytes(b))
        with self.assertRaises(SystemExit) as cm:
            ci.journal_steps(self.td.name)
        self.assertIn("journal section qc", str(cm.exception))
        journal(self.td.name, self.rows, [1, 0], fmt=2)
        with self.assertRaises(SystemExit) as cm:
            ci.journal_steps(self.td.name)
        self.assertIn("journal format 2", str(cm.exception))


if __name__ == "__main__":
    unittest.main()
