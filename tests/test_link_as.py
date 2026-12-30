#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/link_as.py: the command line it gets from GCC, the order of the passes, and when it must fail the link."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests")]
import asm_outline   # noqa: E402
import link_as as la   # noqa: E402
from test_asm_outline import LONG, POP, PUSH, VECTORS, func, handler, sizes   # noqa: E402

DEBUG = "\t.section\t.debug_info,\"\",%progbits\n\t.4byte\t.LVL9\n"
CODE = VECTORS + handler() + "".join(
    func(f"_ZN2k21{c}Ev", PUSH, "movs\tr1, #0", "bl\tmemset", *LONG, f"movs\tr0, #{i}", POP) for i, c in enumerate("abc"))


class LinkAs(unittest.TestCase):
    def rewrite(self, text, out_dir, floor=1):
        with mock.patch.object(asm_outline, "assembled_sizes", lambda texts, _: sizes(texts)), \
                mock.patch.object(asm_outline, "MIN_SITES", floor), mock.patch("sys.stderr"):
            return la.rewrite(text, out_dir, ["as"])

    def test_the_inputs_of_a_command_line(self):
        argv = ["-march=armv7e-m", "-meabi=5", "-o", "a.o", "in.s"]
        self.assertEqual(la.inputs(argv), [4])
        self.assertEqual(la.options(argv), ["-march=armv7e-m", "-meabi=5"])

    def test_both_passes_run_and_the_compilers_code_is_kept(self):
        with tempfile.TemporaryDirectory() as d:
            out = self.rewrite(CODE + DEBUG, Path(d, "outline"))
            self.assertEqual(Path(d, "outline/input.s").read_text(), CODE)
            report = json.loads(Path(d, "outline/report.json").read_text())
        self.assertGreaterEqual(report["sites"], 3)
        self.assertIn("k2_memzero:\n", out)
        self.assertIn("\tbl\t" + asm_outline.PREFIX, out)
        self.assertTrue(out.endswith(DEBUG))

    def test_without_a_directory_the_outliner_stays_out(self):
        out = self.rewrite(CODE + DEBUG, None)
        self.assertIn("\tbl\tk2_memzero\n", out)
        self.assertNotIn(asm_outline.PREFIX, out)

    def test_too_little_found_fails_the_link(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(SystemExit):
                self.rewrite(CODE, Path(d), floor=100)
            with self.assertRaises(SystemExit):
                self.rewrite(CODE.replace("memset", "memcpy"), Path(d))


if __name__ == "__main__":
    unittest.main()
