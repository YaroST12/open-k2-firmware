# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/card_vid_backfill.py: fingerprint port, which ACKs count, sessions, classification."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import card_vid_backfill as b  # noqa: E402

# A recorded RX Source_Capabilities (6 PDOs, PD3.x) whose run saved card fp F9B73CB9 ([CARD] save line of the same run).
CAPS_RAW = "e0a1612c91810a2cd102002cb10400f44106006432dcc86432a4c91e7af00a"
CAPS_FP = 0xF9B73CB9


def rx(token, header, objs):
    return bytes([token, header & 255, header >> 8]) + b"".join(o.to_bytes(4, "little") for o in objs) + b"\0\0\0\0"


def ack(vid, pid, token=0xE0, src=True):
    h = 15 | (4 << 12) | (2 << 6) | (0x100 if src else 0)
    vdm = 0xFF00 << 16 | 1 << 15 | 1 << 6 | 1   # PD SVID, structured, ACK, Discover Identity
    return rx(token, h, [vdm, vid, 0, pid << 16])


def line(t, typ, raw):
    return json.dumps({"t_ms": t, "type": typ, "raw": raw.hex() if isinstance(raw, bytes) else raw, "kind": "trace"})


class Backfill(unittest.TestCase):
    def write(self, d, lines):
        p = Path(d) / "trace.jsonl"
        p.write_text("\n".join(lines) + "\n")
        return p

    def test_fingerprint_matches_a_saved_card(self):
        c = b.source_caps(bytes.fromhex(CAPS_RAW))
        self.assertEqual(len(c[0]), 6)
        self.assertEqual(b.fingerprint(*c), CAPS_FP)

    def test_only_the_sources_sop_ack_counts(self):
        self.assertEqual(b.source_identity(ack(0x2717, 0x1234)), (0x2717, 0x1234))
        self.assertIsNone(b.source_identity(ack(0x2717, 1, token=0xC0)))   # SOP': a cable
        self.assertIsNone(b.source_identity(ack(0x2717, 1, src=False)))    # a sink's answer
        self.assertIsNone(b.source_identity(ack(0xFFFF, 1)))
        self.assertIsNone(b.source_identity(ack(0, 1)))

    def test_sessions_pair_caps_and_identity(self):
        with tempfile.TemporaryDirectory() as d:
            self.write(d, [
                line(1, "RX", CAPS_RAW),
                line(2, "TX", ack(0x1111, 1)[1:-4]),   # the K2's own ACK: TX, ignored
                line(3, "RX", ack(0x2222, 2, src=False)),
                line(4, "RX", ack(0x3333, 3, token=0xC0)),
                line(5, "CC", "000200"),                                           # detach
                line(6, "RX", ack(0x4444, 4)),                                     # another attach: no caps there
                line(7, "CC", "000200"),
                line(8, "RX", CAPS_RAW),
                line(9, "RX", ack(0x2B01, 0x0042)),
            ])
            ev = b.evidence([d])
            self.assertEqual(list(ev), [CAPS_FP])
            self.assertEqual(list(ev[CAPS_FP]), [(0x2B01, 0x0042)])
            self.assertTrue(ev[CAPS_FP][(0x2B01, 0x0042)][0].endswith("trace.jsonl:9"))

    def test_classify(self):
        fp = f"{CAPS_FP:08X}"
        cards = [{"no": 1, "fp": fp, "vid": 0, "pid": 0}, {"no": 2, "fp": "00000001", "vid": 0, "pid": 0},
                 {"no": 3, "fp": fp, "vid": 0x05AC, "pid": 1}]
        rows = b.classify(cards, {CAPS_FP: {(0x2B01, 0x42): ["f:9"]}})
        self.assertEqual([r["status"] for r in rows], ["matched", "no evidence", "has id"])
        self.assertEqual((rows[0]["new_vid"], rows[0]["new_pid"]), (0x2B01, 0x42))
        rows = b.classify(cards[:1], {CAPS_FP: {(0x2B01, 0x42): ["f:9"], (0x2B01, 0x43): ["g:1"]}})
        self.assertEqual(rows[0]["status"], "conflicting")   # same vid, other pid: still a conflict


if __name__ == "__main__":
    unittest.main()
