# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
import json
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import k2_remote as kr  # noqa: E402


FIXTURES = os.path.join(os.path.dirname(__file__), "fixtures")


def golden_record():
    with open(os.path.join(FIXTURES, "cable_full_record.hex")) as f:
        return bytes.fromhex("".join(f.read().split()))


def record_replies(rec, chunk=55):
    """The RECORD op's replies: [err, total, bytes from off], a chunk at a time."""
    return [bytes([0]) + len(rec).to_bytes(2, "little") + rec[i:i + chunk] for i in range(0, len(rec), chunk)]


def golden_json(name):
    with open(os.path.join(FIXTURES, name)) as f:
        return json.load(f)


def get_rsp(seq, name, vid, pid):
    return (bytes([0]) + seq.to_bytes(2, "little") + name.encode().ljust(24, b"\0")
            + vid.to_bytes(2, "little") + pid.to_bytes(2, "little"))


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


def run(argv, replies):
    link = Link(replies)
    a = kr.build_parser().parse_args(argv)
    return kr.COMMANDS[a.command](link, a), link


class EmLib(unittest.TestCase):
    def test_list(self):
        r, l = run(["emarker", "list"], [bytes([0, 2, 2, 5, 0, 9, 0]),
                                         get_rsp(5, "Apple-USB2-60W", 0x5AC, 0x1234),
                                         get_rsp(9, "x", 1, 2)])
        self.assertEqual([c["seq"] for c in r["cables"]], [5, 9])
        self.assertEqual(l.sent[0], (kr.CMD_EM_LIB, bytes([0, 0])))
        self.assertIn("Apple-USB2-60W", kr.render("emarker", r))
        self.assertEqual(kr.render("emarker", {"emlib": "list", "cables": []}), "no saved cables")

    def test_save_and_errors(self):
        r, _ = run(["emarker", "save"], [bytes([0, 3, 0, 0]), get_rsp(3, "n", 1, 2)])
        self.assertIn("saved as n", kr.render("emarker", r))
        with self.assertRaises(kr.EmLibFailed):
            run(["emarker", "save"], [bytes([1, 0, 0, 0])])

    def test_save_without_a_cable_is_a_clean_refusal(self):
        # 2026-11-15 UGREEN QA: `emarker save` with no cable read ended in a Python traceback (EmLibFailed: emarker save: Invalid)
        import contextlib
        import io
        link = Link([bytes([2])])

        class T:
            def close(self):
                pass
        saved = kr.open_transport, kr.RemoteLink
        kr.open_transport, kr.RemoteLink = (lambda path: T()), (lambda transport, timeout: link)
        try:
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                code = kr._main(kr.build_parser().parse_args(["emarker", "save"]))
        finally:
            kr.open_transport, kr.RemoteLink = saved
        self.assertNotEqual(code, 0)
        self.assertIn("no cable read to save", err.getvalue())
        self.assertNotIn("Traceback", err.getvalue())

    def test_export_reads_the_record_in_chunks(self):
        rec = golden_record()
        r, l = run(["emarker", "export", "1"], record_replies(rec))
        self.assertEqual(r["document"], golden_json("cable_full.json"))
        self.assertEqual([p for _, p in l.sent], [bytes([8, 1, 0]) + off.to_bytes(2, "little") for off in range(0, len(rec), 55)])
        self.assertEqual(json.loads(kr.render("emarker", r)), golden_json("cable_full.json"))

    def test_export_of_a_cable_without_a_full_read(self):
        # the same record emjson renders: seq 3, renamed once, 98 bytes
        h = golden_record()
        emrec = bytearray(h[32:98])
        emrec[:20] = b"Apple-USB4G3-240W".ljust(20, b"\0")
        emrec[65] = (sum(emrec[:65]) + 0xA5) & 0xFF
        rec = b"K2E1" + (3).to_bytes(2, "little") + (2).to_bytes(2, "little") + b"Desk USB4".ljust(24, b"\0") + bytes(emrec)
        r, _ = run(["emarker", "export", "3"], record_replies(rec))
        self.assertEqual(r["document"], golden_json("cable_record.json"))

    def test_export_of_a_missing_cable_and_of_an_older_firmware(self):
        with self.assertRaises(kr.EmLibFailed) as c:
            run(["emarker", "export", "9"], [bytes([3])])
        self.assertIn("no such cable", str(c.exception))

        class Old(Link):
            def call(self, cmd, payload=b""):
                raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
        with self.assertRaises(kr.EmLibFailed) as c:
            kr.cmd_emlib(Old([]), kr.build_parser().parse_args(["emarker", "export", "1"]))
        self.assertIn("update the firmware", str(c.exception))

    def test_auto_name_follows_the_firmware(self):
        def name(vid, cab):
            vdos = [0xFF00A041, 0x18000000 | vid, 0, 0, cab]
            return kr._cable_auto_name(vdos, kr._cable_fields(vdos, 2)["max_w"])
        # tests/test_emlib.cpp test_name
        self.assertEqual(name(0, 2 << 5), "Cable-USB2-100W")
        self.assertEqual(name(0x05AC, 4 | 2 << 5 | 3 << 9), "APPLE 240W")
        self.assertEqual(name(0x291A, 2 | 2 << 5 | 2 << 9), "ANKER 100W")
        self.assertEqual(name(0x2B01, 0), "ZIMI 60W")
        self.assertEqual(name(0x7FF0, 1 | 1 << 5), "0x7FF0-USB3.2G1-60W")
        self.assertEqual(name(0x7FF0, 4 | 2 << 5 | 3 << 9), "0x7FF0-USB4G4-240W")

    def test_save_says_updated_and_what_was_left_out(self):
        get = get_rsp(2, "APPLE 240W", 0x5AC, 0x1234)
        r, _ = run(["emarker", "save"], [bytes([0, 2, 0, 0, 1, 3]), get])
        self.assertEqual((r["existed"], r["updated"], r["cut"]), (False, True, 3))
        self.assertEqual(kr.render("emarker", r),
                         "updated APPLE 240W (id 2) with the full read; 3 of the cable's answers did not fit and were left out")
        r, _ = run(["emarker", "save"], [bytes([0, 2, 0, 0, 0, 1]), get])
        self.assertEqual(kr.render("emarker", r), "saved as APPLE 240W (id 2); 1 of the cable's answers did not fit and was left out")
        r, _ = run(["emarker", "save"], [bytes([0, 2, 0, 1]), get])   # an older firmware: four bytes
        self.assertEqual(kr.render("emarker", r), "already saved as APPLE 240W (id 2)")

    def test_store_save_says_a_cut(self):
        r, _ = run(["store", "save-emarker"], [bytes([0, 1, 8, 1, 0, 0, 2, 0])])
        self.assertIn("did not fit", kr.render("store", r))
        r, _ = run(["store", "save-emarker"], [bytes([0, 1, 0, 1, 0, 0, 2, 0])])
        self.assertNotIn("did not fit", kr.render("store", r))

    def test_delete_needs_confirm(self):
        with self.assertRaises(kr.FcRefused):
            run(["emarker", "delete", "7"], [])
        r, l = run(["emarker", "delete", "7", "--confirm"], [bytes([0])])
        self.assertEqual(l.sent[0][1], bytes([3, 7, 0, 1]))
        self.assertEqual(kr.render("emarker", r), "deleted id 7")

    def test_rename(self):
        r, l = run(["emarker", "rename", "7", "My cable"], [bytes([0, 7, 0]), get_rsp(7, "My cable", 0, 0)])
        self.assertEqual(l.sent[0][1], bytes([4, 7, 0]) + b"My cable")
        self.assertIn("My cable", kr.render("emarker", r))
        with self.assertRaises(kr.FcRefused):
            run(["emarker", "rename", "7", ""], [])

    def test_spoof(self):
        st = bytes([0, 1, 3, 0, 2, 0, 7, 0])
        r, l = run(["emarker", "spoof", "7"], [st])
        self.assertEqual(l.sent[0][1], bytes([5, 1, 7, 0]))
        self.assertTrue(r["active"])
        self.assertIn("ARMED", kr.render("emarker", r))
        r, l = run(["emarker", "spoof", "off"], [bytes([0, 0, 0, 0, 0, 0, 0, 0])])
        self.assertEqual(l.sent[0][1], bytes([5, 2]))
        with self.assertRaises(kr.EmLibFailed):
            run(["emarker", "spoof", "7"], [bytes([6, 0, 0, 0, 0, 0, 0, 0])])
        with self.assertRaises(kr.FcRefused):
            run(["emarker", "spoof", "bogus"], [])

    def test_spoof_a_builtin_by_id_or_name(self):
        st = bytes([0, 1, 3, 0, 2, 0, 0, 0])
        for target, ident in (("builtin:3", 3), ("builtin:oneplus", 4), ("oneplus-mag", 4), ("oneplus", 4), ("xiaomi-6a", 2), ("cuktech-6a", 2),
                              ("cuktech-240w", 2), ("generic-epr", 1), ("epr-50v", 1), ("generic", 0), ("builtin:0", 0)):
            r, l = run(["emarker", "spoof", target], [st])
            self.assertEqual(l.sent[0][1], bytes([5, 3, ident]), target)
        for bad in ("builtin:5", "mi-2717", "builtin:6", "builtin:7", "mi-2717-epr", "kowsi-6a", "builtin:", "builtin:nope"):   # 5..7 removed
            with self.assertRaises(kr.FcRefused):
                run(["emarker", "spoof", bad], [])

    def test_bare_emarker_still_data(self):
        a = kr.build_parser().parse_args(["emarker"])
        self.assertIsNone(a.em_cmd)


