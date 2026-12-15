# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Unit tests for tools/check_quirk_guards.py (every charger quirk row names the host tests that guard it)."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_quirk_guards as q

MAKEFILE = """TEST_CXX_SRCS  = $(wildcard tests/test_*.cpp)
TEST_CXX_SRCS := $(filter-out tests/test_lab_only.cpp, $(TEST_CXX_SRCS))   # lab pass only
"""
CPP = """// a test file
static int g_n;
static void helper_checks() { test_via_helper(); }
void test_called() {
    g_n++;   // test_never_called(); in a comment is no call
}
static void test_via_helper() { const char* s = "test_never_called()"; (void)s; }
void test_never_called() {}
void test_only_under_if() {}
#if K2_LAB
void test_defined_under_if() {}
#endif
int main() {
    test_called();
    helper_checks();
#if K2_LAB
    test_only_under_if();
#endif
    return g_n;
}
"""
PY = """import unittest


def test_module_level():
    pass


class Pins(unittest.TestCase):
    def test_in_a_case(self):
        pass
"""
PATTERN_HEAD = "| Pattern | What the source does | Current handling | Guard |\n|---|---|---|---|\n"
CONFLICT_HEAD = "| Constraint | Breaks when | Guard tests | Rerun on |\n|---|---|---|---|\n"
GOOD_CONFLICT = CONFLICT_HEAD + "| Caps get a Request | late | `tests/test_a.cpp: test_called` | Baseus 140W |\n"


def doc(pattern_rows, conflict=GOOD_CONFLICT):
    return "# Quirks\n\n" + PATTERN_HEAD + "".join(r + "\n" for r in pattern_rows) + "\ntext\n\n" + conflict


