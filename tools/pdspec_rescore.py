#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Recalculate the PD Spec scores of the published charger files (<data>/<slug>/charger.json) from their stored per-check counts
(docs/features/PD_SPEC_CHECK.md "Score"). Only the scores move: each check's penalty, the run's score and the groups' penalty and
worst finding. A run without the counts is listed and its file left as it is.

    python3 tools/pdspec_rescore.py [--data docs/charger-tests] [--check]

--check writes nothing and exits 1 when a file does not carry the rule's scores."""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pdspec_blob  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--data", default=os.path.join(ROOT, "docs", "charger-tests"))
    p.add_argument("--check", action="store_true")
    a = p.parse_args(argv)
    stale = bad = 0
    for slug in sorted(os.listdir(a.data)):
        path = os.path.join(a.data, slug, "charger.json")
        if not os.path.isfile(path):
            continue
        with open(path) as f:
            text = f.read()
        data = json.loads(text)
        whole = True
        for i, e in enumerate(data.get("lists") or [], 1):
            run = e.get("pdspec")
            if not run:
                continue
            old = run.get("score")
            try:
                pdspec_blob.rescore_run(run)
            except ValueError as err:
                print(f"{slug} list {i}: cannot recalculate ({err}); score {old} left as it is")
                whole = False
                bad += 1
                continue
            print(f"{slug} list {i}: {old} -> {run['score']}")
        new = json.dumps(data, indent=1) + "\n"
        if whole and new != text:
            stale += 1
            if not a.check:
                with open(path, "w") as f:
                    f.write(new)
    if a.check and stale:
        print(f"{stale} file(s) do not carry the rule's scores: run tools/pdspec_rescore.py")
    return 1 if bad or (a.check and stale) else 0


if __name__ == "__main__":
    sys.exit(main())