def summary(outcome=1, entries=2, rows=2, answered=None, read=None, pull_down=None):
    # [err, outcome, svids, probes, silent, flags, nlog, rows, policy, vid u16, pid u16] and, from the newer firmware,
    # the answered tail [orientation, header rev, svdm, attempt] and the read tail [mode (1 alone, 2 attached), acks];
    # None = the 13-byte form of an older firmware (answered only: 17 bytes).
    s = bytes([0, outcome, 1, 4, 0, 0, entries, rows, 0]) + (0x22D9).to_bytes(2, "little") + (0x6116).to_bytes(2, "little")
    if answered is not None:
        s += bytes(answered)
    if read is not None:
        s += bytes(read)
    if pull_down is not None:
        s += bytes([pull_down])     # the 20-byte form: the Ra probe's verdict
    return s


def entry(i, step, req, rep, header=0x0F | (2 << 6) | (1 << 8)):
    out = bytes([0, i, step, 2, len(req), 1 if rep else 0, len(rep)]) + header.to_bytes(2, "little")
    return out + b"".join(w.to_bytes(4, "little") for w in req + rep)


class Learn(unittest.TestCase):
    def test_seed_text(self):
        self.assertEqual(kr.parse_seed("22D9:31"), (0x22D9, 31, []))
        self.assertEqual(kr.parse_seed("1234:17:0xAABBCCDD:1"), (0x1234, 17, [0xAABBCCDD, 1]))
        self.assertEqual(kr.parse_seed("22D9:31:1:2:3:4:5:6")[2], [1, 2, 3, 4, 5, 6])   # up to six objects after the header
        for bad in ("22D9", "22D9:32", "zz:1", "22D9:1:1:2:3:4:5:6:7", "10000:1"):
            with self.assertRaises(kr.FcRefused):
                kr.parse_seed(bad)

    def test_raw_seed_text(self):
        # The OnePlus 120W brick's cable command: header 0x22D9A11F, position 1, then six VDOs.
        s = kr.parse_seed_raw("22D9A11F:0:0:0E4AD139:2F2DF86F:50111FA6:70F446DC")
        self.assertEqual(s, (0x22D9, kr.RAW_CMD, [0, 0, 0x0E4AD139, 0x2F2DF86F, 0x50111FA6, 0x70F446DC], 0xA11F))
        self.assertEqual(kr.parse_seed_raw("0x22D9A11F"), (0x22D9, kr.RAW_CMD, [], 0xA11F))
        for bad in ("", "22D9A11F:", "22D9A11F:zz", "122D9A11F", "-1", "22D9A11F:0:0:0:0:0:0:0", "22D9A11F:100000000", "xyz"):
            with self.assertRaises(kr.FcRefused):
                kr.parse_seed_raw(bad)

    def test_raw_seed_options_bytes(self):
        raw = kr.parse_seed_raw("22D9A11F:0:0:0E4AD139:2F2DF86F:50111FA6:70F446DC")
        wire = bytes([0, 1, 0xD9, 0x22, 0xFF, 6, 0x1F, 0xA1,
                      0, 0, 0, 0, 0, 0, 0, 0, 0x39, 0xD1, 0x4A, 0x0E, 0x6F, 0xF8, 0x2D, 0x2F,
                      0xA6, 0x1F, 0x11, 0x50, 0xDC, 0x46, 0xF4, 0x70])   # the same bytes tests/test_emk_learn.cpp parses
        self.assertEqual(kr.encode_learn_options([raw]), wire)
        self.assertEqual(len(wire) - 2, 30)
        # A raw seed with no objects, in order with a structured one.
        self.assertEqual(kr.encode_learn_options([(0x1234, 17, [1]), kr.parse_seed_raw("12345678")], False, True),
                         bytes([2, 2, 0x34, 0x12, 17, 1, 1, 0, 0, 0, 0x34, 0x12, 0xFF, 0, 0x78, 0x56]))
        # The request is one frame: 57 option bytes. Two full raw seeds do not fit; one plus a four-object one does.
        with self.assertRaises(kr.FcRefused):
            kr.encode_learn_options([raw, raw])
        self.assertEqual(len(kr.encode_learn_options([raw, kr.parse_seed_raw("22D9A11F:1:2:3:4")])) - 2, 30 + 22)
        self.assertEqual(len(kr.encode_learn_options([raw, kr.parse_seed_raw("22D9A11F:1:2:3:4:5")])) - 2, 30 + 26)   # 56 of 57
        with self.assertRaises(kr.FcRefused):
            kr.encode_learn_options([raw, kr.parse_seed_raw("22D9A11F:1:2:3:4:5:6")])
        # Four small raw seeds are fine, a fifth is refused.
        small = kr.parse_seed_raw("22D9A11F")
        self.assertEqual(len(kr.encode_learn_options([small] * 4)), 2 + 4 * 6)
        with self.assertRaises(kr.FcRefused):
            kr.encode_learn_options([small] * 5)

    def test_options_bytes(self):
        self.assertEqual(kr.encode_learn_options([], False, False), bytes([0, 0]))
        self.assertEqual(kr.encode_learn_options([(0x22D9, 31, [])], True, False), bytes([1, 1, 0xD9, 0x22, 31, 0]))
        self.assertEqual(kr.encode_learn_options([(0x1234, 17, [0x12345678])], False, True),
                         bytes([2, 1, 0x34, 0x12, 17, 1, 0x78, 0x56, 0x34, 0x12]))
        with self.assertRaises(kr.FcRefused):
            kr.encode_learn_options([(1, 1, [])] * 5)

    def test_run_reads_summary_then_every_entry(self):
        e0 = entry(0, 0, [0xFF00A001], [0xFF00A041, 0x6000203C, 0, 0x00016116, 0x11082040])
        e1 = entry(1, 3, [0x22D9A01F], [0x22D9A05F, 0xAB01CD02])
        r, l = run(["emarker", "learn", "--seed", "22D9:31", "--save"],
                   [summary(), e0, e1, bytes([0, 4, 0, 0])])
        self.assertEqual(l.sent[0], (kr.CMD_EM_LIB, bytes([6, 1, 0, 1, 0xD9, 0x22, 31, 0])))
        self.assertEqual(l.sent[1][1], bytes([6, 2, 0]))
        self.assertEqual(l.sent[2][1], bytes([6, 2, 1]))
        self.assertEqual(l.sent[3][1], bytes([6, 3]))
        self.assertEqual(r["summary"]["outcome"], "learned")
        self.assertEqual(r["summary"]["pid"], 0x6116)
        self.assertEqual(r["entries"][1]["reply"], [0x22D9A05F, 0xAB01CD02])
        self.assertEqual(r["saved"], {"seq": 4, "existed": False})
        text = kr.render("emarker", r)
        self.assertIn("learn learned", text)
        self.assertIn("ACK", text)
        self.assertIn("0xAB01CD02", text)
        self.assertIn("saved as id 4", text)

    def test_cli_mixes_seed_and_seed_raw_in_order(self):
        a = kr.build_parser().parse_args(["emarker", "learn", "--seed", "22D9:31", "--seed-raw", "22D9A11F:1", "--seed", "1234:17"])
        self.assertEqual([kr.parse_any_seed(t) for t in a.seed],
                         [(0x22D9, 31, []), (0x22D9, kr.RAW_CMD, [1], 0xA11F), (0x1234, 17, [])])

    def test_a_big_entry_is_fetched_in_chunks(self):
        # Seven request words and a seven-word answer: 65 bytes, more than a 58-byte response. The K2 sends the entry
        # header with up to 12 words, then the rest from the word index the tool asks for.
        req = [0x22D9A11F, 0, 0, 0x0E4AD139, 0x2F2DF86F, 0x50111FA6, 0x70F446DC]
        rep = [0x22D9A15F] + [0xA0000000 + i for i in range(1, 7)]
        full = entry(1, 3, req, rep)
        chunk0 = full[:9 + 4 * 12]
        chunk1 = full[:9] + full[9 + 4 * 12:]
        r, l = run(["emarker", "learned"], [summary(entries=2), entry(0, 0, [0xFF00A001], [0xFF00A041]), chunk0, chunk1])
        self.assertEqual([s[1] for s in l.sent[1:]], [bytes([6, 2, 0]), bytes([6, 2, 1]), bytes([6, 2, 1, 12])])
        self.assertEqual(r["entries"][1]["request"], req)
        self.assertEqual(r["entries"][1]["reply"], rep)
        self.assertIn("0x70F446DC", kr.render("emarker", r))
        self.assertEqual(r["entries"][0]["request"], [0xFF00A001])
        # A chunk that brings no words is an error, not a loop.
        with self.assertRaises(kr.EmLibFailed):
            run(["emarker", "learned"], [summary(entries=1), chunk0, full[:9]])

    def test_busy_and_nothing_to_save(self):
        with self.assertRaises(kr.EmLibFailed):
            run(["emarker", "learn"], [bytes([7])])
        with self.assertRaises(kr.FcRefused):
            run(["emarker", "learn", "--save"], [summary(outcome=2, entries=0, rows=0)])

    def test_silent_probe_and_control_reply_render(self):
        silent = entry(0, 4, [0x22D9A010], [])
        ctl = entry(1, 3, [0x22D9A01F], [], header=16)
        ctl = ctl[:5] + bytes([1]) + ctl[6:]   # got = 1, no data objects: a Not_Supported
        r, _ = run(["emarker", "learned"], [summary(entries=2), silent, ctl])
        text = kr.render("emarker", r)
        self.assertIn("(silent)", text)
        self.assertIn("control type 16", text)

    def test_learned_before_any_run(self):
        r, l = run(["emarker", "learned"], [bytes(13)])
        self.assertEqual(l.sent[0][1], bytes([6, 0]))
        self.assertEqual(kr.render("emarker", r), "no learn run yet")
        r, _ = run(["emarker", "learned"], [bytes(17)])   # the newer firmware's all-zero summary
        self.assertEqual(kr.render("emarker", r), "no learn run yet")

    def test_summary_names_the_answered_combination(self):
        # Baseus: orientation as found (B here), PD 3.x header, SVDM 1.0, second attempt.
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0, answered=[2, 2, 1, 2])])
        s = r["summary"]
        self.assertEqual((s["orientation"], s["header_rev"], s["svdm"], s["attempt"]), ("B", "PD 3.x", "1.0", 2))
        self.assertIn("answered: orientation B (CC2 BMC, CC1 VCONN), PD 3.x header, SVDM 1.0, attempt 2",
                      kr.render("emarker", r))
        # CUKTECH: orientation A, PD 3.x header, SVDM 2.0, first attempt.
        r, _ = run(["emarker", "learn"], [summary(entries=0, rows=0, answered=[1, 2, 2, 1])])
        s = r["summary"]
        self.assertEqual((s["orientation"], s["header_rev"], s["svdm"], s["attempt"]), ("A", "PD 3.x", "2.0", 1))
        self.assertIn("answered: orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 2.0, attempt 1",
                      kr.render("emarker", r))

    def test_summary_from_older_firmware_has_null_answered(self):
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0)])   # 13 bytes
        s = r["summary"]
        for k in ("orientation", "header_rev", "svdm", "attempt"):
            self.assertIn(k, s)
            self.assertIsNone(s[k])
        self.assertEqual(s["vid"], 0x22D9)                                 # the rest decodes as before
        self.assertNotIn("answered:", kr.render("emarker", r))
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0, answered=[0, 0, 0, 0])])
        self.assertIsNone(r["summary"]["orientation"])
        self.assertNotIn("answered:", kr.render("emarker", r))

    def test_summary_names_the_read_mode_and_the_new_outcome(self):
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0, answered=[2, 2, 1, 2], read=[2, 1])])
        s = r["summary"]
        self.assertEqual((s["read_mode"], s["attached"], s["acks"]), ("attached", True, 1))
        self.assertIn("read: source attached (Rd kept)", kr.render("emarker", r))
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0, answered=[1, 2, 2, 1], read=[1, 0])])
        self.assertEqual((r["summary"]["read_mode"], r["summary"]["attached"]), ("alone", False))
        self.assertIn("read: cable alone", kr.render("emarker", r))
        # Outcome 4: the chip acknowledged the K2 but never answered.
        r, _ = run(["emarker", "learned"], [summary(outcome=4, entries=0, rows=0, answered=[0, 0, 0, 0], read=[2, 1])])
        self.assertEqual(r["summary"]["outcome"], "acked-no-answer")
        self.assertIn("learn acked-no-answer", kr.render("emarker", r))
        # The 20-byte form adds the Ra probe's verdict; the 19-byte form and the older ones leave it unknown.
        r, _ = run(["emarker", "learned"], [summary(outcome=2, entries=0, rows=0, answered=[0, 0, 0, 0], read=[1, 0], pull_down=3)])
        self.assertEqual(r["summary"]["pull_down"], "cc2")
        self.assertIn("a chip's pull-down is on CC2", kr.render("emarker", r))
        r, _ = run(["emarker", "learned"], [summary(outcome=2, entries=0, rows=0, answered=[0, 0, 0, 0], read=[1, 0], pull_down=1)])
        self.assertEqual(r["summary"]["pull_down"], "none")
        self.assertIn("no chip found", kr.render("emarker", r))
        r, _ = run(["emarker", "learned"], [summary(outcome=2, entries=0, rows=0, answered=[0, 0, 0, 0], read=[1, 0], pull_down=0)])
        self.assertEqual(r["summary"]["pull_down"], "not-probed")
        self.assertNotIn("pull-down", kr.render("emarker", r))
        r, _ = run(["emarker", "learned"], [summary(entries=0, rows=0, answered=[2, 2, 1, 2], read=[2, 1])])
        self.assertIsNone(r["summary"]["pull_down"])
        # The 17-byte (answered only) and 13-byte forms: the read facts are unknown, not alone.
        for old in (summary(entries=0, rows=0, answered=[2, 2, 1, 2]), summary(entries=0, rows=0)):
            r, _ = run(["emarker", "learned"], [old])
            self.assertIsNone(r["summary"]["attached"])
            self.assertIsNone(r["summary"]["acks"])
            self.assertNotIn("read:", kr.render("emarker", r))

    def test_unmatched(self):
        totals = bytes([0, 5, 0, 2])
        e0 = bytes([0, 5, 0, 2, 2, 1]) + (0x148F).to_bytes(2, "little") + (0x22D9A011).to_bytes(4, "little")
        e1 = bytes([0, 5, 0, 2, 1, 2]) + (0x128F).to_bytes(2, "little") + (0x22D9A01F).to_bytes(4, "little") + (2).to_bytes(4, "little")
        r, l = run(["emarker", "unmatched"], [totals, e0, e1])
        self.assertEqual([x[1] for x in l.sent], [bytes([7, 255]), bytes([7, 0]), bytes([7, 1])])
        self.assertEqual(r["total"], 5)
        self.assertEqual(r["entries"][0]["sop"], "SOP''")
        self.assertEqual(r["entries"][1]["words"], [0x22D9A01F, 2])
        text = kr.render("emarker", r)
        self.assertIn("5 seen", text)
        self.assertIn("0x22D9A01F", text)


if __name__ == "__main__":
    unittest.main()
