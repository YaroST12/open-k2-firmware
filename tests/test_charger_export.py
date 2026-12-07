# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/charger_export.py against a fake K2 answering CARDS / PD_SPEC from the fixture bytes: every part read through the real
decoders, the PD Spec run kept only for its own charger, the slug from the card's title."""
import datetime
import json
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import charger_export as ce  # noqa: E402
import charger_index  # noqa: E402
import k2_remote as kr  # noqa: E402
import pdspec_blob  # noqa: E402
import report_card  # noqa: E402

FIX = os.path.join(os.path.dirname(__file__), "fixtures")
PAYLOAD = bytes.fromhex(open(os.path.join(FIX, "report_card_sample.hex")).read().strip())
STEPS = json.load(open(os.path.join(FIX, "card_steps_golden.json")))["cases"][0]
DEEP = bytes.fromhex(open(os.path.join(FIX, "deep_form31.hex")).read().strip())
SPEC = bytes.fromhex(open(os.path.join(FIX, "pdspec", "psc2_gold.hex")).read().strip())
CARD_NO = 3   # the sample payload's own number


def tag(sid, w):   # op 6 reply: status, class, n, pad, fp u32, sid u32, watts u16, n PDO words
    return bytes([0, 1, 1, 0]) + struct.pack("<IIHI", 0x123453BE, sid, w, 0x0A01912C)


class K2:
    """Answers by op, as the firmware does: chunked get / steps / deep, list sidecars, the PD Spec blob in pieces."""

    def __init__(self, cards, spec=SPEC, deep=DEEP):
        self.cards, self.spec, self.deep = cards, spec, deep

    def call(self, cmd, p=b""):
        class R:
            pass
        r = R()
        r.payload = self.answer(cmd, bytes(p))
        return r

    @staticmethod
    def chunk(blob, k):
        return bytes([0, k]) + blob[48 * k:48 * (k + 1)]

    def answer(self, cmd, p):
        if cmd == kr.CMD_PD_SPEC:
            at = p[1] | p[2] << 8
            part = self.spec[at:at + 40]
            return bytes([0, 0, len(self.spec) & 255, len(self.spec) >> 8, len(part)]) + part
        op, no = p[0], (p[1] | p[2] << 8) if len(p) > 2 else 0
        if op == 0:
            nos = sorted(self.cards)
            return bytes([0, len(nos), len(nos)]) + b"".join(struct.pack("<H", n) for n in nos)
        if no not in self.cards:
            return bytes([2])
        c = self.cards[no]
        if op == 1:
            return self.chunk(c["payload"], p[3])
        if op == 6:
            return c["tag"] if c.get("tag") else bytes([2])
        blob = {5: c.get("steps"), 7: self.deep if c.get("deep") else None}[op]
        return self.chunk(blob, p[3]) if blob else bytes([2])


def payload_no(no):
    b = bytearray(PAYLOAD)
    b[0:2] = struct.pack("<H", no)   # report_card payload: the card number first
    return bytes(b)


def k2(**kw):
    cards = {CARD_NO: {"payload": PAYLOAD, "tag": tag(7, 65), "steps": bytes.fromhex(STEPS["blob_hex"]), "deep": True},
             9: {"payload": payload_no(9), "tag": tag(7, 100)}, 11: {"payload": payload_no(11), "tag": tag(8, 30)}}
    return K2(cards, **kw)


DAY = datetime.date(2026, 12, 7)


