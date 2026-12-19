# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import k2_remote as kr  # noqa: E402

HERE = os.path.dirname(__file__)
PAYLOAD = bytes.fromhex(open(os.path.join(HERE, "fixtures", "report_card_sample.hex")).read().strip())
SAMPLE = json.load(open(os.path.join(HERE, "fixtures", "report_card_sample.json")))


def chunks(payload=PAYLOAD):
    # v4: 162 bytes = 4 chunks of 48 bytes (48*4=192, but we only have 162, so the last chunk is shorter)
    n_chunks = (len(payload) + 47) // 48   # ceiling division
    return [bytes([0, k]) + payload[48 * k:48 * (k + 1)] for k in range(n_chunks)]


class Link:
    def __init__(self, replies):
        self.replies, self.sent = list(replies), []

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, bytes(payload)))
        p = self.replies.pop(0)

        class R:
            pass
        r = R()
        r.payload = p
        return r


NOTAG = [bytes([2]), bytes([2]), bytes([2]), bytes([2])]   # TAG, PROV of the test and of the PD Spec section, IDENT: NotFound (an older save)
NOPROV = {"fw": None, "fw_hash": SAMPLE["fw"], "cable_seen": None, "pd_spec": None, "identity": None}   # what a card without provenance gains


def run(argv, replies):
    link = Link(replies)
    a = kr.build_parser().parse_args(argv)
    return kr.COMMANDS[a.command](link, a), link


