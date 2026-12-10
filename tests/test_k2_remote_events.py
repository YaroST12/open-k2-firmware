# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for `k2_remote events` (CMD_EVENTS 0x10, the A8 change reports of k2/core/change_events.hpp): the report
and reply decoders, the seq bookkeeping, and the command against a fake K2 that pushes events between and during
responses."""
import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import k2_remote as kr


def rsp(cmd, seq, status, payload=b""):
    return (bytes([0xA6, 0x4B, cmd, seq, status, len(payload)]) + payload).ljust(64, b"\x00")


def evt(seq, mask):
    return bytes([0xA8, 0x4B, 1, seq, 0, 1, mask]).ljust(64, b"\x00")


class FakeK2:
    """Answers EVENTS like the firmware; `script` maps the n-th written frame to the frames read after it."""

    def __init__(self, seq=40, idle=None):
        self.on, self.seq, self.sent, self.q = False, seq, [], []
        self.idle = list(idle or [])       # frames read while no request is out (the K2 pushing on its own)

    def write(self, d):
        d = bytes(d)
        self.sent.append(d)
        cmd, seq, op = d[2], d[3], d[5]
        was = self.on
        if op == kr.EV_ARM:
            self.on = True
        elif op == kr.EV_OFF:
            self.on = False
        if self.idle and op == kr.EV_ARM and was:   # a keepalive answered with an event in front of it
            self.q.append(self.idle.pop(0))
        self.q.append(rsp(cmd, seq, 0, bytes([int(self.on), self.seq, int(was), 0xFF])))

    def read(self, ms):
        if self.q:
            return self.q.pop(0)
        if self.idle:
            return self.idle.pop(0)
        return b""


class Decode(unittest.TestCase):
    def test_event_report(self):
        self.assertTrue(kr.is_event(evt(3, 5)))
        self.assertFalse(kr.is_response(evt(3, 5)))
        e = kr.decode_event(evt(7, 0x05))
        self.assertEqual((e["kind"], e["seq"], e["mask"]), (1, 7, 5))
        self.assertEqual([n for n, v in e["bits"].items() if v], ["cards", "pdspec"])
        with self.assertRaises(kr.FrameError):
            kr.decode_event(rsp(0x10, 1, 0))

    def test_reply(self):
        r = kr.decode_events_reply(bytes([1, 9, 0, 0xFF]))
        self.assertEqual((r["on"], r["seq"], r["was_on"]), (True, 9, False))
        self.assertEqual(r["supported"], list(kr.CHANGE_BITS))

    def test_call_skips_events(self):
        t = FakeK2()
        t.q = [evt(1, 1)]                  # an event in front of the answer: call() still gets its response
        link = kr.RemoteLink(t, 1.0)
        self.assertEqual(link.call(kr.CMD_EVENTS, bytes([0])).payload[:2], bytes([0, 40]))


class Tracker(unittest.TestCase):
    def test_seq(self):
        tr = kr.ChangeTracker()
        self.assertIsNone(tr.armed({"seq": 254, "was_on": False}))
        self.assertEqual(tr.event({"seq": 255, "mask": 1})["lost"], False)
        self.assertEqual(tr.event({"seq": 0, "mask": 2})["lost"], False)   # wraps
        e = tr.event({"seq": 2, "mask": 2})
        self.assertEqual((e["lost"], e["mask"], e["bits"]["resync"]), (True, 0xFF, True))
        self.assertIsNone(tr.armed({"seq": 2, "was_on": True}))
        self.assertEqual(tr.armed({"seq": 4, "was_on": True})["lost"], True)     # a report never seen
        self.assertEqual(tr.armed({"seq": 1, "was_on": False})["lost"], True)    # rebooted: counts again
        self.assertEqual(tr.event({"seq": 2, "mask": 8})["lost"], False)


class Command(unittest.TestCase):
    def run_events(self, t, *argv):
        lines = []
        a = kr.build_parser().parse_args(["events", *argv])
        clock = iter(range(0, 10_000)).__next__   # one "second" per call: the keepalive comes due every few reads
        res = kr.cmd_events(kr.RemoteLink(t, 1.0), a, out=lines.append, clock=clock)
        return res, [json.loads(x) for x in lines]

    def test_prints_events_as_json_lines(self):
        t = FakeK2(idle=[evt(41, 0x01), b"[LOG] text\n".ljust(64, b"\x00"), evt(42, 0x12)])
        res, ev = self.run_events(t, "--count", "2")
        self.assertIsNone(res)
        self.assertEqual(t.sent[0][:6], bytes([0xA5, 0x4B, 0x10, 1, 1, kr.EV_ARM]))
        self.assertEqual([(e["seq"], e["lost"], e["mask"]) for e in ev], [(41, False, 1), (42, False, 0x12)])
        self.assertTrue(ev[1]["bits"]["run"] and ev[1]["bits"]["settings"])
        self.assertEqual(t.sent[-1][5], kr.EV_OFF)   # turned off at the end
        self.assertFalse(t.on)

    def test_event_during_keepalive_is_kept(self):
        t = FakeK2()
        t.idle = []
        a = kr.build_parser().parse_args(["events", "--count", "1"])
        link = kr.RemoteLink(t, 1.0)
        lines = []
        ticks = iter([0, 0, 0, 100, 100, 100, 100, 100, 100, 100, 100, 100]).__next__
        t.idle = [evt(41, 0x04)]           # sent only in front of the keepalive's answer
        orig = t.read
        t.read = lambda ms: orig(ms) if t.q else b""
        kr.cmd_events(link, a, out=lines.append, clock=ticks)
        self.assertEqual(json.loads(lines[0])["bits"]["pdspec"], True)
        self.assertGreaterEqual(sum(1 for f in t.sent if f[5] == kr.EV_ARM), 2)

    def test_status(self):
        t = FakeK2()
        a = kr.build_parser().parse_args(["events", "--status"])
        r = kr.cmd_events(kr.RemoteLink(t, 1.0), a)
        self.assertEqual((r["on"], r["seq"]), (False, 40))


if __name__ == "__main__":
    unittest.main()
