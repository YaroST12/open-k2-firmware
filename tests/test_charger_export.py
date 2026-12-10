# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/charger_export.py against a fake K2 answering CARDS / PD_SPEC from the fixture bytes: every part read through the real
decoders, the PD Spec run kept only for its own charger, the slug from the card's title."""
import datetime
import json
import os
import shutil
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


FP3 = int(report_card.decode(PAYLOAD)["fp"], 16)   # the sample payload's fingerprint


def tag(sid, w, fp=FP3):   # op 6 reply: status, class, n, pad, fp u32, sid u32, watts u16, n PDO words
    return bytes([0, 1, 1, 0]) + struct.pack("<IIHI", fp, sid, w, 0x0A01912C)


class K2:
    """Answers by op, as the firmware does: chunked get / steps / deep, list sidecars, the PD Spec blob in pieces."""

    def __init__(self, cards, spec=SPEC, deep=DEEP, saved=None, old=False):
        self.cards, self.spec, self.deep = cards, spec, deep
        self.saved, self.old = saved or {}, old   # saved: card no -> its saved run (op 4); old: a build before op 4 (BadArg)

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
            if p[0] == kr.PSC_SAVED:
                if self.old:
                    raise kr.RemoteError(3, cmd)
                blob, at = self.saved.get(p[1] | p[2] << 8, b""), p[3] | p[4] << 8
            else:
                blob, at = self.spec, p[1] | p[2] << 8
            part = blob[at:at + 40]
            return bytes([at & 255, at >> 8, len(blob) & 255, len(blob) >> 8, len(part)]) + part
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
        if op == 8:   # provenance of part p[3]: [err, rec30, name]; none = no record (an older save)
            rec = c.get("prov", {}).get(p[3])
            return bytes([0]) + rec if rec else bytes([2])
        if op == 9:   # the charger's identity record: [err, rec28]; none = an older save
            return bytes([0]) + c["ident"] if c.get("ident") else bytes([2])
        blob = {5: c.get("steps"), 7: self.deep if c.get("deep") else None}[op]
        return self.chunk(blob, p[3]) if blob else bytes([2])


def leveled(payload, level):   # a v10 payload (250 bytes, as the K2 saves) whose run level (byte 197) is 0 Medium, 1 Light, 2 Deep;
    b = bytearray(payload)        # no v9 spread (0x80 = none) and an empty v10 deep-sweep summary
    b[33] = 10
    b[162:166] = struct.pack("<I", 1)   # cable seq 1 (seq 0: card.js leaves the key out, report_card.py keeps it)
    return bytes(b[:196]) + bytes(196 - len(b)) + bytes([0, level]) + b"\x80" * 16 + bytes(36)


DEEP_RUN, LIGHT_RUN = 2, 1


def payload_no(no, fp, level=DEEP_RUN, pdos=None):
    b = bytearray(leveled(PAYLOAD, level))
    if pdos is not None:
        b[27] = pdos   # the Source_Capabilities count (0: the charger offered no USB PD)
    b[0:4] = struct.pack("<I", fp)   # report_card payload: the fingerprint, VID, PID, then the card number at 8
    b[8:10] = struct.pack("<H", no)
    return bytes(b)


FP9, FP11 = 0x0BADF009, 0x0BADF011   # card 9: another list of the same charger (sid 7); card 11: another charger
FP17 = 0x0BADF017   # card 17: a Deep run on a charger with no USB PD (QC / legacy only: no PDO list, a legacy fingerprint)
FP15 = 0x0BADF015   # card 15: a Light run that heard the EPR list in SPR mode only (listed; sid 10)
FP13 = 0xF9B73CB9   # card 13: the Baseus 140W (2026-12-08), a deep run that entered EPR: the whole EPR list (sid 9)
BASEUS_EPR = (176263468, 184620, 307500, 410100, 3369874020, 3382981220, 0, 0x0008C1F4, 0xD230968C)


def tag_words(sid, w, words, fp, cls=1, flags=0):   # op 6 reply with a given list (an EPR one: 1-7 SPR with the empty slot, then EPR); flags 1 = listed only
    return bytes([0, cls, len(words), flags]) + struct.pack("<IIH", fp, sid, w) + b"".join(struct.pack("<I", x) for x in words)


