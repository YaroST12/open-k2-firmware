#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The unittest modules of tests/ (make test), each in its own process, -j at a time: the same cases as one
`python3 -m unittest discover -s tests -p 'test_*.py'`, without waiting for each other. A module without unittest cases
(pytest-style) contributes nothing, as in discover. Only a failing module's output is printed."""
import argparse
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

NO_TESTS = 5      # python -m unittest: nothing ran


def run_module(start, path):
    r = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", start, "-p", path.name],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    ran = re.search(r"^Ran (\d+) tests? in ", r.stdout, re.M)
    skipped = re.search(r"^(?:OK|FAILED|NO TESTS RAN)\b.*\bskipped=(\d+)", r.stdout, re.M)
    n = int(ran.group(1)) if ran else 0
    ok = r.returncode == 0 or (r.returncode == NO_TESTS and ran is not None and n == 0)
    return path.name, ok, n, int(skipped.group(1)) if skipped else 0, r.stdout


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("-s", "--start", default="tests")
    ap.add_argument("-j", "--jobs", type=int, default=4)
    a = ap.parse_args(argv)
    modules = sorted(Path(a.start).glob("test_*.py"))
    if not modules:
        print(f"no test_*.py under {a.start}")
        return 1
    t0, total, skipped, bad = time.monotonic(), 0, 0, []
    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        for job in as_completed([pool.submit(run_module, a.start, m) for m in modules]):
            name, ok, n, skip, text = job.result()
            total += n
            skipped += skip
            if not ok:
                bad.append(name)
                print(f"==== {name}\n{text}", flush=True)
    print(f"Ran {total} tests in {time.monotonic() - t0:.0f} s ({len(modules)} modules), skipped={skipped}")
    print(f"FAILED ({', '.join(sorted(bad))})" if bad else "OK")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
