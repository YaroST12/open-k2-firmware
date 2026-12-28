# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/pdspec_rescore.py: the published charger files' PD Spec scores under the score rule, from their stored per-check data."""
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
os.environ.setdefault("K2_DEVICE", "any")
sys.path.insert(0, str(ROOT / "tools"))

import pdspec_rescore  # noqa: E402


def check(key, weight, n, fails, penalty, verdict="fail"):
    return {"key": key, "label": key, "kind": "max", "unit": "mv", "weight": weight, "verdict": verdict, "n": n, "fails": fails,
            "penalty": penalty, "worst": 1, "lo": 0, "hi": 0, "a": 0, "b": 0}


def run_cli(*args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = pdspec_rescore.main(list(args))
    return rc, out.getvalue()


class Rescore(unittest.TestCase):
    def write(self, d, checks, **extra):
        os.makedirs(os.path.join(d, "bench"))
        path = os.path.join(d, "bench", "charger.json")
        sp = {"score": sum(c.get("penalty", 0) for c in checks), "checks": checks, **extra}
        with open(path, "w") as f:
            f.write(json.dumps({"format": 2, "lists": [{"card": {"no": 1}, "pdspec": sp}]}, indent=1) + "\n")
        return path

    def test_old_scores_are_recalculated_from_the_checks(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, [check("pps_stable", 3, 1776, 213, 639), check("pps_settle", 1, 990, 544, 0, "unverified"),
                                  check("pdp_pps", 3, 1, 1, 3)])
            self.assertEqual(run_cli("--data", d, "--check")[0], 1)
            rc, text = run_cli("--data", d)
            self.assertEqual(rc, 0)
            self.assertIn("bench list 1: 642 -> 18", text)
            with open(path) as f:
                sp = json.load(f)["lists"][0]["pdspec"]
            self.assertEqual(sp["score"], 18)
            self.assertEqual([c["penalty"] for c in sp["checks"]], [15, 0, 3])
            self.assertEqual([c["fails"] for c in sp["checks"]], [213, 544, 1])   # the counts stay
            self.assertEqual(sum(g["penalty"] for g in sp.get("groups") or []), 0)   # a file without groups gets none
            self.assertEqual(run_cli("--data", d, "--check")[0], 0)

    def test_a_file_without_the_counts_is_listed_and_left_alone(self):
        with tempfile.TemporaryDirectory() as d:
            c = check("pps_stable", 3, 1776, 213, 639)
            del c["n"]
            path = self.write(d, [c])
            before = Path(path).read_text()
            rc, text = run_cli("--data", d)
            self.assertEqual(rc, 1)
            self.assertIn("cannot recalculate", text)
            self.assertEqual(Path(path).read_text(), before)

    def test_an_older_exports_tool_groups_keep_their_counts(self):
        with tempfile.TemporaryDirectory() as d:
            g = {"group": "Stable levels", "pass": 0, "fail": 1, "penalty": 639, "worst": None}
            path = self.write(d, [check("pps_stable", 3, 1776, 213, 639)], groups=[g])
            self.assertEqual(run_cli("--data", d)[0], 0)
            with open(path) as f:
                got = json.load(f)["lists"][0]["pdspec"]["groups"][0]
            self.assertEqual((got["group"], got["fail"], got["penalty"], got["worst"]["key"]), ("Stable levels", 1, 15, "pps_stable"))

    def test_the_published_files_carry_the_rule(self):
        rc, text = run_cli("--data", str(ROOT / "docs" / "charger-tests"), "--check")
        self.assertEqual(rc, 0, text)


if __name__ == "__main__":
    unittest.main()