class Export(unittest.TestCase):
    def test_every_part_as_k2_remote_reads_it(self):
        link = k2()
        d, note = ce.export(link, CARD_NO, "yes", DAY)
        self.assertEqual(d["format"], 1)
        self.assertEqual(d["exported"], "2026-12-07")
        self.assertEqual(d["card"], kr._card_with_tag(link, CARD_NO))
        self.assertEqual(d["card"]["list"]["w"], 65)
        self.assertEqual(d["steps"], STEPS["steps"])
        self.assertEqual(d["deep"], report_card.decode_deep(DEEP, d["card"].get("ranges", ())))
        self.assertEqual(d["pdspec"], pdspec_blob.decode_blob(SPEC))
        self.assertIn("fingerprint", note)   # the gold blob names no charger: kept only because of yes

    def test_the_lists_of_the_same_charger(self):
        d, _ = ce.export(k2(), CARD_NO, "no", DAY)
        self.assertEqual([(t["no"], t["w"]) for t in d["lists"]], [(CARD_NO, 65), (9, 100)])
        self.assertIsNone(d["pdspec"])

    def test_auto_leaves_out_another_chargers_run(self):
        d, note = ce.export(k2(), CARD_NO, "auto", DAY)
        self.assertIsNone(d["pdspec"])
        self.assertIn("names no charger", note)   # the gold blob predates the fingerprint tail

    def test_auto_keeps_the_chargers_own_run(self):
        card = {"fp": "123453BE"}
        self.assertTrue(ce.same_charger(card, {"fp": 0x123453BE}))
        self.assertFalse(ce.same_charger(card, {"fp": 0x123453BF}))
        self.assertTrue(ce.same_charger(card, {"fp": 0x123453BF}, [{"fp": 0x123453BF}]), "a sibling list's run")
        self.assertFalse(ce.same_charger(card, {"fp": 0}))
        self.assertFalse(ce.same_charger(card, {"fp": None}))

    def test_no_run_on_the_k2(self):
        d, note = ce.export(k2(spec=b""), CARD_NO, "auto", DAY)
        self.assertIsNone(d["pdspec"])
        self.assertEqual(note, "no PD Spec run on the K2")

    def test_a_card_without_steps_or_deep(self):
        link = K2({5: {"payload": payload_no(5)}})
        d, _ = ce.export(link, 5, "no", DAY)
        self.assertIsNone(d["steps"])
        self.assertIsNone(d["deep"])
        self.assertEqual(d["lists"], [])

    def test_slug(self):
        self.assertEqual(ce.slug_of({"name": "Desk 65W", "no": 3}), "desk-65w")
        self.assertEqual(ce.slug_of({"vid": 0x2717, "brand": "Xiaomi", "pdp_w": 140, "no": 4}), "xiaomi-140w")
        self.assertEqual(ce.slug_of({"no": 4}), "charger")
        with self.assertRaises(Exception):
            ce.slug_arg("../x")
        self.assertEqual(ce.slug_arg("baseus-140w"), "baseus-140w")

    def test_write(self):
        with tempfile.TemporaryDirectory() as td:
            d, _ = ce.export(k2(), CARD_NO, "no", DAY)
            path = ce.write(d, "desk-65w", td)
            self.assertEqual(path, os.path.join(td, "desk-65w", "card.json"))
            self.assertEqual(json.load(open(path)), json.loads(json.dumps(d)))


    def test_refresh_never_replaces_another_charger(self):
        with tempfile.TemporaryDirectory() as td:
            d, _ = ce.export(k2(), CARD_NO, "yes", DAY)
            path = ce.write(d, "desk-65w", td)
            other = json.loads(json.dumps(d))
            other["card"]["fp"], other["lists"] = "DEADBEEF", []
            with self.assertRaises(ce.Refused):
                ce.merge_old(other, path)
            self.assertIsNone(ce.merge_old(other, path, force=True))

    def test_refresh_keeps_the_stored_pdspec_run(self):
        with tempfile.TemporaryDirectory() as td:
            d, _ = ce.export(k2(), CARD_NO, "yes", DAY)
            d["pdspec"]["fp"] = 0x123453BE
            path = ce.write(d, "desk-65w", td)
            new, _ = ce.export(k2(spec=b""), CARD_NO, "auto", DAY)
            self.assertEqual(ce.merge_old(new, path), "kept the PD Spec run already in the file")
            self.assertEqual(new["pdspec"]["fp"], 0x123453BE)
            new2, _ = ce.export(k2(), CARD_NO, "yes", DAY)   # a new run of its own replaces it
            self.assertIsNone(ce.merge_old(new2, path))


class Index(unittest.TestCase):
    """tools/charger_index.py (make site): copies each card.json, lists the slugs, refuses what the page could not draw."""

    def test_stage(self):
        with tempfile.TemporaryDirectory() as td:
            data, out = os.path.join(td, "data"), os.path.join(td, "out")
            d, _ = ce.export(k2(), CARD_NO, "no", DAY)
            ce.write(d, "desk-65w", data)
            ce.write(d, "bench-100w", data)
            os.makedirs(os.path.join(data, "notes"))   # a folder without a card.json is not a charger
            self.assertEqual(charger_index.stage(data, out), ["bench-100w", "desk-65w"])
            self.assertEqual(json.load(open(os.path.join(out, "index.json"))), {"chargers": ["bench-100w", "desk-65w"]})
            self.assertEqual(json.load(open(os.path.join(out, "desk-65w", "card.json")))["card"]["no"], CARD_NO)

    def test_no_chargers_yet(self):
        with tempfile.TemporaryDirectory() as td:
            self.assertEqual(charger_index.stage(os.path.join(td, "none"), os.path.join(td, "out")), [])
            self.assertEqual(json.load(open(os.path.join(td, "out", "index.json"))), {"chargers": []})

    def test_refusals(self):
        for name, body in (("Bad Name", '{"card": {}}'), ("broken", "{"), ("nocard", '{"pdspec": null}')):
            with tempfile.TemporaryDirectory() as td:
                os.makedirs(os.path.join(td, "data", name))
                with open(os.path.join(td, "data", name, "card.json"), "w") as f:
                    f.write(body)
                with self.assertRaises(SystemExit, msg=name):
                    charger_index.stage(os.path.join(td, "data"), os.path.join(td, "out"))


if __name__ == "__main__":
    unittest.main()
