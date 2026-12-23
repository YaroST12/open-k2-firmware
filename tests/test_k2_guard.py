# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for "k2_remote.py fuse | charge-limit | supply" (tools/k2_guard.py, CMD_GUARD 0x5F): the arguments on the wire, the three
status blocks, refusals and the trace."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import k2_guard as g  # noqa: E402
import k2_remote as kr  # noqa: E402


def head(which, res=0, flags=1, own=1, cut=0, resets=0, cut_ms=0, mv=9000, ma=120):
    return struct.pack("<6B3H", which, res, flags, own, cut, resets, cut_ms, mv, ma)


FUSE = head(0, flags=9, cut=6, cut_ms=740) + struct.pack("<8B10H", 2, 1, 0, 0, 0, 150, 0, 10, 9500, 0, 3000, 300, 100, 500, 9710, 12, 0, 41)
LIMIT = head(1) + struct.pack("<4B3I3H2B4I", 1, 0, 1, 0, 10000, 0, 3600, 120, 1000, 60, 0, 0, 2500000, 500000, 61, 12000)
SUPPLY = head(2) + struct.pack("<8B4Hh13H", 4, 1, 0, 6, 4, 0, 0, 0, 12000, 2000, 12000, 12040, 40, 0, 3, 840, 20, 5000, 21000, 3000, 12900, 2150, 0, 0, 0, 22)


class Link:
    def __init__(self, res=0):
        self.res, self.calls = res, []

    def call(self, cmd, payload=b""):
        self.calls.append((cmd, bytes(payload)))
        class R:
            pass
        r = R()
        if cmd == kr.CMD_LEASE:
            r.payload = bytes([1, 30, 0, 30, 0, 0])
            return r
        assert cmd == kr.CMD_GUARD == g.CMD_GUARD
        op = payload[0]
        want = {0: 2, 1: 18, 2: 1, 3: 1, 4: 22, 5: 1, 6: 6, 7: 1, 8: 2}[op]
        assert len(payload) == want, (op, payload)
        if op == 8:
            pts = [(9000 + i, i, 20) for i in range(10)][payload[1]:payload[1] + 8]
            r.payload = bytes([10, 4, len(pts)]) + b"".join(struct.pack("<3H", *p) for p in pts)
            return r
        b = {0: FUSE, 1: LIMIT, 2: SUPPLY}[payload[1] if op == 0 else 0 if op < 4 else 1 if op < 6 else 2]
        r.payload = bytes([b[0], self.res if op else 0]) + b[2:]
        return r


def run(*argv, link=None):
    link = link or Link()
    a = kr.build_parser().parse_args(argv)
    return link, kr.COMMANDS[a.command](link, a)


class Guard(unittest.TestCase):
    def test_fuse_arm_bytes(self):
        link, r = run("fuse", "arm", "--ov", "9.5", "--oc", "3", "--op", "30", "--delay", "250", "--inverse")
        self.assertEqual(link.calls[0][1], bytes([1, 0]) + struct.pack("<4B6H", 1, 150, 0, 10, 9500, 0, 3000, 300, 250, 500))
        self.assertEqual(r["fuse"]["why"], "over-voltage")
        self.assertEqual(r["fuse"]["reaction_ms"], 41)
        text = kr.render("fuse", r)
        self.assertIn("tripped: over-voltage at 9710 mV", text)
        self.assertIn("output off (740 ms)", text)
        self.assertIn("NTC is not calibrated", text)

    def test_inline_reset_and_confirm(self):
        link, _ = run("fuse", "arm", "--ov", "9.5", "--inline", "reset", "--confirm")
        self.assertEqual(link.calls[0][1][1:3], bytes([1, 2]))
        with self.assertRaises(g.GuardRefused) as c:
            run("fuse", "arm", "--ov", "9.5", "--inline", "reset", link=Link(3))
        self.assertIn("--confirm", str(c.exception))

    def test_cut_words_say_what_is_true(self):
        behind = {"cut": "off", "cut_ms": 0, "resets": 2}
        self.assertEqual(g._cut_line(behind), ["cut: the link was reset, the current stopped"])
        self.assertEqual(g._cut_line({"cut": "off", "cut_ms": 40, "resets": 0}), ["cut: output off (40 ms)"])
        self.assertEqual(g._cut_line({"cut": "gave-up", "cut_ms": 0, "resets": 3}),
                         ["cut: the link was reset 3 times and the current kept flowing"])

    def test_limit(self):
        self.assertEqual(g.ENDS.index("another-sink"), 14)   # guard::End::Inline
        link, r = run("charge-limit", "arm", "--wh", "10", "--time", "3600", "--tail", "0.12")
        self.assertEqual(link.calls[0][1], bytes([4, 0]) + struct.pack("<3I3H2B", 10000, 0, 3600, 120, 1000, 60, 0, 0))
        self.assertEqual((r["limit"]["uwh"], r["limit"]["secs"], r["limit"]["tail_ms"]), (2500000, 61, 12000))
        self.assertIn("stops at 10 Wh or 3600 s or under 120 mA for 60 s (12 s so far)", kr.render("charge-limit", r))

    def test_supply(self):
        link, r = run("supply", "on", "12", "2", "--confirm")
        self.assertEqual(link.calls[0][1], bytes([6, 1]) + struct.pack("<2H", 12000, 2000))
        s = r["supply"]
        self.assertEqual((s["state"], s["mode"], s["type"], s["trim_mv"], s["ovp_mv"], s["gap_ms"]), ("on", "cv", "pps", 40, 12900, 22))
        self.assertIn("asked 12040 mV (trim +40", kr.render("supply", r))
        for argv in (("supply", "on", "-1", "2"), ("fuse", "arm", "--ov", "99")):
            with self.assertRaises(SystemExit):
                run(*argv)

    def test_supply_arms_the_lease_and_watch_keeps_it(self):
        link = Link()
        a = kr.build_parser().parse_args(["supply", "on", "12", "2", "--confirm", "--lease", "10"])
        r = kr.run_command(link, a, out=lambda *_: None)
        self.assertEqual(link.calls[0], (kr.CMD_LEASE, bytes([1, 10, 0])))
        self.assertTrue(r["lease"]["armed"])
        t = iter(range(100))
        a = kr.build_parser().parse_args(["supply", "watch", "--seconds", "6"])
        r = g.cmd_supply(Link(), a, sleep=lambda _: None, clock=lambda: next(t))
        self.assertGreater(len(r["supply_watch"]), 2)
        self.assertIn("supply on CV", g.render(r))

    def test_trace(self):
        link, r = run("fuse", "trace")
        self.assertEqual(len(link.calls), 2)
        self.assertEqual(len(r["fuse_trace"]["points"]), 10)
        self.assertEqual(kr.render("fuse", r).splitlines()[3][0], ">")


if __name__ == "__main__":
    unittest.main()