class Cards(unittest.TestCase):
    def test_command_id(self):
        self.assertEqual(kr.CMD_CARDS, 0x62)

    def test_list(self):
        r, l = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks() + NOTAG)
        self.assertEqual(r["list"][0], {**SAMPLE, **NOPROV})
        self.assertEqual(l.sent[0], (0x62, bytes([0, 0, 1])))
        n_chunks = len(chunks())
        self.assertEqual(l.sent[1:], [(0x62, bytes([1, 3, 0, k])) for k in range(n_chunks)] + [(0x62, bytes([6, 3, 0])),
                                      (0x62, bytes([8, 3, 0, 0])), (0x62, bytes([8, 3, 0, 1])),
                                      (0x62, bytes([9, 3, 0]))])
        self.assertIn("Desk 65W", kr.render("cards", r))
        self.assertEqual(kr.render("cards", {"cards": "list", "list": []}), "no report cards")

    def test_show_uses_the_summary_format(self):
        r, _ = run(["cards", "show", "3"], chunks() + NOTAG)
        text = kr.render("cards", r)
        self.assertIn("Card 3 · Desk 65W", text)
        self.assertIn("- SCP: ✗ no power monitor", text)
        self.assertIn("- AFC: ✓ up to 9 V, ✗ 12 V (no response)", text)

    def test_a_repeated_card_lists_and_shows_its_repeat(self):
        rec = bytearray(PAYLOAD)
        rec[33] = 7
        rec.extend(b"\0" * (196 - len(rec)))
        rec[190:196] = bytes([3, 9, 0, 0x10, 0x0E, 0])   # x3, last at boot 9, uptime 3600 s
        r, l = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks(bytes(rec)) + NOTAG)
        self.assertEqual(len(l.sent), 1 + 5 + 4)   # a 196 byte payload is five chunks of 48; TAG, two PROV, IDENT
        text = kr.render("cards", r)
        self.assertIn("same x3, last boot 9 up 3600s", text)
        r, _ = run(["cards", "show", "3"], chunks(bytes(rec)) + NOTAG)
        self.assertIn("same result x3, last boot 9 uptime 3600 s", kr.render("cards", r))
        r, _ = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks() + NOTAG)   # a card seen once has no such text
        self.assertNotIn("same", kr.render("cards", r))

    def test_a_card_with_a_list_shows_it(self):
        pdos = [0x0001912C, 0x0002D12C]
        tag = bytes([0, 1, 2, 0]) + (7).to_bytes(4, "little") + (0xABCD).to_bytes(4, "little") + (65).to_bytes(2, "little") \
            + b"".join(p.to_bytes(4, "little") for p in pdos)
        r, l = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks() + [tag] + NOTAG[1:])
        self.assertEqual(r["list"][0]["list"], {"cls": "5A", "n": 2, "fp": 7, "sid": 0xABCD, "w": 65, "pdos": pdos})
        self.assertIn("list 65W 5A 2 PDOs id=0000ABCD", kr.render("cards", r))
        r, _ = run(["cards", "show", "3"], chunks() + [tag] + NOTAG[1:])
        self.assertIn("- List: 65W, 2 PDOs, cable 5A, charger id 0000ABCD", kr.render("cards", r))
        untagged = tag[:8] + bytes(4) + tag[12:]   # sid 0: a charger with no stable id
        r, _ = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks() + [untagged] + NOTAG[1:])
        self.assertIn("list 65W 5A 2 PDOs id=none", kr.render("cards", r))
        r, _ = run(["cards", "show", "3"], chunks() + [untagged] + NOTAG[1:])
        self.assertIn("charger id none", kr.render("cards", r))
        # an older firmware answers op 6 with bad argument: the card still lists, untagged
        class Old(Link):
            def call(self, cmd, payload=b""):
                if payload[:1] in (bytes([6]), bytes([8]), bytes([9])):
                    raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
                if payload[:1] == bytes([0]) and len(payload) == 3:   # LIST with flags: the older validator takes 1 or 2 bytes
                    raise kr.RemoteError(kr.STATUS_BAD_LENGTH, cmd)
                return super().call(cmd, payload)
        link = Old([bytes([0, 1, 1, 3, 0])] + chunks())
        out = kr.COMMANDS["cards"](link, kr.build_parser().parse_args(["cards", "list"]))
        self.assertNotIn("list", out["list"][0])
        self.assertEqual(link.sent[0], (0x62, bytes([0, 0])))   # the flagged LIST was refused, the plain one went through

    def test_provenance_of_both_parts(self):   # CARDS op 8: the test's and the PD Spec section's build and cable
        def rec(flags, vid=0, pid=0, vdo1=0, a=0, v=0, speed=0, builtin=0, seq=0):
            return (bytes([1, flags, 1, 4, 2]) + (3).to_bytes(3, "little") + (0xABCD1234).to_bytes(4, "little") + vid.to_bytes(2, "little")
                    + pid.to_bytes(2, "little") + vdo1.to_bytes(4, "little") + bytes(4) + bytes([a, v, speed, builtin]) + seq.to_bytes(2, "little"))
        spoof = rec(0x20 | 3, 0x2717, 0, 0x00082040, 5, 20, 2, 3)               # fw known, the Xiaomi built-in (id 2) answered
        real = rec(0x20 | 0x10 | 0x08 | 1, 0x2B01, 0x4051, 0x000A2640, 5, 50, 4)   # dirty build, a real EPR e-marker
        ident = bytes([1, 1, 3, 0]) + b"".join(v.to_bytes(4, "little") for v in (0x01802B01, 0x123, 0x00200100, 0, 0, 0))   # ACK, 3 VDOs
        r, l = run(["cards", "show", "3"], chunks() + [bytes([2]), bytes([0]) + spoof + b"Xiaomi 6A", bytes([0]) + real, bytes([0]) + ident])
        c = r["card"]
        self.assertEqual(l.sent[-3:], [(0x62, bytes([8, 3, 0, 0])), (0x62, bytes([8, 3, 0, 1])), (0x62, bytes([9, 3, 0]))])
        self.assertEqual((c["identity"]["outcome"], c["identity"]["vid"], c["identity"]["pid"], c["identity"]["xid"]), ("ack", 0x2B01, 0x20, 0x123))
        self.assertIn("Charger identity: 2B01:0020", kr.render("cards", r))
        self.assertEqual(c["fw"], "1.4.2-3-abcd1234")
        self.assertEqual(c["fw_hash"], SAMPLE["fw"])
        self.assertEqual(c["cable_seen"], {"kind": "spoof", "vid": 0x2717, "pid": 0, "vdos": [0x00082040], "max_current_a": 5,
                                           "max_voltage_v": 20, "max_power_w": 100, "epr": False, "active": False,
                                           "speed": "USB 3.2 Gen2 (10G)", "name": "Xiaomi 6A", "spoof_id": 2, "clone": None})
        self.assertEqual(c["pd_spec"]["fw"], "1.4.2-3-abcd1234-dirty")
        self.assertEqual(c["pd_spec"]["cable_seen"]["kind"], "emarker")
        self.assertEqual(c["pd_spec"]["cable_seen"]["max_power_w"], 240)
        self.assertIsNone(c["pd_spec"]["cable_seen"]["name"])
        text = kr.render("cards", r)
        self.assertIn("- Test made with: firmware 1.4.2-3-abcd1234, cable Spoof Xiaomi 6A 2717:0000", text)
        self.assertIn("- PD Spec made with: firmware 1.4.2-3-abcd1234-dirty, cable 5A 50V EPR 2B01:4051", text)
        # nobody asked: the kind alone; a record of a newer layout reads as none
        nr = rec(0x20)
        r, _ = run(["cards", "show", "3"], chunks() + [bytes([2]), bytes([0]) + nr, bytes([0]) + bytes([2]) + nr[1:], bytes([2])])
        self.assertEqual(r["card"]["cable_seen"]["kind"], "not-read")
        self.assertIsNone(r["card"]["cable_seen"]["vid"])
        self.assertEqual(r["card"]["cable_seen"]["vdos"], [])
        self.assertIsNone(r["card"]["pd_spec"])
        self.assertIn("cable Not read", kr.render("cards", r))

    def test_export_writes_a_json_array(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "x.json")
            r, _ = run(["cards", "export", "--out", out], [bytes([0, 1, 1, 3, 0])] + chunks() + NOTAG)
            self.assertEqual(r["count"], 1)
            self.assertEqual(json.load(open(out)), [{**SAMPLE, **NOPROV}])

    def test_rename(self):
        r, l = run(["cards", "rename", "3", "Desk 65W"], [bytes([0, 3, 0])] + chunks())
        self.assertEqual(l.sent[0], (0x62, bytes([2, 3, 0]) + b"Desk 65W"))
        self.assertIn("is now Desk 65W", kr.render("cards", r))
        with self.assertRaises(kr.FcRefused):
            run(["cards", "rename", "3", "x" * 21], [])
        with self.assertRaises(kr.FcRefused):
            run(["cards", "rename", "3", ""], [])

    def test_set_id(self):
        r, l = run(["cards", "set-id", "3", "--vid", "0x2B01", "--pid", "0x0042"], [bytes([0, 3, 0])] + chunks())
        self.assertEqual(l.sent[0], (0x62, bytes([4, 3, 0, 0x01, 0x2B, 0x42, 0x00])))
        self.assertIn("charger id", kr.render("cards", r))
        for bad in ("0", "0xFFFF"):
            with self.assertRaises(kr.FcRefused):
                run(["cards", "set-id", "3", "--vid", bad, "--pid", "1"], [])

    def test_merge(self):   # op 10 [10, src u16, dst u16, 1]
        with self.assertRaises(kr.FcRefused):
            run(["cards", "merge", "1", "19"], [])
        with self.assertRaises(kr.FcRefused):
            run(["cards", "merge", "19", "19", "--confirm"], [])
        r, l = run(["cards", "merge", "1", "19", "--confirm"], [bytes([0, 19, 0])] + chunks() + NOTAG)
        self.assertEqual(l.sent[0], (0x62, bytes([10, 1, 0, 19, 0, 1])))
        self.assertEqual(l.sent[1], (0x62, bytes([1, 19, 0, 0])))
        self.assertIn("merged card 1 into card 19: Desk 65W", kr.render("cards", r))
        for code, words in ((4, "at most 3 lists"), (1, "same list through the same cable"), (5, "pending")):
            with self.assertRaises(kr.CardsFailed) as e:
                run(["cards", "merge", "1", "19", "--confirm"], [bytes([code])])
            self.assertIn(words, str(e.exception))

    def test_delete_needs_confirm(self):
        with self.assertRaises(kr.FcRefused):
            run(["cards", "delete", "3"], [])
        r, l = run(["cards", "delete", "3", "--confirm"], [bytes([0])])
        self.assertEqual(l.sent, [(0x62, bytes([3, 3, 0, 1]))])
        self.assertEqual(kr.render("cards", r), "deleted card 3")

    def test_errors(self):
        with self.assertRaises(kr.CardsFailed) as e:
            run(["cards", "delete", "9", "--confirm"], [bytes([2])])
        self.assertIn("NotFound", str(e.exception))
        with self.assertRaises(kr.CardsFailed) as e:
            run(["cards", "delete", "9", "--confirm"], [bytes([5])])
        self.assertIn("protocol scan", str(e.exception))
        bad = bytearray(PAYLOAD)
        bad[29] = 99
        with self.assertRaises(kr.CardsFailed):
            run(["cards", "show", "3"], chunks(bytes(bad)))

    def test_a_v9_card_shows_the_setpoint_spread_on_its_range_lines(self):
        # v9 (the merged PPS-coverage work): format byte 33 = 9, a 214-byte payload, and a 16-byte spread block at
        # offset 198 - 4 ranges x 4 int8 mV setpoint errors, 0x80 = "no level there" (report_card.py V9_AT; the same
        # field the web decoder reads as r.err_mv in tools/web/k2proto.js). cards show prints the errors on the range
        # lines, not only "whole range".
        def v9(spread):
            rec = bytearray(PAYLOAD)
            rec[33] = 9
            rec.extend(b"\0" * (214 - len(rec)))
            rec[198:214] = bytes(spread)
            return bytes(rec)
        spread = [10, 20, 8, 244] + [5, 207, 0x80, 0x80] + [0x80] * 8   # range 0: +10/+20/+8/-12 mV; range 1: +5/-49 mV
        rec = v9(spread)
        self.assertEqual(len(rec), 214)
        r, _ = run(["cards", "show", "3"], chunks(rec) + NOTAG)
        self.assertEqual(r["card"]["ranges"][0]["err_mv"], [10, 20, 8, -12])   # decoded from the v9 block
        self.assertEqual(r["card"]["ranges"][1]["err_mv"], [5, -49])
        text = kr.render("cards", r)
        self.assertIn("- PPS 3.3-11V: ✓ whole range, err +10 / +20 / +8 / -12 mV", text)
        self.assertIn("- PPS 3.3-21V: ✗ at 15 V, reached 13 V, err +5 / -49 mV", text)
        with tempfile.TemporaryDirectory() as d:   # the export JSON carries the field as well
            out = os.path.join(d, "x.json")
            run(["cards", "export", "--out", out], [bytes([0, 1, 1, 3, 0])] + chunks(rec) + NOTAG)
            with open(out) as f:
                self.assertEqual(json.load(f)[0]["ranges"][0]["err_mv"], [10, 20, 8, -12])
        r, _ = run(["cards", "show", "3"], chunks() + NOTAG)   # a card without the v9 block says nothing
        self.assertNotIn("err_mv", r["card"]["ranges"][0])
        self.assertNotIn("err ", kr.render("cards", r))

    def test_v8_card_reads_and_shows_the_rebalanced_count(self):
        # Format v8 (b193e56): a 198-byte payload, the re-balance count at offset 196 (+ a spare), same
        # layout as tools/report_card.py (PAYLOAD 198, V8_AT 196).
        rec = bytearray(PAYLOAD)
        rec[33] = 8
        rec.extend(b"\0" * (196 - len(rec)))
        rec.extend(b"\x02\x00")                        # rebalanced = 2, spare
        rec = bytes(rec)
        self.assertEqual(len(rec), 198)
        r, l = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks(rec) + NOTAG)
        self.assertEqual(len(l.sent), 1 + 5 + 4)       # five 48-byte chunks carry the 198-byte v8 payload
        self.assertEqual(r["list"][0]["rebalanced"], 2)
        self.assertIn("rebalanced x2", kr.render("cards", r))            # the list line names the v8 field
        r, _ = run(["cards", "show", "3"], chunks(rec) + NOTAG)
        self.assertIn("source rebalanced x2", kr.render("cards", r))     # the card text names it too
        r, _ = run(["cards", "list"], [bytes([0, 1, 1, 3, 0])] + chunks() + NOTAG)
        self.assertNotIn("rebalanced", kr.render("cards", r))            # a card without the count says nothing

    def test_deep_reads_op7_chunks(self):   # 1.4: CARDS op 7, 48-byte chunks as op 5, cut at the block's own bit count
        blob = bytes([400 & 255, 400 >> 8]) + bytes(range(50))   # 400 bits = 50 bytes behind the count: two chunks
        link = Link([bytes([0, 0]) + blob[:48], bytes([0, 1]) + blob[48:]])
        self.assertEqual(kr._card_deep_raw(link, 8), blob)
        self.assertEqual(link.sent, [(0x62, bytes([7, 8, 0, 0])), (0x62, bytes([7, 8, 0, 1]))])
        r, _ = run(["cards", "deep", "8"], [bytes([2])])   # NotFound: the card has no Deep block
        self.assertIsNone(r["deep"])
        self.assertEqual(kr.render("cards", r), "card 8: no Deep block")

    def test_steps_render(self):
        self.assertEqual(kr.render("cards", {"cards": "steps", "no": 8, "steps": None}),
                         "card 8: no per-step results")
        text = kr.render("cards", {"cards": "steps", "no": 29, "steps": [
            {"group": 0, "alg": 1, "mv": 5000, "measured_mv": 5084, "ma": 3000, "verdict": 2},
            {"group": 10, "alg": 12, "mv": 9000, "measured_mv": 0, "ma": 0, "verdict": 4},
        ]})
        self.assertIn("card 29: 2 steps", text)
        self.assertIn("5000mV (meas 5084mV) 3000mA PASS", text)
        self.assertIn("9000mV (meas 0mV) 0mA SKIP", text)


if __name__ == "__main__":
    unittest.main()
