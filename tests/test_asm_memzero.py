#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/asm_memzero.py: which memset calls the link's assembler joins with their zero load, and which it must not."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import asm_memzero as am   # noqa: E402


def asm(*lines):
    return "\n".join(("\t.text", *lines, ""))


def joined(*lines):
    return am.rewrite(asm(*lines))[1]


class Rewrite(unittest.TestCase):
    def test_the_load_and_the_call_become_one(self):
        out, n = am.rewrite(asm("\tmovs\tr1, #0", "\tbl\tmemset", "\tbx\tlr"))
        self.assertEqual(n, 1)
        self.assertTrue(out.startswith(asm("\tbl\tk2_memzero", "\tbx\tlr")))
        self.assertIn("k2_memzero:\n\tmovs\tr1, #0\n\tb.w\tmemset", out)

    def test_other_argument_set_up_may_sit_between(self):
        out, n = am.rewrite(asm("\tmovs\tr1, #0", "\t.loc 1 7 3 view .LVU4", "\tmovs\tr2, #24", ".LVL9:", "\tadd\tr0, sp, #16",
                                "\t@ sp needed", "\tbl\tmemset", "\t.section\t.debug_info", "\t.4byte\t.LVL9"))
        self.assertEqual(n, 1)
        self.assertNotIn("\tmovs\tr1, #0\n\t.loc", out)

    def test_what_uses_or_changes_r1_keeps_the_pair(self):
        for between in ("\tmov\tr0, r1", "\tadds\tr1, r1, #1", "\tldr\tr1, [r4]", "\tldrd\tr0, r1, [r4]", "\tadd\tr2, r2, r1"):
            self.assertEqual(joined("\tmovs\tr1, #0", between, "\tbl\tmemset"), 0, between)
        self.assertEqual(joined("\tmovs\tr1, #0", "\tmov\tr2, r10", "\tbl\tmemset"), 1)   # r10 is not r1

    def test_no_branch_call_or_data_between(self):
        for between in ("\tbl\tfoo", "\tcbz\tr3, .L4", "\tit\teq", "\tb\t.L4", "\t.align\t2", "\t.word\t5", "@APP"):
            self.assertEqual(joined("\tmovs\tr1, #0", between, "\tbl\tmemset"), 0, between)

    def test_a_label_something_jumps_to_keeps_the_pair(self):
        # A path that arrives at the label brings its own r1.
        self.assertEqual(joined("\tcbz\tr3, .L7", "\tmovs\tr1, #0", ".L7:", "\tbl\tmemset"), 0)
        self.assertEqual(joined("\t.byte\t(.L7-.L5)/2", "\tmovs\tr1, #0", ".L7:", "\tbl\tmemset"), 0)
        self.assertEqual(joined("\tmovs\tr1, #0", "main.part:", "\tbl\tmemset"), 0)

    def test_a_far_load_or_another_value_is_left(self):
        self.assertEqual(joined("\tmovs\tr1, #0", *["\tmovs\tr2, #1"] * (am.MAX_BETWEEN + 1), "\tbl\tmemset"), 0)
        self.assertEqual(joined("\tmovs\tr1, #255", "\tbl\tmemset"), 0)
        self.assertEqual(joined("\tmovs\tr1, #0", "\tb\tmemset"), 0)

    def test_a_call_keeps_its_own_load(self):
        out, n = am.rewrite(asm("\tmovs\tr1, #0", "\tbl\tmemset", "\tbl\tmemset"))
        self.assertEqual(n, 1)
        self.assertIn("\tbl\tk2_memzero\n\tbl\tmemset", out)

    def test_a_deadline_function_keeps_its_pair(self):
        def func(name):
            return (f"\t.type\t{name}, %function", f"{name}:", "\tmovs\tr1, #0", "\tbl\tmemset", "\tpop\t{r4, pc}",
                    f"\t.size\t{name}, .-{name}")
        text = asm(*func("_Z3pinv.constprop.0"), *func("_ZZ3pinvENKUlvE_clEv"), *func("_Z3hotv"), *func("_Z4coldv"))
        keep = am.deadline(text, "P 0.0 44 _Z3pinv  # a pin\nH 9.0 44 _Z3hotv\n")
        self.assertEqual(keep, {"_Z3pinv.constprop.0", "_ZZ3pinvENKUlvE_clEv"})
        out, n = am.rewrite(text, keep)
        self.assertEqual(n, 2)
        self.assertEqual(out.count("\tmovs\tr1, #0\n\tbl\tmemset\n"), 2)
        self.assertLess(out.rindex("\tbl\tmemset"), out.index("\tbl\tk2_memzero"))

    def test_the_inputs_of_a_command_line(self):
        self.assertEqual(am.inputs(["-march=armv7e-m", "-meabi=5", "-o", "a.o", "in.s"]), [4])


if __name__ == "__main__":
    unittest.main()
