# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for the card / Black Box storage state in `k2_remote memory` and for `k2_remote fs check` / `scrub`."""
import contextlib
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import k2_remote as kr
from test_k2_remote_memory import PAYLOAD, FakeTransport, rsp


def with_rings(state, addr=0):
    return PAYLOAD + bytes([state]) + addr.to_bytes(4, "little")


class Storage(unittest.TestCase):
    def test_old_firmware_has_no_state(self):
        r = kr.decode_memory(PAYLOAD)
        self.assertIsNone(r["rings"])
        self.assertNotIn("debug ring storage", kr.render("memory", r))

    def test_on(self):
        r = kr.decode_memory(with_rings(0))
        self.assertEqual(r["rings"], "on")
        self.assertIn("debug ring storage: on", kr.render("memory", r))

    def test_not_free_from_older_firmware_names_the_sector(self):
        r = kr.decode_memory(with_rings(1, 0x080E5000))
        self.assertEqual((r["rings"], r["rings_addr"]), ("run-not-free", 0x080E5000))
        text = kr.render("memory", r)
        self.assertIn("debug ring storage: off, run not free at 0x080E5000", text)
        self.assertNotIn("reclaim", text)   # Store op 4 is retired

    def test_legacy_pending(self):
        self.assertIn("debug ring storage: off, legacy wipe pending", kr.render("memory", kr.decode_memory(with_rings(2))))


class FsCall(unittest.TestCase):
    def call(self, args, payload):
        link = kr.RemoteLink(FakeTransport([rsp(0x60, 1, 0, payload)]))
        a = kr.build_parser().parse_args(args)
        r = kr.COMMANDS[a.command](link, a)
        return link.transport.sent[0], r

    def test_reclaim_is_gone(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            kr.build_parser().parse_args(["fs", "reclaim"])


# The same vectors as tests/test_remote_proto.cpp (Store ops 5 and 6).
CHECK = bytes([1, 1, 40, 0, 105, 0, 3, 30, 0, 0, 1, 2, 12, 0, 0, 1])
SCRUB = bytes([1, 4, 0, 2, 1, 0, 38, 0, 105, 0])


class CheckScrub(FsCall):
    def test_check(self):
        sent, r = self.call(["fs", "check"], CHECK)
        self.assertEqual(sent[:6], bytes([0xA5, 0x4B, 0x60, 1, 1, 6]))
        self.assertEqual(r["action"], "check")
        self.assertTrue(r["ok"] and r["floor_ok"])
        self.assertEqual((r["used"], r["total"]), (40, 105))
        self.assertEqual(r["card_store"], {"files": 3, "records": 30, "bad": 0, "blocks": 1})
        self.assertEqual(r["cable_store"], {"files": 2, "records": 12, "bad": 0, "blocks": 1})
        text = kr.render("fs", r)
        self.assertIn("check: ok, 40 of 105 blocks used", text)
        self.assertIn("cards          30 in 3 files", text)
        self.assertNotIn("bad", text)

    def test_check_flags_bad_records_and_the_floor(self):
        p = bytearray(CHECK)
        p[1], p[9] = 0, 2
        text = kr.render("fs", self.call(["fs", "check"], bytes(p))[1])
        self.assertIn("storage full", text)
        self.assertIn("2 bad", text)

    def test_scrub(self):
        sent, r = self.call(["fs", "scrub"], SCRUB)
        self.assertEqual(sent[:6], bytes([0xA5, 0x4B, 0x60, 1, 1, 5]))
        self.assertEqual((r["action"], r["ok"], r["erased"], r["merged"], r["dups"], r["tmps"]), ("scrub", True, 4, 2, 1, 0))
        self.assertIn("scrub: ok, 4 free blocks erased, 2 files merged, 1 stale copy dropped; 38 of 105 blocks used",
                      kr.render("fs", r))


if __name__ == "__main__":
    unittest.main()