# CARDS op 8 records (report_card.decode_prov): build 1.4.2-3-abcd1234, the Xiaomi built-in spoof answered (test); a real EPR e-marker,
# dirty build (PD Spec section)
PROV_SPOOF = (bytes([1, 0x23, 1, 4, 2]) + (3).to_bytes(3, "little") + (0xABCD1234).to_bytes(4, "little") + struct.pack("<HHI", 0x2717, 0, 0x00082040)
              + bytes(4) + bytes([5, 20, 2, 3, 0, 0]) + b"Xiaomi 6A")
PROV_REAL = (bytes([1, 0x39, 1, 4, 2]) + (3).to_bytes(3, "little") + (0xABCD1234).to_bytes(4, "little") + struct.pack("<HHI", 0x2B01, 0x4051, 0x000A2640)
             + bytes(4) + bytes([5, 50, 4, 0, 0, 0]))


# CARDS op 9 records: an ACK (ID header: power brick, VID 0x2B01; XID 0x123; Product VDO PID 0x0020 bcd 0x0100) and a NAK
IDENT_ACK = bytes([1, 1, 3, 0]) + struct.pack("<III", 0x01802B01, 0x123, 0x00200100) + bytes(12)
IDENT_NAK = bytes([1, 2, 0, 0]) + bytes(24)


def k2(**kw):
    cards = {CARD_NO: {"payload": leveled(PAYLOAD, DEEP_RUN), "tag": tag(7, 65), "steps": bytes.fromhex(STEPS["blob_hex"]), "deep": True,
                       "prov": {0: PROV_SPOOF, 1: PROV_REAL}, "ident": IDENT_ACK},
             9: {"payload": payload_no(9, FP9), "tag": tag(7, 100, FP9), "ident": IDENT_NAK}, 11: {"payload": payload_no(11, FP11), "tag": tag(8, 30, FP11)},
             13: {"payload": payload_no(13, FP13), "tag": tag_words(9, 140, BASEUS_EPR, FP13)},
             15: {"payload": payload_no(15, FP15, LIGHT_RUN), "tag": tag_words(10, 140, BASEUS_EPR, FP15, cls=0, flags=1)},
             17: {"payload": payload_no(17, FP17, pdos=0)}}
    return K2(cards, **kw)


DAY = datetime.date(2026, 12, 7)