class Tree(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        (root / "tests").mkdir()
        (root / "Makefile").write_text(MAKEFILE)
        (root / "tests" / "test_a.cpp").write_text(CPP)
        (root / "tests" / "test_lab_only.cpp").write_text("void test_x() {}\nint main() { test_x(); }\n")
        (root / "tests" / "test_p.py").write_text(PY)
        (root / "tests" / "test_w.mjs").write_text("test('x', () => {});\n")
        self.root = str(root)

    def tearDown(self):
        self.tmp.cleanup()

    def check(self, rows, conflict=GOOD_CONFLICT):
        return q.Checker(self.root).run(doc(rows, conflict))

    def errs(self, cell):
        return self.check([f"| `p` | does | handles | {cell} |"])[0]

    def one(self, cell, *wanted):
        e = self.errs(cell)
        self.assertEqual(len(e), 1, e)
        for w in wanted:
            self.assertIn(w, e[0])


class Passes(Tree):
    def test_cited_tests_and_none_pass_with_counts(self):
        rows = ["| `a` | x | y | `tests/test_a.cpp: test_called, test_via_helper`; rerun: Baseus 140W, `pd attach` |",
                "| `b` | x | y | `tests/test_p.py: test_in_a_case` |",
                "| `c` | x | y | none: a hardware fact, no firmware handling |"]
        errs, counts = self.check(rows)
        self.assertEqual(errs, [])
        self.assertEqual(counts["pattern table"], (3, 2, 1))
        self.assertEqual(counts["conflict table"], (1, 1, 0))

    def test_a_pipe_inside_a_code_span_does_not_split_the_row(self):
        self.assertEqual(self.errs("`tests/test_a.cpp: test_called`; rerun: `a || b`"), [])

    def test_the_real_doc_passes(self):
        text = q.read(os.path.join(q.ROOT, q.DOC))
        errs, counts = q.Checker().run(text)
        self.assertEqual(errs, [])
        self.assertGreaterEqual(counts["pattern table"][0], 70)


class Fails(Tree):
    def test_a_row_without_a_guard_cell(self):
        e = self.check(["| `p` | does | handles |"])[0]
        self.assertEqual(len(e), 1, e)
        self.assertIn("row 'p': no Guard cell", e[0])

    def test_an_empty_guard_cell(self):
        self.one(" ", "empty Guard cell")

    def test_prose_without_a_test_or_none(self):
        self.one("tested on the bench", "cites no test and does not start with \"none: <reason>\"")

    def test_none_needs_a_reason(self):
        self.one("none:", "cites no test")

    def test_a_missing_function(self):
        self.one("`tests/test_a.cpp: test_gone`", "tests/test_a.cpp defines no function test_gone")

    def test_a_function_main_never_calls(self):
        self.one("`tests/test_a.cpp: test_never_called`", "test_never_called exists but main() never calls it")

    def test_a_call_only_under_an_if(self):
        self.one("`tests/test_a.cpp: test_only_under_if`", "main() never calls it")

    def test_a_definition_under_an_if(self):
        self.one("`tests/test_a.cpp: test_defined_under_if`", "defined under an #if")

    def test_main_itself(self):
        self.one("`tests/test_a.cpp: main`", "cite the test function, not main()")

    def test_a_file_outside_the_default_pass(self):
        self.one("`tests/test_lab_only.cpp: test_x`", "not a test of the default make test pass")

    def test_a_file_that_does_not_exist(self):
        self.one("`tests/test_none.cpp: test_x`", "tests/test_none.cpp: no such file")

    def test_a_python_function_outside_a_testcase(self):
        self.one("`tests/test_p.py: test_module_level`", "not a test_ method of a unittest.TestCase class")

    def test_a_node_test_is_refused(self):
        self.one("`tests/test_w.mjs: x`", "only C, C++ and Python tests can be cited")

    def test_a_malformed_citation(self):
        self.one("`tests/test_a.cpp test_called`", "malformed citation")

    def test_every_bad_name_of_a_citation_is_reported(self):
        e = self.errs("`tests/test_a.cpp: test_called, test_gone, test_never_called`")
        self.assertEqual(len(e), 2, e)

    def test_a_missing_table(self):
        e = q.Checker(self.root).run("# Quirks\n\n" + PATTERN_HEAD + "| `p` | x | y | none: fact only |\n")[0]
        self.assertEqual(e, [f"{q.DOC}: no conflict table (a table whose header starts with \"| Constraint |\")"])

    def test_a_table_without_a_guard_column(self):
        head = "| Pattern | What the source does | Current handling |\n|---|---|---|\n| `p` | x | y |\n"
        e = q.Checker(self.root).run("# Quirks\n\n" + head + "\n" + GOOD_CONFLICT)[0]
        self.assertEqual(e, [f"{q.DOC}: the pattern table has no Guard column"])

    def test_a_table_with_no_rows(self):
        e = q.Checker(self.root).run("# Quirks\n\n" + PATTERN_HEAD + "\n" + GOOD_CONFLICT)[0]
        self.assertEqual(e, [f"{q.DOC}: the pattern table has no rows"])

    def test_a_conflict_row_is_checked_like_a_pattern_row(self):
        bad = CONFLICT_HEAD + "| Caps get a Request | late | `tests/test_a.cpp: test_never_called` | Baseus 140W |\n"
        e = self.check(["| `p` | x | y | none: fact only |"], bad)[0]
        self.assertEqual(len(e), 1, e)
        self.assertIn("conflict table row 'Caps get a Request'", e[0])

    def test_main_exit_code_and_message(self):
        import contextlib
        import io
        bad = doc(["| `p` | does | handles | `tests/test_a.cpp: test_gone` |"])
        path = Path(self.root) / q.DOC
        path.parent.mkdir(parents=True)
        path.write_text(bad)
        old = q.ROOT
        q.ROOT = self.root
        try:
            err = io.StringIO()
            with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(q.main(), 1)
            self.assertIn("defines no function test_gone", err.getvalue())
        finally:
            q.ROOT = old


if __name__ == "__main__":
    unittest.main()
