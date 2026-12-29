# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/py_tests.py: the unittest modules of tests/, one process per area, several at a time."""
import os
import subprocess
import sys
import tempfile
import textwrap
import unittest
import unittest.mock
from pathlib import Path

RUNNER = Path(__file__).resolve().parent.parent / "tools" / "py_tests.py"

PASSING = """
    import unittest

    class T(unittest.TestCase):
        def test_one(self):
            pass

        @unittest.skip("not here")
        def test_two(self):
            pass
"""
FAILING = """
    import unittest

    class T(unittest.TestCase):
        def test_three(self):
            self.assertEqual(1, 2, "the reason")
"""
NO_UNITTEST = """
    def test_for_pytest():
        pass
"""


def run(modules, *args):
    with tempfile.TemporaryDirectory() as d:
        for name, text in modules.items():
            (Path(d) / name).write_text(textwrap.dedent(text))
        return subprocess.run([sys.executable, str(RUNNER), "-s", d, "-j", "3", *args], capture_output=True, text=True,
                              timeout=60)


class Runner(unittest.TestCase):
    def test_counts_every_module_and_accepts_one_without_unittest_cases(self):
        r = run({"test_a.py": PASSING, "test_b.py": NO_UNITTEST, "test_c.py": PASSING, "helper.py": "x = 1"})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"Ran 4 tests in \d+ s \(3 modules\), skipped=2( \(narrow\))?\nOK\n$")

    def test_a_failing_module_fails_the_run_and_shows_its_output(self):
        r = run({"test_a.py": PASSING, "test_b.py": FAILING})
        self.assertEqual(r.returncode, 1)
        self.assertIn("FAIL: test_three", r.stdout)
        self.assertIn("the reason", r.stdout)
        self.assertNotIn("test_one", r.stdout)                      # a passing module stays quiet
        self.assertRegex(r.stdout, r"FAILED \(test_b.py\)\n$")

    def test_a_module_that_does_not_import_fails(self):
        r = run({"test_a.py": "import no_such_module"})
        self.assertEqual(r.returncode, 1)
        self.assertIn("no_such_module", r.stdout)

    def test_a_module_that_ends_the_process_fails_the_run_and_hides_no_other(self):
        for text in ("import sys\nsys.exit(0)", "import os\nos._exit(0)"):
            with self.subTest(text):
                r = run({"test_foo_a.py": text, "test_foo_b.py": FAILING, "test_foo_c.py": PASSING})   # one area, one process
                self.assertEqual(r.returncode, 1, r.stdout)
                self.assertRegex(r.stdout, r"FAILED \(test_foo_a.py, test_foo_b.py(, test_foo_c.py)?\)\n$")
        r = run({"test_foo_a.py": "import sys\nsys.exit(0)", "test_foo_b.py": PASSING})
        self.assertRegex(r.stdout, r"test_foo_a does not load[^$]*SystemExit: 0[^$]*Ran 2 tests[^$]*FAILED \(test_foo_a.py\)\n$")

    def test_a_test_that_ends_the_process_fails_the_run(self):
        for call in ("sys.exit(0)", "os._exit(0)"):
            with self.subTest(call):
                r = run({"test_a.py": f"""
                    import os, sys, unittest

                    class T(unittest.TestCase):
                        def test_one(self):
                            {call}
                """})
                self.assertEqual(r.returncode, 1, r.stdout)

    def test_fewer_tests_run_than_the_modules_hold_fails(self):
        stop = PASSING + "\n    unittest.TextTestRunner.run = lambda self, suite: orig(self, unittest.TestSuite(list(suite)[:0]))\n"
        r = run({"test_a.py": stop.replace("import unittest\n", "import unittest\n    orig = unittest.TextTestRunner.run\n", 1)})
        self.assertEqual(r.returncode, 1, r.stdout)
        self.assertIn("ran 0 of the 2 tests", r.stdout)

    def test_a_narrowed_run_says_so(self):
        with unittest.mock.patch.dict(os.environ, {"K2_TEST_QUICK": "1"}):
            self.assertRegex(run({"test_a.py": PASSING}).stdout, r"skipped=1 \(narrow\)\nOK\n$")

    def test_no_module_at_all_fails(self):
        self.assertEqual(run({"helper.py": "x = 1"}).returncode, 1)


if __name__ == "__main__":
    unittest.main()
