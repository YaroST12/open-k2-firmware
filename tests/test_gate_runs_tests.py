# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""No test of tests/ sits outside the gate: every file, and every top-level pytest function in it, is run by a test step of
`make gate` or `make hard-gate`. What the steps run is read from a dry run of their make targets (tools/gate.py)."""
import ast
import collections
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import check_quirk_guards  # noqa: E402
import gate  # noqa: E402

# the host pass (object directory) that runs a test which a flag compiles in (tools/check_quirk_guards_allow.txt)
FLAG_DIRS = {flag: f"build/san-{name}" for flag, name in gate.FLAG_PASSES.items()}


def dry_run():
    """The commands of the gate's test targets, as make would run them on a clean tree."""
    env = {k: v for k, v in os.environ.items()
           if k not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES") and not k.startswith(("K2_", "HOST_"))}
    script, out = (ROOT / "tools/static_check.sh").read_text(), ""
    runs = [gate.HOST_TEST_TARGETS + gate.WEB_TEST_TARGETS]
    for flag, name in gate.FLAG_PASSES.items():
        assert re.search(rf"^ *sanitize_pass {name} (.*\\\n)?.* {flag}=1( &)?$", script, re.M), f"{name}: not the {flag}=1 pass"
        runs.append(("test-run", f"HOST_{flag}=1", f"HOST_DIR={FLAG_DIRS[flag]}"))
    for args in runs:
        r = subprocess.run(["make", "-n", "-B", *args], cwd=ROOT, env=env, capture_output=True, text=True, timeout=600)
        if r.returncode:
            raise AssertionError(f"make -n {' '.join(args)} failed:\n{r.stderr[-3000:]}")
        out += r.stdout
    return out


def python_tests(source):
    """(tests unittest runs, tests only pytest runs, tests nothing runs) of one module, by name."""
    body = ast.parse(source).body
    defs = (ast.FunctionDef, ast.AsyncFunctionDef)
    classes = {n.name: n for n in body if isinstance(n, ast.ClassDef)}
    local_bases = lambda c: [classes[b.id] for b in c.bases if isinstance(b, ast.Name) and b.id in classes]
    is_case = lambda c: (any(ast.unparse(b).endswith("TestCase") for b in c.bases)
                         or any(is_case(b) for b in local_bases(c)))
    inherited, todo = set(), [c for c in classes.values() if is_case(c)]
    while todo:     # a mixin of a TestCase runs with it
        for base in local_bases(todo.pop()):
            inherited.add(base.name)
            todo.append(base)
    case, only_pytest, never = [], [], []
    scopes = [("", body)] + [(c.name, c.body) for c in classes.values()]
    for scope, nodes in scopes:
        count = collections.Counter(n.name for n in nodes if isinstance(n, defs + (ast.ClassDef,)))
        for name, k in count.items():
            if k > 1 and (scope or name.startswith(("test", "Test"))):
                never.append(f"{scope}.{name} (defined {k} times: only the last one exists)".lstrip("."))
        for n in nodes:
            if not isinstance(n, defs) or not n.name.startswith("test"):
                continue
            if not scope:
                only_pytest.append(n.name)
            elif is_case(classes[scope]) or scope in inherited:
                case.append(f"{scope}.{n.name}")
            elif scope.startswith("Test"):
                only_pytest.append(f"{scope}.{n.name}")
            else:
                never.append(f"{scope}.{n.name}")
    return case, only_pytest, never


def unrun(files, commands, allow=()):
    """The problems of {name in tests/: source} against the dry run's commands; `allow` is the quirk guard allowlist."""
    stamps = set(re.findall(r"(host-build[\w-]*|build/san-\w+)/run/(\w+?)(?:\.unmapped)?\.ok", commands))
    for where, suite, members in re.findall(r"tools/test_suites\.py (\S+)/gen/(suite_\w+)\.cpp ([\w ]+)", commands):
        if (where, suite) in stamps:
            stamps |= {(where, t) for t in members.split()}
    built = {name for _, name in stamps}
    web = set(re.findall(r"tests/(test_\w+\.mjs)", commands))
    pytest = {f for line in commands.splitlines() if "-m pytest" in line for f in re.findall(r"tests/(test_\w+\.py)", line)}
    discovered = "tools/py_tests.py -s tests" in commands
    out = []
    for name, source in sorted(files.items()):
        stem, ext = os.path.splitext(name)
        if ext in (".c", ".cpp"):
            if stem not in built:
                out.append(f"tests/{name}: no gate step runs it")
        elif ext == ".mjs":
            if name not in web:
                out.append(f"tests/{name}: not in NODE_TESTS or NODE_BROWSER_TESTS (Makefile)")
        elif ext == ".py":
            case, only_pytest, never = python_tests(source)
            if not case and not only_pytest and not never:
                out.append(f"tests/{name}: holds no test")
            if case and not discovered:
                out.append(f"tests/{name}: no gate step runs tools/py_tests.py")
            if only_pytest and name not in pytest:
                out.append(f"tests/{name}: {', '.join(only_pytest[:4])}{' ...' if len(only_pytest) > 4 else ''}: "
                           f"only pytest runs these; add the file to PYTEST_TESTS (Makefile)")
            out += [f"tests/{name}: {t}: nothing runs it" for t in never]
        elif ext != ".h":
            out.append(f"tests/{name}: a kind of test file this check does not know")
    for (path, test), flags in allow:
        stem = Path(path).stem
        out += [f"{path}: {test} needs {flag}=1: no gate step runs {stem} in that pass"
                for flag in flags if (FLAG_DIRS.get(flag), stem) not in stamps]
    return out


# web tests that only the full gate runs (tests/support/tier.mjs), by the start of their name; what the quick gate keeps of each
FULL_ONLY = {
    "every published charger page draws": "/chargers/ draws the index and a charger page",
    "web_qa_real.mjs through the relay": "the relay's own tests there, and the dashboard tests on the fake K2",
    "the shell runner: the page over the K2 bridge": "the whole flow: one button, the split, the choices",
}


class Tree(unittest.TestCase):
    def test_the_web_tests_of_the_full_gate_only_are_listed(self):
        found = [m for p in sorted((ROOT / "tests").glob("test_*.mjs"))
                 for m in re.findall(r'^\s*test\("([^"]*)", \{[^}]*\bfullOnly\b', p.read_text(), re.M)]
        self.assertEqual(sum(p.read_text().count("|| fullOnly") for p in (ROOT / "tests").glob("test_*.mjs")), len(found))
        self.assertEqual(len(found), len(FULL_ONLY))
        for start in FULL_ONLY:
            self.assertEqual(sum(n.startswith(start) for n in found), 1, start)

    def test_every_test_is_run_by_a_gate_step(self):
        files = {p.name: p.read_text() if p.suffix == ".py" else "" for p in (ROOT / "tests").glob("test_*") if p.is_file()}
        allow, _ = check_quirk_guards.allowlist((ROOT / check_quirk_guards.ALLOW).read_text())
        problems = unrun(files, dry_run(), [(key, flags) for key, (flags, _) in allow.items()])
        self.assertEqual(problems, [], "\n" + "\n".join(problems))


class HostBuild(unittest.TestCase):
    """What the host build refuses to do without a word."""
    def make(self, *args):
        env = {k: v for k, v in os.environ.items() if not k.startswith(("K2_", "HOST_", "MAKE", "MFLAGS"))}
        return subprocess.run(["make", *args], cwd=ROOT, env=env, capture_output=True, text=True, timeout=600)

    def test_an_unmapped_test_outside_every_suite_stops_make(self):
        r = self.make("-n", "test-run", "LFS_UNMAPPED_TESTS=test_fs test_gone")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("LFS_UNMAPPED_TESTS: test_gone in no SUITE_ list", r.stderr)

    def test_a_change_of_flags_rebuilds_an_existing_object(self):
        with tempfile.TemporaryDirectory() as d:
            obj = Path(d) / "obj/lib/src/core/fmt.o"

            def build(*flags):
                before = obj.stat().st_mtime_ns if obj.exists() else 0
                r = self.make(f"HOST_DIR={d}", str(obj), *flags)
                self.assertEqual(r.returncode, 0, r.stderr)
                return obj.stat().st_mtime_ns != before, b"__ubsan" in obj.read_bytes()
            self.assertEqual(build(), (True, True))
            self.assertEqual(build(), (False, True))
            self.assertEqual(build("HOST_UBSAN=0"), (True, False))
            self.assertEqual(build(), (True, True))
            self.assertEqual(build("HOST_K2_SPECROWS=1"), (True, True))


RUNS = """python3 tools/test_suites.py host-build/gen/suite_s.cpp test_in test_in2
python3 tools/test_suites.py host-build/gen/suite_never_run.cpp test_out
touch host-build/run/suite_s.ok
K2_DUMP=host-build timeout -k 10 1200 host-build/test_a && touch host-build/run/test_a.ok
node --test tests/test_w.mjs
python3 tools/py_tests.py -s tests -j 4
K2_DEVICE=any python3 -m pytest -q tests/test_listed.py
"""
CASE = "import unittest\nclass T(unittest.TestCase):\n    def test_x(self):\n        pass\n"
BARE = "def test_loose():\n    pass\n"


class Guard(unittest.TestCase):
    def check(self, files, **kw):
        return unrun(files, RUNS, **kw)

    def test_what_the_steps_run_passes(self):
        self.assertEqual(self.check({"test_a.cpp": "", "test_w.mjs": "", "test_c.py": CASE, "test_listed.py": BARE,
                                     "test_util.h": ""}), [])

    def test_a_suite_runs_its_members_only_when_it_runs(self):
        got = self.check({"test_in.cpp": "", "test_in2.cpp": "", "test_out.cpp": ""})
        self.assertEqual([p.split(":")[0] for p in got], ["tests/test_out.cpp"])

    def test_a_file_outside_every_list_is_named(self):
        got = self.check({"test_b.cpp": "", "test_v.mjs": "", "test_o.sh": ""})
        self.assertEqual([p.split(":")[0] for p in got], ["tests/test_b.cpp", "tests/test_o.sh", "tests/test_v.mjs"])

    def test_a_pytest_function_outside_the_list_is_named_beside_cases(self):
        got = self.check({"test_m.py": CASE + BARE})
        self.assertEqual(len(got), 1)
        self.assertIn("tests/test_m.py: test_loose: only pytest runs these", got[0])

    def test_a_shadowed_a_stray_and_an_empty_module_are_named(self):
        got = self.check({"test_d.py": CASE + "    def test_x(self):\n        pass\n",
                          "test_s.py": CASE + "class Loose:\n    def test_y(self):\n        pass\n",
                          "test_e.py": "x = 1\n"})
        self.assertEqual([p.split(": ")[1].split(" (")[0] for p in got], ["T.test_x", "holds no test", "Loose.test_y"])

    def test_a_mixin_of_a_case_and_a_test_class_are_told_apart(self):
        src = ("import unittest\nclass M:\n    def test_m(self):\n        pass\n"
               "class T(M, unittest.TestCase):\n    pass\n"
               "class TestP:\n    def test_p(self):\n        pass\n")
        self.assertEqual(python_tests(src), (["M.test_m"], ["TestP.test_p"], []))

    def test_a_flag_only_test_needs_its_pass(self):
        allow = [(("tests/test_a.cpp", "test_f"), {"K2_OPPO_PROBE": "1"})]
        self.assertEqual(len(self.check({"test_a.cpp": ""}, allow=allow)), 1)


if __name__ == "__main__":
    unittest.main()