class Export(unittest.TestCase):
    def test_every_part_as_k2_remote_reads_it(self):
        link = k2()
        d, note = ce.export(link, CARD_NO, "yes", DAY)
        self.assertEqual(d["exported"], "2026-12-07")
        self.assertEqual(d["card"], kr._card_with_tag(link, CARD_NO))
        self.assertEqual(d["card"]["list"]["w"], 65)
        self.assertEqual(d["steps"], STEPS["steps"])
        self.assertEqual(d["deep"], report_card.decode_deep(DEEP, d["card"].get("ranges", ())))
        self.assertEqual(d["pdspec"], pdspec_blob.decode_blob(SPEC))
        self.assertIn("fingerprint", note)   # the gold blob names no charger: kept only because of yes
        # what each part was made with (the chargers page reads these paths)
        self.assertEqual(d["card"]["fw"], "1.4.2-3-abcd1234")
        self.assertEqual(d["card"]["cable_seen"]["kind"], "spoof")
        self.assertEqual(d["card"]["cable_seen"]["name"], "Xiaomi 6A")
        self.assertEqual(d["card"]["pd_spec"]["fw"], "1.4.2-3-abcd1234-dirty")
        self.assertEqual(d["card"]["pd_spec"]["cable_seen"]["kind"], "emarker")
        # the charger's own identity (CARDS op 9)
        self.assertEqual(d["card"]["identity"], {"outcome": "ack", "vdos": [0x01802B01, 0x123, 0x00200100], "vid": 0x2B01, "pid": 0x20,
                                                 "xid": 0x123, "bcd": 0x100, "ufp": None, "dfp": "power brick", "certified": True})
        self.assertEqual(report_card.ident_errors(d["card"]["identity"]), [])
        self.assertEqual(ce.export(link, 9, "no", DAY)[0]["card"]["identity"]["outcome"], "nak")
        self.assertIsNone(ce.export(link, 11, "no", DAY)[0]["card"]["identity"])   # an older save: none
        self.assertIsNone(kr._card_with_tag(link, 9)["fw"])   # a card saved before provenance

    def test_an_epr_list_reads_whole(self):
        link = k2()
        d, _ = ce.export(link, 13, "no", DAY)
        self.assertEqual(d["card"]["list"], {"cls": "5A", "n": 9, "fp": FP13, "sid": 9, "w": 140, "pdos": list(BASEUS_EPR)})
        self.assertEqual([(t["no"], t["n"]) for t in d["lists"]], [(13, 9)])
        link.cards[13]["tag"] = tag_words(9, 140, BASEUS_EPR + (0, 0, 0), FP13)   # 12 words: more than any PD list, refused
        self.assertIsNone(kr._card_tag(link, 13))

    def test_a_listed_epr_list_is_marked(self):   # a Light run heard the EPR list in SPR mode (byte 3 bit 0): "listed" only then
        link = k2()
        link.cards[13]["tag"] = tag_words(9, 140, BASEUS_EPR, FP13, cls=0, flags=1)
        d, _ = ce.export(link, 13, "no", DAY)
        self.assertEqual(d["card"]["list"], {"cls": "plain", "n": 9, "fp": FP13, "sid": 9, "w": 140, "pdos": list(BASEUS_EPR), "listed": True})
        self.assertTrue(d["lists"][0]["listed"])
        link.cards[13]["tag"] = tag_words(9, 140, BASEUS_EPR[:6], FP13, flags=1)   # an SPR list: no flag
        self.assertNotIn("listed", kr._card_tag(link, 13))

    def test_the_lists_of_the_same_charger(self):
        d, _ = ce.export(k2(), CARD_NO, "no", DAY)
        self.assertEqual([(t["no"], t["w"]) for t in d["lists"]], [(CARD_NO, 65), (9, 100)])
        self.assertIsNone(d["pdspec"])

    def test_a_list_with_no_charger_id_has_no_siblings(self):   # sid 0 (no stable id) names no charger
        link = k2()
        for no in [n for n in link.cards if link.cards[n].get("tag")]:
            link.cards[no]["tag"] = tag(0, link.cards[no]["tag"][12] | link.cards[no]["tag"][13] << 8, int.from_bytes(link.cards[no]["tag"][4:8], "little"))
        d, _ = ce.export(link, CARD_NO, "no", DAY)
        self.assertEqual([(t["no"], t["w"]) for t in d["lists"]], [(CARD_NO, 65)])
        self.assertEqual(d["card"]["list"]["sid"], 0)
        other, _ = ce.export(link, 11, "no", DAY)
        self.assertEqual(ce.charger_keys(d)[0], None)
        self.assertFalse(ce.charger_keys(d)[1] & ce.charger_keys(other)[1])

    def test_auto_leaves_out_another_chargers_run(self):
        d, note = ce.export(k2(), CARD_NO, "auto", DAY)
        self.assertIsNone(d["pdspec"])
        self.assertIn("names no charger", note)   # the gold blob predates the fingerprint tail

    def test_auto_keeps_this_lists_own_run(self):
        card = {"fp": f"{FP3:08X}"}
        self.assertTrue(ce.same_list(card, {"fp": FP3}))
        self.assertFalse(ce.same_list(card, {"fp": FP9}), "another list's run stays with that list")
        self.assertFalse(ce.same_list(card, {"fp": 0}))
        self.assertFalse(ce.same_list(card, {"fp": None}))

    def test_auto_takes_the_run_saved_with_the_card(self):   # RAM has none (a reboot) or another's: the card's own saved run (op 4)
        fh = bytes.fromhex(open(os.path.join(FIX, "pdspec", "psc3_fh22_140w.hex")).read().strip())
        fp = pdspec_blob.decode_blob(fh)["fp"]
        for ram in (b"", SPEC):
            link = k2(spec=ram)
            link.cards[21] = {"payload": payload_no(21, fp)}
            link.saved = {21: fh}
            d, note = ce.export(link, 21, "auto", DAY)
            self.assertEqual(d["pdspec"], pdspec_blob.decode_blob(fh))
            self.assertIsNone(note)
            self.assertEqual(d["pdspec"]["tally"]["pass"], 31)
        link.saved = {}
        self.assertIsNone(ce.export(link, 21, "auto", DAY)[0]["pdspec"])   # the card keeps none: RAM's (another's) stays out
        link.saved, link.old = {21: fh}, True   # a build before saved runs: op 4 is BadArg, read as none
        d, note = ce.export(link, 21, "auto", DAY)
        self.assertIsNone(d["pdspec"])
        self.assertIn("names no charger", note)

    def test_no_run_on_the_k2(self):
        d, note = ce.export(k2(spec=b""), CARD_NO, "auto", DAY)
        self.assertIsNone(d["pdspec"])
        self.assertEqual(note, "no PD Spec run on the K2")

    def test_busy_is_not_an_absent_run(self):   # a PD timing run holds the store: the saved-run read fails, never "no run"
        class Busy:
            def call(self, cmd, payload=b""):
                raise kr.RemoteError(kr.STATUS_BUSY, cmd)
        with self.assertRaises(kr.RemoteError):
            ce.read_pdspec(Busy(), CARD_NO)

    def test_a_card_without_steps_or_deep(self):
        link = K2({5: {"payload": payload_no(5, 0x55)}})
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
            d, _ = ce.merge(ce.export(k2(), CARD_NO, "no", DAY)[0], os.path.join(td, "x"))
            path = ce.write(d, "desk-65w", td)
            self.assertEqual(path, os.path.join(td, "desk-65w", "charger.json"))
            self.assertEqual(json.load(open(path)), json.loads(json.dumps(d)))
            self.assertEqual(d["format"], 2)


