# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/pcprof.py: the [PROF] lines of a K2_PCPROF=1 run grouped by window kind (no ELF needed)."""
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import pcprof


class Parse(unittest.TestCase):
    def test_marks_split_kinds_and_isr_words(self):
        lines = [
            "[PROF] 0 E0000001 9ABCD 9ABD0 F0000025 E0000002 40010 0 0",
            "[PROF] dropped 3",
            "[PROF] 0 E0000001 12 0 0 0 0 0 0",
            "[FS] write card 45 ms erases=0 bytes=932",
        ]
        by, dropped, missing = pcprof.parse(lines)
        self.assertEqual(by["store"], [0x0809ABCD, 0x0809ABD0, ("isr", 0x25), 0x08000012])
        self.assertEqual(by["journal"], [0x08040010])
        self.assertEqual((dropped, missing), (3, 0))

    def test_a_lost_line_is_counted(self):
        _, _, missing = pcprof.parse(["[PROF] 0 E0000001 1 2 3 4 5 6 7", "[PROF] 16 1 2 3 4 5 6 7 8"])
        self.assertEqual(missing, 1)

    def test_report_shares(self):
        table = {0x08001000: [("inner", "a.cpp:1"), ("outer", "b.cpp:2")], 0x08090000: [("lfs_x", "lfs.c:9")]}
        out = io.StringIO()
        pcprof.report("store", [0x08001000, 0x08090000, 0x08090000, ("isr", 5)], table, 5, out)
        text = out.getvalue()
        self.assertIn("4 samples; other handlers 1 (25 %); zero-wait 1 (25 %), past it 2 (50 %), RAM 0 (0 %)", text)
        self.assertIn("50.0 %     2  lfs_x", text)


class Insn(unittest.TestCase):
    def test_load_before_the_sample_is_counted(self):
        mn = {0x08001000: "ldr", 0x08001002: "adds", 0x08090000: "bl", 0x08090004: "ldrb", 0x08090006: "pop"}
        insn = (mn, sorted(mn))
        self.assertEqual(pcprof.previous(insn[1], 0x08001002), 0x08001000)
        self.assertTrue(pcprof.is_load("ldrh.w"))
        self.assertFalse(pcprof.is_load("pop"))
        table = {0x08001002: [("f", "a.cpp:1")], 0x08090006: [("g", "b.cpp:2")], 0x08090004: [("g", "b.cpp:2")]}
        out = io.StringIO()
        pcprof.report("store", [0x08001002, 0x08090006, 0x08090004], table, 5, out, insn=insn)
        text = out.getvalue()
        self.assertIn("zero-wait code: 1 samples, 1 (100 %) right after a load", text)
        self.assertIn("past code: 2 samples, 1 (50 %) right after a load", text)


if __name__ == "__main__":
    unittest.main()
