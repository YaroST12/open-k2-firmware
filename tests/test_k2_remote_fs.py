# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for the card / Black Box storage state in `k2_remote memory` and for `k2_remote fs reclaim` (Store op 4)."""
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
        self.assertNotIn("card/BB storage", kr.render("memory", r))

    def test_on(self):
        r = kr.decode_memory(with_rings(0))
        self.assertEqual(r["rings"], "on")
        self.assertIn("card/BB storage: on", kr.render("memory", r))

    def test_not_free_in_the_volume_part_suggests_reclaim(self):
        r = kr.decode_memory(with_rings(1, 0x080E5000))
        self.assertEqual((r["rings"], r["rings_addr"]), ("run-not-free", 0x080E5000))
        self.assertIn("card/BB storage: off, run not free at 0x080E5000, run `fs reclaim`", kr.render("memory", r))

    def test_not_free_in_a_ring_has_no_reclaim_hint(self):
        text = kr.render("memory", kr.decode_memory(with_rings(1, kr.RING_BASE + 0x800)))
        self.assertIn("card/BB storage: off, run not free at 0x080F8000", text)
        self.assertNotIn("reclaim", text)

    def test_legacy_pending(self):
        self.assertIn("card/BB storage: off, legacy wipe pending", kr.render("memory", kr.decode_memory(with_rings(2))))


class Reclaim(unittest.TestCase):
    def call(self, args, payload):
        link = kr.RemoteLink(FakeTransport([rsp(0x60, 1, 0, payload)]))
        a = kr.build_parser().parse_args(args)
        r = kr.COMMANDS[a.command](link, a)
        return link.transport.sent[0], r

    def test_dry_run_sends_op_4_only(self):
        sent, r = self.call(["fs", "reclaim"], bytes([1, 19]) + (0x080E5000).to_bytes(4, "little"))
        self.assertEqual(sent[:7], bytes([0xA5, 0x4B, 0x60, 1, 1, 4, 0]))   # one payload byte: no confirm
        self.assertEqual((r["outcome"], r["sectors"], r["addr"]), ("would-erase", 19, 0x080E5000))
        text = kr.render("fs", r)
        self.assertIn("would erase 19 sectors from 0x080E5000", text)
        self.assertIn("--confirm", text)

    def test_confirm_erases_and_asks_for_a_reboot(self):
        sent, r = self.call(["fs", "reclaim", "--confirm"], bytes([0, 19]) + (0x080E5000).to_bytes(4, "little"))
        self.assertEqual(sent[:7], bytes([0xA5, 0x4B, 0x60, 1, 2, 4, 1]))
        self.assertEqual(r["outcome"], "erased")
        self.assertIn("erased 19 sectors", kr.render("fs", r))
        self.assertIn("reboot", kr.render("fs", r))

    def test_ring_not_ours_names_the_sector(self):
        _, r = self.call(["fs", "reclaim"], bytes([5, 0]) + (0x080FA000).to_bytes(4, "little"))
        self.assertEqual(r["outcome"], "ring-not-ours")
        self.assertIn("0x080FA000", kr.render("fs", r))


# The same vectors as tests/test_remote_proto.cpp (Store ops 5 and 6).
CHECK = bytes([1, 1, 40, 0, 105, 0, 3, 30, 0, 0, 1, 2, 12, 0, 0, 1])
SCRUB = bytes([1, 4, 0, 2, 1, 0, 38, 0, 105, 0])


class CheckScrub(Reclaim):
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
