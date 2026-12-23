# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/py_tests.py: the unittest modules of tests/, each in its own process, several at a time."""
import subprocess
import sys
import tempfile
import textwrap
import unittest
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
        self.assertRegex(r.stdout, r"Ran 4 tests in \d+ s \(3 modules\), skipped=2\nOK\n$")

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

    def test_no_module_at_all_fails(self):
        self.assertEqual(run({"helper.py": "x = 1"}).returncode, 1)


if __name__ == "__main__":
    unittest.main()