class Merge(unittest.TestCase):
    """One charger file per charger: an export replaces its own list's entry, adds another list's, never touches another charger."""

    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.td.name, "desk-65w", "charger.json")

    def tearDown(self):
        self.td.cleanup()

    def put(self, no, pdspec="no", spec=SPEC, force=False):
        e, _ = ce.export(k2(spec=spec), no, pdspec, DAY)
        d, note = ce.merge(e, self.path, force)
        ce.write(d, "desk-65w", self.td.name)
        return d, note

    def test_lists_of_one_charger_stack(self):
        self.put(CARD_NO)
        d, _ = self.put(9)
        self.assertEqual([e["card"]["no"] for e in d["lists"]], [CARD_NO, 9])
        d, _ = self.put(CARD_NO)   # a refresh replaces its own entry in place
        self.assertEqual([e["card"]["no"] for e in d["lists"]], [CARD_NO, 9])

    def test_never_another_charger(self):
        self.put(CARD_NO)
        with self.assertRaises(ce.Refused):
            self.put(11)
        d, _ = self.put(11, force=True)   # force starts the file over
        self.assertEqual([e["card"]["no"] for e in d["lists"]], [11])

    def test_refresh_keeps_the_stored_pdspec_run(self):
        d, _ = self.put(CARD_NO)
        d["lists"][0]["pdspec"] = dict(pdspec_blob.decode_blob(SPEC), fp=FP3)   # a run of this list, from a build with the fp tail
        ce.write(d, "desk-65w", self.td.name)
        d, note = self.put(CARD_NO, "auto", b"")
        self.assertEqual(note, "kept the PD Spec run already in the file")
        self.assertEqual(d["lists"][0]["pdspec"]["fp"], FP3)
        d, note = self.put(CARD_NO, "no")
        self.assertEqual(note, "kept the PD Spec run already in the file")


