#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The unittest modules of tests/ (make test), one process per area (test_k2_rig*, test_flasher*, ...), -j at a time: the same cases
as one `python3 -m unittest discover -s tests -p 'test_*.py'`, without waiting for each other. The modules of an area share their
imports and recorded fixtures. A module without unittest cases (pytest-style) contributes nothing, as in discover. Only a
failing area's output is printed.

An area passes when each of its modules was loaded and the tests they hold were run: its process says how many tests each module
gave (`--area`), and that must add up to unittest's own "Ran N tests". A module that ends the process fails the area."""
import argparse
import os
import re
import subprocess
import sys
import time
import traceback
import unittest
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

HELD = "py_tests: "      # one line per module: its name and the number of its tests
JOIN = {"charger_export": "pd_spec"}   # a module that uses another area's fixture (the PD Spec blob a host build writes)


def area(name):
    """test_flasher_wipe.py -> flasher; k2, check and gen say little: test_k2_rig_web.py -> k2_rig."""
    stem = name.removesuffix(".py").removeprefix("test_")
    words = JOIN.get(stem, stem).split("_")
    return "_".join(words[:2 if words[0] in ("k2", "check", "gen") else 1])


def area_process(names):
    """The process of one area: load every module, say what each holds, run it all."""
    suite, ok = unittest.TestSuite(), True
    for name in names:
        try:
            tests = unittest.defaultTestLoader.loadTestsFromName(name)
        except BaseException:   # SystemExit too: a module that exits at import must not take the others with it
            print(f"ERROR: {name} does not load\n{traceback.format_exc()}", file=sys.stderr, flush=True)
            ok = False
            continue
        print(f"{HELD}{name} {tests.countTestCases()}", file=sys.stderr, flush=True)
        suite.addTests(tests)
    return 0 if unittest.TextTestRunner().run(suite).wasSuccessful() and ok else 1


def run_area(start, names):
    path = os.pathsep.join(p for p in (str(start), os.environ.get("PYTHONPATH")) if p)
    r = subprocess.run([sys.executable, __file__, "--area", *(n.removesuffix(".py") for n in names)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", env={**os.environ, "PYTHONPATH": path})
    ran = re.search(r"^Ran (\d+) tests? in ", r.stdout, re.M)
    skipped = re.search(r"^(?:OK|FAILED|NO TESTS RAN)\b.*\bskipped=(\d+)", r.stdout, re.M)
    n = int(ran.group(1)) if ran else 0
    held = {m + ".py": int(k) for m, k in re.findall(rf"^{HELD}(\w+) (\d+)$", r.stdout, re.M)}
    failed = {m + ".py" for line in re.findall(r"^(?:FAIL|ERROR): .*", r.stdout, re.M) for m in re.findall(r"\btest_\w+", line)} & set(names)
    failed |= set(names) - set(held)
    text = r.stdout
    if not ran:
        text += f"\nthe process ended (exit {r.returncode}) before unittest reported its tests\n"
    elif n != sum(held.values()):
        text += f"\nran {n} of the {sum(held.values())} tests the modules hold\n"
    ok = r.returncode == 0 and ran and set(held) == set(names) and n == sum(held.values())
    return [] if ok else sorted(failed) or names, n, int(skipped.group(1)) if skipped else 0, text


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv[:1] == ["--area"]:
        return area_process(argv[1:])
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("-s", "--start", default="tests")
    ap.add_argument("-j", "--jobs", type=int, default=4)
    a = ap.parse_args(argv)
    modules = sorted(p.name for p in Path(a.start).glob("test_*.py"))
    if not modules:
        print(f"no test_*.py under {a.start}")
        return 1
    areas = {}
    for m in modules:
        areas.setdefault(area(m), []).append(m)
    t0, total, skipped, bad = time.monotonic(), 0, 0, []
    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        for job in as_completed([pool.submit(run_area, a.start, names) for names in areas.values()]):
            failed, n, skip, text = job.result()
            total += n
            skipped += skip
            if failed:
                bad += failed
                print(f"==== {', '.join(failed)}\n{text}", flush=True)
    print(f"Ran {total} tests in {time.monotonic() - t0:.0f} s ({len(modules)} modules), skipped={skipped}"
          + (" (narrow)" if os.environ.get("K2_TEST_QUICK") else ""))
    print(f"FAILED ({', '.join(sorted(bad))})" if bad else "OK")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
