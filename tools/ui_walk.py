#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Closed-loop UI walker for the K2 charger-test setup: every press is checked against the
expected (stage, cursor) read back from `charger-test status`, so scripted navigation never guesses.

    python3 tools/ui_walk.py [--rounds 8]

Walks Review -> Tests -> Custom -> Group -> back -> back -> a preset -> Review -> Spoof -> Review and reports each press
as ok / DROPPED (screen state unchanged) / WRONG (changed, but not as expected). It never presses OK
on the Review START row, and it never starts a test. Restores the "All tests" preset first.

The setup opens on Review, on START. Its rows Tests, Depth and Spoof each open a picker, and a pick or BACK returns to Review: a pick of
tests to START, the others to their row. Every cursor is a 0-based row; None below accepts any row (the device picks it).
Older firmware opens on Tests and goes on to Spoof cable and Review by itself, with START as Review's row 0: the row count of the
list on screen tells the two apart (Walk.review_first), and both are walked.
"""
import argparse
import sys
import time
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import k2_lock
import k2_remote as kr
import k2_select

DEFAULT_MASK = 0x38FFFF     # charger_test::kDefaultAlgorithms: every algorithm selected except the three revision rows (Class B included)
HUAWEI_BITS = 0x700         # afc, fcp, scp: out of every preset while Settings > Huawei/Samsung is off (the default)
DEFAULT_MASKS = (DEFAULT_MASK, DEFAULT_MASK & ~HUAWEI_BITS)
# Setup lists, 0-based. Review: 0 Tests, 1 Depth, 2 Spoof, 3 START, 4 Last result (once there is one); the k*Row names in
# src/ui/ui_charger_test.cpp. The Tests list ("algorithms"): 0 All tests, 1 PD only, 2 Legacy, 3 Vendor, 4 Custom... The Custom list: the
# families, then Done; a long OK opens a family's entries.
TESTS_ROW, SPOOF_ROW, START_ROW = 0, 2, 3
OLD_START_ROW = 0           # firmware that opens on Tests: Review has START and maybe Last result
TOP_ROW = 0
ALG_ALL_ROW, ALG_CUSTOM_ROW, ALG_FAMILY_ROW = 0, 4, 0   # Tests: All tests, Custom...; Custom: the first family (Huawei)
SETTLE_S = 0.8


class Walk:
    def __init__(self, link):
        self.link = link
        self.presses = 0
        self.dropped = 0
        self.wrong = 0
        self.log = []

    def where(self):
        st = kr.cmd_charger_test(self.link, Namespace(test_cmd="status"))
        return st["stage"], st["cursor"], st["selection"]["configured_mask"]

    @staticmethod
    def _landed(now, expect):
        """now = (stage, cursor, ...); a cursor of None in `expect` accepts any row (the device picks it)."""
        return now[0] == expect[0] and (expect[1] is None or now[1] == expect[1])

    def press(self, button, expect, long=False):
        """Press `button` (long = a long press); expect = (stage, cursor) after it. Returns True when it landed."""
        before = self.where()
        kr.cmd_press(self.link, Namespace(button=button, ms=0, long=long))
        self.presses += 1
        deadline, now = time.monotonic() + SETTLE_S, before
        while time.monotonic() < deadline:
            now = self.where()
            if self._landed(now, expect):
                self.log.append(f"ok       {button:5} {before[:2]} -> {now[:2]}")
                return True
            time.sleep(0.03)
        kind = "DROPPED" if now == before else "WRONG"
        if kind == "DROPPED":
            self.dropped += 1
        else:
            self.wrong += 1
        self.log.append(f"{kind:8} {button:5} {before[:2]} -> {now[:2]}, expected {expect}")
        return False

    def move_to(self, cursor):
        """+/- presses to a cursor on the current setup list (every step verified)."""
        while True:
            stage, cur, _ = self.where()
            if cur == cursor:
                return True
            nxt = cur + (1 if cursor > cur else -1)
            if not self.press("plus" if nxt > cur else "minus", (stage, nxt)):
                return False

    def review_first(self):
        """True on firmware whose setup opens on Review. Read on Review (4 or 5 rows; older 1 or 2) or on Tests (5 rows; older
        firmware has Settings under them, so 6 or 7). Never guessed: OK on row 0 of an older Review is START."""
        view = kr.decode_charger_test_view(self.link.call(kr.CMD_CHARGER_TEST, bytes([3])).payload)
        return view["rows"] >= 4 if view["stage"] == "review" else view["rows"] <= 5

    def to_algorithms(self):
        """To the Tests list from any setup screen."""
        for _ in range(6):
            stage = self.where()[0]
            if stage == "algorithms":
                return True
            if stage == "review" and self.review_first():
                return self.move_to(TESTS_ROW) and self.press("ok", ("algorithms", None))   # on the preset in force
            if stage not in ("custom", "group", "cable", "identity", "review", "ask", "refuse", "waiting", "listwarn"):
                return False
            # one BACK, wherever it lands: refuse (the Ra guard), listwarn and waiting return to Review with Rd released
            kr.cmd_press(self.link, Namespace(button="back", ms=0, long=False))
            self.presses += 1
            time.sleep(0.4)
        return self.where()[0] == "algorithms"

    def pick_all(self):
        """On the Tests list: pick "All tests", verify the default mask is in force, and end on Review's START."""
        first = self.review_first()
        if not self.move_to(ALG_ALL_ROW):
            return False
        ok = self.press("ok", ("review", START_ROW) if first else ("cable", None)) and self.where()[2] in DEFAULT_MASKS
        return ok and (first or self.press("ok", ("review", OLD_START_ROW)))   # older firmware: the identity in force, then Review

    def to_start(self):
        """All tests picked, the cursor on Review's START, nothing started."""
        return self.to_algorithms() and self.pick_all()

    def round(self):
        ok = self.to_algorithms() and self.move_to(ALG_CUSTOM_ROW) and self.press("ok", ("custom", TOP_ROW))
        ok = ok and self.move_to(ALG_FAMILY_ROW) and self.press("ok", ("group", TOP_ROW), long=True)
        ok = ok and self.press("back", ("custom", ALG_FAMILY_ROW))      # a family: BACK keeps the row
        ok = ok and self.press("back", ("algorithms", ALG_CUSTOM_ROW))  # Custom: BACK is the Tests list
        ok = ok and self.pick_all()
        if ok and self.review_first():
            ok = self.move_to(SPOOF_ROW) and self.press("ok", ("cable", None)) and self.press("back", ("review", SPOOF_ROW))
        elif ok:
            ok = self.press("back", ("cable", None))
        return ok                                                       # never OK on START


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rounds", type=int, default=8)
    ap.add_argument("--path")
    k2_select.add_argument(ap)
    ap.add_argument("--timeout", type=float, default=1.0)
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args(argv)
    if a.k2 or not a.path:
        rc = k2_select.apply_cli(a, "ui_walk")
        if rc:
            return rc
    with k2_lock.hold():
        link = kr.RemoteLink(kr.open_transport(a.path), a.timeout)
        link.call(kr.CMD_SET_PAGE, bytes([2]))                          # Charger test page
        w = Walk(link)
        good = 0
        for i in range(a.rounds):
            r = w.round()
            good += r
            print(f"round {i + 1}: {'ok' if r else 'FAILED'}")
        if a.verbose or good != a.rounds:
            print("\n".join(w.log))
        print(f"{good}/{a.rounds} rounds walked the setup; {w.presses} presses, "
              f"{w.dropped} dropped, {w.wrong} wrong")
        link.call(kr.CMD_SET_PAGE, bytes([0]))
        return 0 if good == a.rounds and not w.dropped and not w.wrong else 1


if __name__ == "__main__":
    sys.exit(main())