class Index(unittest.TestCase):
    """tools/charger_index.py (make site): copies each charger.json, lists the slugs, refuses what the page could not draw."""

    def test_stage(self):
        with tempfile.TemporaryDirectory() as td:
            data, out = os.path.join(td, "data"), os.path.join(td, "out")
            d, _ = ce.merge(ce.export(k2(), CARD_NO, "no", DAY)[0], os.path.join(td, "x"))
            ce.write(d, "desk-65w", data)
            ce.write(d, "bench-100w", data)
            os.makedirs(os.path.join(data, "notes"))   # a folder without a charger.json is not a charger
            self.assertEqual(charger_index.stage(data, out), ["bench-100w", "desk-65w"])
            self.assertEqual(json.load(open(os.path.join(out, "index.json"))), {"chargers": ["bench-100w", "desk-65w"]})
            self.assertEqual(json.load(open(os.path.join(out, "desk-65w", "charger.json")))["lists"][0]["card"]["no"], CARD_NO)

    def test_no_chargers_yet(self):
        with tempfile.TemporaryDirectory() as td:
            self.assertEqual(charger_index.stage(os.path.join(td, "none"), os.path.join(td, "out")), [])
            self.assertEqual(json.load(open(os.path.join(td, "out", "index.json"))), {"chargers": []})

    def test_refuses_what_the_database_does_not_take(self):   # user 2026-12-08: PD chargers, Deep runs only; the build names the list
        good, _ = ce.export(k2(), CARD_NO, "no", DAY)
        for card, want in (({"level": "light"}, f"lists[1].card.level: card {CARD_NO} is a light run: the charger database takes Deep runs only"),
                           ({"pdos": 0}, f"lists[1].card.pdos: card {CARD_NO} has no USB PD: the charger database takes PD chargers only for now")):
            with tempfile.TemporaryDirectory() as td:
                bad = dict(good, card=dict(good["card"], fp="0BADF00D", **card))
                ce.write({"format": 2, "lists": [good, bad]}, "x-charger", os.path.join(td, "data"))
                with self.assertRaises(SystemExit) as cm:
                    charger_index.stage(os.path.join(td, "data"), os.path.join(td, "out"))
                self.assertIn("x-charger/charger.json: " + want, str(cm.exception))
                self.assertFalse(os.path.exists(os.path.join(td, "out", "x-charger")), "nothing staged")

    def test_an_imported_list_stages_whole_only(self):   # tools/charger_import.py: committed by hand, its provenance whole
        good, _ = ce.export(k2(), CARD_NO, "no", DAY)
        ok = {"from": "K2 backup", "fw": "1.0.2-128-14b7b3c7", "date": "2026-11-16", "note": "rebuilt from logs"}
        for imp, want in ((ok, None), (dict(ok, date="16.11.2026"), "lists[1].imported.date: not a YYYY-MM-DD date"),
                          (dict(ok, x=1), 'lists[1].imported: unknown key "x"')):
            with tempfile.TemporaryDirectory() as td:
                ce.write({"format": 2, "lists": [good, dict(good, card=dict(good["card"], fp="0BADF00D"), imported=imp)]}, "x-charger",
                         os.path.join(td, "data"))
                if want is None:
                    self.assertEqual(charger_index.stage(os.path.join(td, "data"), os.path.join(td, "out")), ["x-charger"])
                    continue
                with self.assertRaises(SystemExit) as cm:
                    charger_index.stage(os.path.join(td, "data"), os.path.join(td, "out"))
                self.assertIn(want, str(cm.exception))
        self.assertEqual(ce.imported_shape(ok, "x"), [])
        import charger_rules
        self.assertEqual(charger_rules.imported_errors({"lists": [good, dict(good, imported=ok)]}), [f"lists[1].imported: {charger_rules.HAND_ONLY}"])

    def test_refusals(self):
        for name, body in (("Bad Name", '{"lists": [{"card": {}}]}'), ("broken", "{"), ("nocard", '{"lists": [{"pdspec": null}]}'), ("empty", '{"lists": []}')):
            with tempfile.TemporaryDirectory() as td:
                os.makedirs(os.path.join(td, "data", name))
                with open(os.path.join(td, "data", name, "charger.json"), "w") as f:
                    f.write(body)
                with self.assertRaises(SystemExit, msg=name):
                    charger_index.stage(os.path.join(td, "data"), os.path.join(td, "out"))


