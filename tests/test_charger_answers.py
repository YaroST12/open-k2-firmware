# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The vectors of tests/fixtures/charger_answers.txt through tools/source_info.py and k2_remote.py; test_charger_answers.mjs runs the
same ones through the web page's decoders."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import k2_fake_wire  # noqa: E402
import k2_remote as kr  # noqa: E402
import source_info  # noqa: E402


class ChargerAnswers(unittest.TestCase):
    def test_the_shared_vectors(self):
        cases = k2_fake_wire.answer_vectors()
        self.assertGreater(len(cases), 10)
        for (name, kind), (raw, want) in cases.items():
            with self.subTest(name=name, kind=kind):
                self.assertEqual({"pd": source_info.decode, "ufcs": kr.decode_ufcs_info}[kind](raw), want)

    def test_the_fake_k2_answers_both_reads(self):
        k2 = k2_fake_wire.FakeK2(answers="dps_cut_hot,a120m")

        def ask(cmd, *p):
            k2.write(bytes([0xA5, 0x4B, cmd, 1, len(p), *p]).ljust(64, b"\0"))
            r = k2.read(100)
            return r[4], r[6:6 + r[5]]
        parts = [ask(0x47, 9, i) for i in (0, 1)]
        self.assertEqual([s for s, _ in parts], [0, 0])
        self.assertEqual(source_info.decode(parts[0][1] + parts[1][1])["questions"]["source_info"]["present_w"], 45)
        self.assertEqual(kr.decode_ufcs_info(ask(0x52, 7)[1])["source_info"]["output_mv"], 5150)
        self.assertEqual([ask(0x47, *p)[1][0] for p in ((10, 15), (0,), (0,), (0,))], [1, 1, 1, 2])


if __name__ == "__main__":
    unittest.main()
