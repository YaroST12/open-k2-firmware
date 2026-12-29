# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Unit tests for tools/test_suites.py (the source of a suite binary)."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import test_suites as ts

A = """// a
#include <vector>
#include "k2/a.hpp"
#if K2_LAB
#include "k2/lab.hpp"
#endif
namespace k2::pd { extern int g_stub; }   // one line: hoisted
#define CHECK(x) (x)
#if K2_LAB
static int g_lab;
#endif
int main() { return CHECK(0); }
"""
B = '#include <vector>\n#define CHECK(x) !(x)\nint main(int argc, char **argv) { return CHECK(1); }\n'


class Suite(unittest.TestCase):
    def suite(self, **files):
        return ts.suite("suite_x", list(files), files.__getitem__)

    def test_headers_once_at_the_top_and_bodies_in_their_namespace(self):
        text = self.suite(test_a=A, test_b=B)
        head, body = text.split('#include "suite_main.hpp"')
        self.assertEqual(text.count("#include <vector>"), 1)
        for line in ("#include <vector>", '#if K2_LAB\n#include "k2/lab.hpp"\n#endif', "namespace k2::pd { extern int g_stub; }"):
            self.assertIn(line, head)
            self.assertNotIn(line, body)
        self.assertIn("#if K2_LAB\nstatic int g_lab;\n#endif", body)   # a block without an #include stays
        self.assertNotIn("int main() {", body)
        self.assertIn('{"test_a", suite_test_a::test_main},\n    {"test_b", suite_test_b::test_main},', body)
        self.assertIn('suite_main("suite_x", kSuite, 2, argc, argv)', body)

    def test_a_member_keeps_its_line_numbers_and_its_macros(self):
        lines = self.suite(test_a=A, test_b=B).split("\n")
        start = lines.index('#line 1 "tests/test_a.cpp"') + 1
        self.assertTrue(lines[start + A.split("\n").index("static int g_lab;")] == "static int g_lab;")
        for macro in ("push_macro", "pop_macro"):
            self.assertEqual(lines.count(f'#pragma {macro}("CHECK")'), 2)

    def test_a_source_that_cannot_share_a_binary_is_refused(self):
        for bad in ("namespace k2 {\nint x;\n}\nint main() {}\n", '#include "a.cpp"\nint main() {}\n', "static int main_() {}\n"):
            with self.subTest(bad), self.assertRaises(SystemExit) as e:
                self.suite(test_bad=bad)
            self.assertIn("tests/test_bad.cpp", str(e.exception))

    def test_main_writes_the_file(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / "gen" / "suite_y.cpp"
            ts.main([str(out), "test_usb_link"])
            self.assertIn("suite_test_usb_link::test_main", out.read_text())
        with self.assertRaises(SystemExit):
            ts.main(["only_out.cpp"])


if __name__ == "__main__":
    unittest.main()