class Facts(unittest.TestCase):
    """What the K2 cannot know, from the flags (the issue form's fields): written as tools/web/chargerfile.js reads them."""

    PNG = os.path.join(FIX, "chargers", "baseus-140w", "label.png")

    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.out = self.td.name

    def tearDown(self):
        self.td.cleanup()

    def run_main(self, *args, no=CARD_NO, link=None):
        import contextlib
        import io
        from unittest import mock
        err = io.StringIO()
        with mock.patch.object(ce.kr, "open_transport", lambda p: None), mock.patch.object(ce.kr, "RemoteLink", lambda t, s: link or k2()), \
             mock.patch.object(ce.k2_lock, "hold", contextlib.nullcontext), mock.patch("sys.stderr", err), mock.patch("sys.stdout", io.StringIO()):
            rc = ce.main([str(no), "--pdspec", "no", "--out-dir", self.out, *args])
        return rc, err.getvalue()

    def load(self, slug):
        with open(os.path.join(self.out, slug, "charger.json")) as f:
            return json.load(f)

    def test_flags_name_a_new_charger_and_fill_its_fields(self):
        rc, err = self.run_main("--brand", "Baseus", "--model", "EnerFill FH22 2C1A 140W", "--model-no", "E01255", "--link", "https://example.com/fh22", "--ports", "2c1a",
                                "--port", "C1", "--other-ports", "A1 phone", "--cable-used", "Anker 240W", "--notes", "two\nlines", "--photo", self.PNG)
        self.assertEqual(rc, 0, err)
        d = self.load("baseus-enerfill-fh22-2c1a-140w")
        self.assertEqual(d["meta"], {"brand": "Baseus", "model": "EnerFill FH22 2C1A 140W", "model_no": "E01255", "link": "https://example.com/fh22", "ports": "2C1A", "photo": "label.png"})
        self.assertEqual(d["lists"][0]["meta"], {"port": "C1", "cable_used": "Anker 240W", "notes": "two\nlines", "other_ports": True, "other_ports_what": "A1 phone"})
        self.assertTrue(os.path.isfile(os.path.join(self.out, "baseus-enerfill-fh22-2c1a-140w", "label.png")))
        self.assertEqual(ce.meta_errors(d), [])

    def test_the_name_picks_the_folder_and_a_refresh_keeps_its_facts(self):
        # user 2026-12-08: brand + model decide the folder, never the PDO list
        rc, err = self.run_main()   # no name: refused, as the form
        self.assertEqual(rc, 1)
        self.assertIn("brand and model are needed", err)
        self.assertFalse(os.path.isdir(self.out) and os.listdir(self.out))
        rc, err = self.run_main("--brand", "B", "--model", "M", "--ports", "1", "--port", "C2")
        self.assertEqual(rc, 0, err)
        self.assertIn("folder: b-m (this brand + model's folder)", err)
        self.assertEqual(sorted(os.listdir(self.out)), ["b-m"])
        self.assertEqual(self.run_main("--brand", "B", "--model", "M")[0], 0)   # the same name: the same folder, its list replaced
        d = self.load("b-m")
        self.assertEqual(len(d["lists"]), 1)
        self.assertEqual(d["meta"], {"brand": "B", "model": "M", "ports": "1"}, "a refresh keeps the charger's facts")
        self.assertEqual(d["lists"][0]["meta"], {"port": "C2"}, "a refresh keeps the list's facts")
        self.assertEqual(self.run_main("--brand", "B", "--model", "M2")[0], 1, "a new name needs --ports")
        self.assertEqual(self.run_main("--brand", "B", "--model", "M2", "--ports", "1")[0], 0)   # another name, the same PDOs and identity
        self.assertEqual(sorted(os.listdir(self.out)), ["b-m", "b-m2"])
        self.assertEqual(self.load("b-m")["meta"], {"brand": "B", "model": "M", "ports": "1"}, "the other folder stays as it was")

    def test_the_same_list_on_another_port_is_another_list(self):
        # user 2026-12-08 (Q1 b): the list key gains the setup; a refresh without list flags keeps the list's setup
        self.assertEqual(self.run_main("--brand", "B", "--model", "M", "--ports", "2C", "--port", "C1")[0], 0)
        self.assertEqual(self.run_main("--brand", "B", "--model", "M", "--port", "C2")[0], 0)
        self.assertEqual([e["meta"] for e in self.load("b-m")["lists"]], [{"port": "C1"}, {"port": "C2"}])
        self.assertEqual(self.run_main("--brand", "B", "--model", "M", "--cable-used", "X")[0], 0)   # the first C1 list, cable added
        self.assertEqual([e["meta"] for e in self.load("b-m")["lists"]], [{"port": "C1"}, {"port": "C2"}, {"port": "C1", "cable_used": "X"}])
        self.assertEqual(self.run_main("--brand", "B", "--model", "M")[0], 0)   # no flags: the first match's setup, replaced in place
        self.assertEqual(len(self.load("b-m")["lists"]), 3)

    def test_the_same_brand_and_model_number_is_its_published_folder(self):
        # issue #5: another name with a published brand + model number goes into that folder under the published name
        self.assertEqual(self.run_main("--brand", "Baseus", "--model", "FH22", "--model-no", "E01255", "--ports", "2C1A")[0], 0)
        rc, err = self.run_main("--brand", "baseus", "--model", "EnerFill 140W", "--model-no", " e01255 ", "--ports", "2C1A", "--notes", "on C2")
        self.assertEqual(rc, 0, err)
        self.assertIn("folder: baseus-fh22 (this brand + model number's folder: published as Baseus FH22; given as baseus EnerFill 140W)", err)
        self.assertEqual(sorted(os.listdir(self.out)), ["baseus-fh22"])
        self.assertEqual(self.load("baseus-fh22")["meta"], {"brand": "Baseus", "model": "FH22", "model_no": "E01255", "ports": "2C1A"})
        rc, err = self.run_main("--brand", "Anker", "--model", "X", "--model-no", "E01255", "--ports", "1C")
        self.assertEqual(rc, 1)
        self.assertIn("not written: model number E01255 is published under another brand (baseus-fh22: Baseus): check it, or edit by hand", err)

    def test_a_published_list_without_identity_is_replaced_by_its_identity(self):
        # the published files carry no identity: the first re-export with one replaces the list of the same fingerprint
        self.assertEqual(self.run_main("--brand", "B", "--model", "M", "--ports", "3")[0], 0)
        d = self.load("b-m")
        del d["lists"][0]["card"]["identity"]
        ce.write(d, "b-m", self.out)
        self.assertEqual(self.run_main("--brand", "B", "--model", "M")[0], 0)
        d = self.load("b-m")
        self.assertEqual(len(d["lists"]), 1)
        self.assertEqual(d["lists"][0]["card"]["identity"]["outcome"], "ack")
        # another identity behind the same PDOs is another list
        d["lists"][0]["card"]["identity"] = dict(d["lists"][0]["card"]["identity"], vdos=[0x01800001, 0, 0x00010000], vid=1, pid=1, xid=0,
                                                  bcd=0, certified=False)
        ce.write(d, "b-m", self.out)
        rc, err = self.run_main("--brand", "B", "--model", "M")   # a second list with the same (empty) setup: refused
        self.assertEqual(rc, 1)
        self.assertIn("list 1 (card 3, ", err)
        self.assertIn("have the same test setup: give one a different Port tested", err)
        self.assertEqual(self.run_main("--brand", "B", "--model", "M", "--port", "C2")[0], 0)
        self.assertEqual(len(self.load("b-m")["lists"]), 2)

    def test_bad_flags_write_nothing(self):
        for args, msg in ((["--brand", "B", "--model", "M", "--ports", "3", "--link", "http://x.com"], "not an https link"),
                          (["--brand", "B", "--model", "M", "--ports", "2A1C"], "ports: not a count"),
                          (["--brand", "B", "--model", "M"], "ports: needed"),
                          (["--brand", "B" * 41, "--model", "M"], "not a text of 1 to 40"),
                          (["--model", "M"], "brand and model are needed"),
                          (["--brand", "B", "--model", "M", "--notes", "a\x07"], "control characters"),
                          (["--other-ports", "yes"], "say which ports"),
                          (["--photo", __file__], "not a PNG, JPEG or WebP"),
                          (["--photo", self.PNG], "brand and model are needed"),
                          (["--brand", "B", "--model", "M", "--ports", "3", "--other-ports", "no"], None)):
            rc, err = self.run_main(*args)
            if msg is None:
                self.assertEqual(rc, 0, err)
                continue
            self.assertNotEqual(rc, 0, args)
            self.assertIn(msg, err, args)
            self.assertFalse(any(f.startswith("label.") for _, _, fs in os.walk(self.out) for f in fs), args)
        with open(self.PNG, "rb") as f:
            big = os.path.join(self.out, "big.png")
            with open(big, "wb") as g:
                g.write(f.read() + b"\0" * ce.PHOTO_MAX)
        rc, err = self.run_main("--photo", big)
        self.assertIn("larger than 2 MB", err)

    def test_no_k2_writes_only_the_flags(self):
        self.assertEqual(self.run_main("--brand", "A", "--model", "Z", "--ports", "1")[0], 0)
        slug = os.listdir(self.out)[0]
        before = self.load(slug)
        rc = ce.main([str(CARD_NO), "--no-k2", "--slug", slug, "--out-dir", self.out, "--brand", "B", "--model", "M", "--port", "Single port"])
        self.assertEqual(rc, 0)
        d = self.load(slug)
        self.assertEqual(d["lists"][0]["meta"], {"port": "Single port"})
        self.assertEqual({k: v for k, v in d["lists"][0].items() if k != "meta"}, before["lists"][0], "nothing else changes")
        self.assertEqual(ce.main(["99", "--no-k2", "--slug", slug, "--out-dir", self.out, "--port", "C1"]), 1, "no list of card 99")
        self.assertEqual(ce.main([str(CARD_NO), "--no-k2", "--out-dir", self.out, "--port", "C1"]), 2, "needs --slug")

    def test_only_deep_runs_are_written(self):   # user 2026-12-08: the charger database takes Deep runs only
        named = ("--brand", "B", "--model", "M", "--ports", "1")
        rc, err = self.run_main(*named, no=15)
        self.assertEqual(rc, 1)
        self.assertIn("card 15 is a light run: the charger database takes Deep runs only (run a Deep test", err)
        self.assertIn("latest run", err)
        link = k2()
        link.cards[CARD_NO]["payload"] = leveled(PAYLOAD, 0)
        rc, err = self.run_main(*named, link=link)
        self.assertEqual(rc, 1)
        self.assertIn(f"card {CARD_NO} is a medium run: the charger database takes Deep runs only", err)
        self.assertFalse(os.path.isdir(self.out) and os.listdir(self.out), "nothing written")
        rc, err = self.run_main(*named, no=17)   # user 2026-12-08: PD chargers only for now
        self.assertEqual(rc, 1)
        self.assertIn("card 17 has no USB PD: the charger database takes PD chargers only for now", err)
        self.assertFalse(os.path.isdir(self.out) and os.listdir(self.out), "nothing written")
        self.assertEqual(self.run_main(*named)[0], 0, "a Deep run is written")
        slug = os.listdir(self.out)[0]
        p = os.path.join(self.out, slug, "charger.json")
        d = self.load(slug)
        d["lists"][0]["card"]["level"] = "light"   # a non-Deep list in a file: --no-k2 refuses to touch it
        with open(p, "w") as f:
            json.dump(d, f)
        self.assertEqual(ce.main([str(CARD_NO), "--no-k2", "--slug", slug, "--out-dir", self.out, "--port", "C1"]), 1)

    def test_level_errors(self):
        e = lambda lvl: {"card": dict({"no": 7}, **({"level": lvl} if lvl else {}))}
        e = lambda lvl, pdos=5: {"card": dict({"no": 7, "pdos": pdos}, **({"level": lvl} if lvl else {}))}
        self.assertEqual(ce.publish_errors({"lists": [e("deep")]}), [])
        self.assertEqual(ce.publish_errors({"lists": [e("Deep")]}), [], "the dashboard's spelling")
        self.assertEqual(ce.publish_errors({"lists": [e("deep"), e(None), e("old")]}),
                         ["lists[1].card.level: card 7 is a medium run: " + ce.DEEP_ONLY, "lists[2].card.level: card 7 is an old run: " + ce.DEEP_ONLY])
        no_pd = "card 7 has no USB PD: the charger database takes PD chargers only for now"
        self.assertEqual(ce.publish_errors({"lists": [e("deep", 0), e("light", 0), {"card": {"no": 7, "level": "deep"}}]}),
                         ["lists[0].card.pdos: " + no_pd, "lists[1].card.pdos: " + no_pd, "lists[2].card.pdos: " + no_pd], "no PD first, whatever the level")

    def test_the_label_photo_is_staged(self):
        self.run_main("--brand", "B", "--model", "M", "--ports", "3", "--photo", self.PNG)
        out = os.path.join(self.out, "site")
        self.assertEqual(charger_index.stage(self.out, out), ["b-m"])
        self.assertTrue(os.path.isfile(os.path.join(out, "b-m", "label.png")))
        os.remove(os.path.join(self.out, "b-m", "label.png"))
        with self.assertRaises(SystemExit):
            charger_index.stage(self.out, out)


class Golden(unittest.TestCase):
    """The node port (tools/web/chargerfile.js) is pinned to tests/fixtures/charger_export_golden.json; this keeps the fixture what
    this tool makes, so the two cannot drift. A deliberate change: python3 tests/charger_golden.py, then fix the JS until
    tests/test_chargerfile.mjs passes."""

    @unittest.skipUnless(shutil.which("g++"), "needs a host g++ (the v3 PD Spec blob)")
    def test_fixture_is_this_tools_output(self):
        import charger_golden
        with open(charger_golden.FIXTURE) as f:
            want = json.load(f)
        self.assertEqual(json.loads(json.dumps(charger_golden.golden(), sort_keys=True)), want,
                         "charger_export.py and tests/fixtures/charger_export_golden.json differ: see tests/charger_golden.py")


if __name__ == "__main__":
    unittest.main()
