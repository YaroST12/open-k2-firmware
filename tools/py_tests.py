#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The unittest modules of tests/ (make test), one process per area (test_k2_rig*, test_flasher*, ...), -j at a time: the same cases
as one `python3 -m unittest discover -s tests -p 'test_*.py'`, without waiting for each other. The modules of an area share their
imports and recorded fixtures. A module without unittest cases (pytest-style) contributes nothing, as in discover. Only a
failing area's output is printed."""
import argparse
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

NO_TESTS = 5      # python -m unittest: nothing ran
JOIN = {"charger_export": "pd_spec"}   # a module that uses another area's fixture (the PD Spec blob a host build writes)


def area(name):
    """test_flasher_wipe.py -> flasher; k2, check and gen say little: test_k2_rig_web.py -> k2_rig."""
    stem = name.removesuffix(".py").removeprefix("test_")
    words = JOIN.get(stem, stem).split("_")
    return "_".join(words[:2 if words[0] in ("k2", "check", "gen") else 1])


def run_area(start, names):
    path = os.pathsep.join(p for p in (str(start), os.environ.get("PYTHONPATH")) if p)
    r = subprocess.run([sys.executable, "-m", "unittest", *(n.removesuffix(".py") for n in names)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", env={**os.environ, "PYTHONPATH": path})
    ran = re.search(r"^Ran (\d+) tests? in ", r.stdout, re.M)
    skipped = re.search(r"^(?:OK|FAILED|NO TESTS RAN)\b.*\bskipped=(\d+)", r.stdout, re.M)
    n = int(ran.group(1)) if ran else 0
    ok = r.returncode == 0 or (r.returncode == NO_TESTS and ran is not None and n == 0)
    failed = {m + ".py" for line in re.findall(r"^(?:FAIL|ERROR): .*", r.stdout, re.M) for m in re.findall(r"\btest_\w+", line)} & set(names)
    return [] if ok else sorted(failed) or names, n, int(skipped.group(1)) if skipped else 0, r.stdout


def main(argv=None):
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
    print(f"Ran {total} tests in {time.monotonic() - t0:.0f} s ({len(modules)} modules), skipped={skipped}")
    print(f"FAILED ({', '.join(sorted(bad))})" if bad else "OK")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
