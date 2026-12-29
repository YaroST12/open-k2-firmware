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

MAKEFILE = """K2_LAB ?= 0
HOST_K2_LAB ?= $(K2_LAB)
HOST_CXXFLAGS  = -std=c++23 -Itests -DK2_LAB=$(HOST_K2_LAB) -DK2_ON=1
TEST_CXX_SRCS  = $(wildcard tests/test_*.cpp)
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

    def test_a_run_that_reads_too_little_fails(self):   # the real doc and tests: the gate's quirk guards step (main)
        self.assertEqual(q.too_little({"pattern table": (70, 60, 10)}, 1001), [])
        self.assertEqual(len(q.too_little({"pattern table": (69, 60, 9)}, 1000)), 2)
        self.assertEqual(len(q.too_little({}, 5000)), 1)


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
        self.one("`tests/test_a.cpp: test_defined_under_if`", "defined only under an #if the default host pass drops")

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
            self.assertIn("only 1 rows read", err.getvalue())
            path.write_text(doc(["| `p` | does | handles | `tests/test_a.cpp: test_called` |"] * 70))
            (Path(self.root) / "tests" / "test_a.cpp").write_text("/* a block\n   comment */ static int x = '\"';\n" + "".join(
                f"void test_{i}() {{}}\n" for i in range(1001)) + "void test_called() {}\nint main() { test_called(); " +
                " ".join(f"test_{i}();" for i in range(1001)) + " }\n")
            out = io.StringIO()
            with contextlib.redirect_stderr(err), contextlib.redirect_stdout(out):
                self.assertEqual(q.main(), 0, err.getvalue())
            self.assertIn("pattern table: 70 rows, 70 with tests, 0 none", out.getvalue())
        finally:
            q.ROOT = old


BRANCHES = """#if K2_LAB
void test_lab() {}
#elif K2_ON
void test_on() {}
#else
void test_neither() {}
#endif
#if K2_FROM_A_HEADER
void test_unknown_macro() {}
#endif
void test_t1() {}
void test_t2() {}
void test_proto();
static void (*const kTests[])() = {test_t1, test_t2};
int main() {
#if K2_LAB
    test_lab();
#elif K2_ON
    test_on();
#endif
#if K2_FROM_A_HEADER
    test_unknown_macro();
#endif
    for (auto t : kTests) t();
}
void test_proto() {}
"""


class Unrun(Tree):
    def unrun(self, allow=None, files=None):
        root = Path(self.root)
        for name, text in (files or {}).items():
            (root / "tests" / name).write_text(text)
        if allow is not None:
            (root / "tools").mkdir(exist_ok=True)
            (root / q.ALLOW).write_text(allow)
        return q.Checker(self.root).unrun()[0]

    def test_every_unrun_test_is_reported(self):
        e = self.unrun()
        self.assertEqual(len(e), 3, e)
        self.assertIn("tests/test_a.cpp: test_defined_under_if is defined only under an #if the default host pass drops", e[0])
        self.assertIn("tests/test_a.cpp: test_never_called is never called from main(): the default test pass never runs it", e[1])
        self.assertIn("tests/test_a.cpp: test_only_under_if is never called from main()", e[2])
        self.assertIn(q.ALLOW, e[2])

    def test_flag_only_tests_pass_when_allowlisted_with_their_flag(self):
        e = self.unrun("# comment\ntests/test_a.cpp: test_only_under_if K2_LAB=1  # lab pass\n")
        self.assertEqual(len(e), 2, e)
        self.assertIn("test_defined_under_if", e[0])
        self.assertIn("test_never_called", e[1])

    def test_an_allowlisted_test_its_flag_does_not_run(self):
        e = self.unrun("tests/test_a.cpp: test_never_called K2_LAB=1  # wrong\n")
        self.assertIn(f"{q.ALLOW}:1: tests/test_a.cpp: test_never_called is not run with K2_LAB=1 either", e)

    def test_a_stale_allowlist_entry(self):
        e = self.unrun("tests/test_a.cpp: test_called K2_LAB=1  # now runs\n")
        self.assertIn(f"{q.ALLOW}:1: tests/test_a.cpp: test_called runs in the default pass now: drop the entry", e)

    def test_an_allowlist_entry_for_no_test(self):
        e = self.unrun("tests/test_a.cpp: test_gone K2_LAB=1  # gone\n")
        self.assertIn(f"{q.ALLOW}:1: tests/test_a.cpp: test_gone: no such test function in a default-pass test", e)

    def test_a_malformed_allowlist_line(self):
        e = self.unrun("tests/test_a.cpp: test_never_called  # no flag\n")
        self.assertTrue(any("want" in x and q.ALLOW + ":1" in x for x in e), e)

    def test_branches_tables_and_prototypes(self):
        e = [x for x in self.unrun(files={"test_b.cpp": BRANCHES}) if "test_b.cpp" in x]
        # #elif K2_ON runs test_on; the dropped #if / #else bodies are reported; a macro the host flags do not set keeps its
        # branch; a function table runs its entries; a prototype is no use
        self.assertEqual(len(e), 3, e)
        self.assertIn("test_lab is defined only under an #if", e[0])
        self.assertIn("test_neither is defined only under an #if", e[1])
        self.assertIn("test_proto is never called from main()", e[2])


class Preprocessor(unittest.TestCase):
    MACROS = q.host_macros(MAKEFILE)

    def test_host_macros_follow_the_makefile_defaults_and_overrides(self):
        self.assertEqual(self.MACROS, {"K2_LAB": 0, "K2_ON": 1})
        self.assertEqual(q.host_macros(MAKEFILE, {"K2_LAB": "1"})["K2_LAB"], 1)

    def test_conditions(self):
        c = lambda e: q.condition(e, self.MACROS)
        self.assertIs(c("K2_LAB"), False)
        self.assertIs(c("!K2_LAB && K2_ON"), True)
        self.assertIs(c("defined(K2_ON) && K2_ON >= 1"), True)
        self.assertIs(c("K2_LAB || 0"), False)
        self.assertIsNone(c("K2_FROM_A_HEADER"))
        self.assertIsNone(c("defined K2_FROM_A_HEADER"))

    def test_kept_lines(self):
        code = "a\n#if K2_LAB\nb\n#else\nc\n#endif\n#ifndef K2_ON\nd\n#endif\ne"
        k = q.kept_lines(code, self.MACROS)
        self.assertEqual([k[3], k[5], k[8], k[10]], [False, True, False, True])


if __name__ == "__main__":
    unittest.main()
