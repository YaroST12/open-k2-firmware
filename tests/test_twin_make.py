# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Made-up twins: the record writer (twin_proto.encode_record) reproduces what the firmware's encoder wrote, tools/twin_make.py builds
the three lab-rig examples, and `k2_remote.py twin import` sends them in parts and words the K2's answers. The goldens below are
decoded by the C++ twin::decode in tests/test_twin_lib.cpp test_crafted_goldens (keep the two in step)."""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import k2_remote as kr  # noqa: E402
import twin_make as tm  # noqa: E402
import twin_proto as tp  # noqa: E402
from test_twin_proto import Fake, PIXEL, PIXEL_REQ, V5_AVS, V5_EPR, V5_FULL  # noqa: E402

# Records the firmware's encoder wrote (tests/test_twin_lib.cpp kGolden): version 1 to 4.
FIRMWARE = {
    "v1 request": "4b3254010101d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb10400f195",
    "v2 usb": "4b3254020407d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb10400010201000000a001ff878001ff051c0000ac05020000001027000000000000000000008331",
    "v3 pref rev ext": "4b3254030259d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb104000000103206a0a1a2a3a4a5f6e8",
    "v4 asked": "4b3254040359d118e14e20003203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb104000000103206a0a1a2a3a4a532d6",
}

# The three examples of docs/features/DEVICE_TWIN.md "Made-up twins" (seq byte 1). Same bytes in the C++ golden test.
EXAMPLES = {
    "phone": (["--fixed", "5:3", "--fixed", "9:3", "--fixed", "15:3", "--fixed", "20:3", "--pps", "3.3-11:3", "--avs", "9-20:3", "--rdo", "avs:15:2",
               "--pref", "avs", "--name", "LAB AVS PHONE"]),
    "laptop": (["--fixed", "5:3", "--fixed", "9:3", "--fixed", "15:3", "--fixed", "20:5", "--epr-fixed", "28:5", "--rdo", "epr-fixed:28:5",
                "--pref", "fixed", "--name", "LAB EPR 140W"]),
    "eprdev": (["--fixed", "5:3", "--fixed", "9:3", "--fixed", "20:5", "--epr-avs", "15-28:5", "--rdo", "epr-avs:20:5", "--pref", "avs",
                "--name", "LAB EPR AVS"]),
}


def made(argv):
    a = tm.parser().parse_args(argv)
    return tm.record_bytes(tm.build(a.fixed, a.pps, a.avs, a.epr_fixed, a.epr_avs, a.rdo, a.pref, a.name, a.vid, a.pid, a.pd_rev, a.higher_cap))


class Writer(unittest.TestCase):
    def test_reproduces_every_record_the_firmware_wrote(self):
        raws = [PIXEL, PIXEL_REQ, V5_EPR, V5_FULL, V5_AVS] + [bytes.fromhex(h) for h in FIRMWARE.values()]
        for raw in raws:
            rec = tp.decode_record(raw)
            self.assertEqual(tp.encode_record(rec, rec["seq"]), raw, rec["name"])

    def test_the_epr_block_outranks_the_observed_block(self):
        rec = tp.decode_record(bytes.fromhex(FIRMWARE["v2 usb"]))   # a declared and an observed block
        self.assertIsNotNone(rec["observed"])
        rec["pdos"] = (rec["pdos"] * 3)[:7]
        rec["declared"] = {"pt": [1, 2], "svids": [1, 2, 3, 4, 5, 6], "modes": [{"svid": 1, "vdo": 2}, {"svid": 3, "vdo": 4}]}   # 35 bytes
        rec["epr"] = [28000 // 50 << 10 | 500] * 4
        raw = tp.encode_record(rec)
        got = tp.decode_record(raw)
        self.assertLessEqual(len(raw), tp.MAX_FILE_BYTES)
        self.assertEqual(got["epr"], rec["epr"])
        self.assertIsNone(got["observed"])   # the firmware drops it first (library.hpp encode), the EPR words stay
        rec["epr"] = []
        self.assertIsNotNone(tp.decode_record(tp.encode_record(rec))["observed"])   # with no EPR block it fits

    def test_refuses_what_the_format_cannot_hold(self):
        rec = tp.decode_record(PIXEL)
        for key, bad in (("pdos", [0x0001912C] * 8), ("epr", [0x0001912C] * 5), ("name", "")):
            with self.assertRaises(tp.BadRecord, msg=key):
                tp.encode_record(dict(rec, **{key: bad}))

    def test_rename_redoes_the_crc(self):
        raw = tp.rename_record(PIXEL, "Desk phone")
        self.assertEqual(tp.decode_record(raw)["name"], "Desk phone")
        self.assertEqual(tp.decode_record(raw)["pdos"], tp.decode_record(PIXEL)["pdos"])
        with self.assertRaises(tp.BadRecord):
            tp.rename_record(PIXEL, " bad")
        with self.assertRaises(tp.BadRecord):
            tp.rename_record(PIXEL, "x" * 25)

    def test_name_rule_is_the_librarys(self):
        for ok in ("A", "Lab 1-b_2.x", "x" * 24):
            self.assertTrue(tp.name_valid(ok), ok)
        for bad in ("", " A", "A ", "bad!", "x" * 25, "caf\xe9"):
            self.assertFalse(tp.name_valid(bad), bad)


class Crafter(unittest.TestCase):
    def test_the_three_examples(self):
        words = {}
        for key, argv in EXAMPLES.items():
            raw = made(argv)
            rec = tp.decode_record(raw)
            words[key] = rec
            self.assertEqual(rec["version"], 5, key)
            self.assertLessEqual(len(raw), tp.MAX_FILE_BYTES)
            self.assertEqual(rec["pdos"][0] & 0xC00FFC00, 5000 // 50 << 10)   # a fixed 5 V first
        p = words["phone"]
        self.assertEqual([tp.pdo_text(w & 0x0FFFFFFF if w >> 30 == 0 else w) for w in p["pdos"]][1:],
                         ["9.0 V 3.0 A", "15.0 V 3.0 A", "20.0 V 3.0 A", "PPS 3.3-11.0 V 3.0 A", "AVS 9.0-20.0 V 3.0 A"])
        self.assertEqual((p["pref"], p["epr"]), ("avs", []))
        l = words["laptop"]
        self.assertEqual([tp.pdo_text(w) for w in l["epr"]], ["28.0 V 5.0 A"])
        self.assertEqual(l["pref"], "fixed")
        e = words["eprdev"]
        self.assertEqual([tp.pdo_text(w) for w in e["epr"]], ["EPR AVS 15.0-28.0 V 140 W"])
        for rec in words.values():
            self.assertTrue(rec["request"]["rdo"] and rec["request"]["pdo"])

    def test_the_fixed_5v_level_carries_the_higher_capability_flag_only_with_other_levels(self):
        multi = tp.decode_record(made(["--fixed", "5:3", "--fixed", "9:3", "--name", "A"]))
        self.assertTrue(multi["pdos"][0] & (1 << 28))
        alone = tp.decode_record(made(["--fixed", "5:3", "--name", "A"]))
        self.assertFalse(alone["pdos"][0] & (1 << 28))
        off = tp.decode_record(made(["--fixed", "5:3", "--fixed", "9:3", "--no-higher-cap", "--name", "A"]))
        self.assertFalse(off["pdos"][0] & (1 << 28))

    def test_request_words_decode_the_way_the_firmware_reads_them(self):
        rdo, src = tm.request("pps:9:2")
        self.assertEqual((rdo >> 28, (rdo >> 9 & 0xFFF) * 20, (rdo & 0x7F) * 50), (2, 9000, 2000))
        self.assertEqual(src >> 28, 0xC)
        rdo, src = tm.request("epr-avs:20:5")
        self.assertEqual((rdo >> 22 & 1, (rdo >> 9 & 0xFFF) * 25, (rdo & 0x7F) * 50), (1, 20000, 5000))
        self.assertEqual(src >> 28, 0xD)
        rdo, src = tm.request("fixed:20:3")
        self.assertEqual((rdo >> 10 & 0x3FF, rdo & 0x3FF, src >> 10 & 0x3FF), (300, 300, 400))

    def test_refusals(self):
        bad = [(["--fixed", "9:3", "--name", "A"], "start with a 5 V"),
               (["--fixed", "5:3", "--fixed", "21:3", "--name", "A"], "5-20 V"),
               (["--fixed", "5:3", "--epr-fixed", "20:5", "--name", "A"], "above 20 V"),
               (["--fixed", "5:3", "--avs", "9-18:3", "--name", "A"], "9-15 or 9-20"),
               (["--fixed", "5:3", "--epr-avs", "10-28:5", "--name", "A"], "15-48"),
               (["--fixed", "5:3", "--name", "bad!"], "name"),
               (["--fixed", "5:3", "--name", "A", "--rdo", "fixed:28:5"], "fixed is up to 20 V"),
               (["--fixed", "5:3", "--fixed", "5:2", "--name", "A"], "twice"),
               (["--fixed", "5:x", "--name", "A"], "not a number"),
               (["--fixed", "5:3", "--name", "A", "--rdo", "pps:9"], "KIND:VOLTS")]
        for argv, why in bad:
            with self.assertRaisesRegex(tm.SpecError, why):
                made(argv)
        self.assertEqual(tm.main(["--fixed", "9:3", "--name", "A"]), 2)

    def test_seven_sink_levels_at_most(self):
        argv = ["--fixed", "5:3"] + [x for v in (9, 12, 15, 20) for x in ("--fixed", f"{v}:3")] + ["--pps", "3.3-11:3", "--avs", "9-20:3"]
        self.assertEqual(len(tp.decode_record(made(argv + ["--name", "A"]))["pdos"]), 7)
        with self.assertRaisesRegex(tm.SpecError, "7"):
            made(argv + ["--pps", "3.3-21:3", "--name", "A"])

    def test_output_files(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "t.json")
            self.assertEqual(tm.main(EXAMPLES["laptop"] + ["-o", path]), 0)
            recs = json.load(open(path))
            self.assertEqual(len(recs), 1)
            self.assertEqual(bytes.fromhex(recs[0]["raw"]), made(EXAMPLES["laptop"]))


class Import(unittest.TestCase):
    def run_cli(self, argv, replies):
        link = Fake(replies)
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS[a.command](link, a), link

    def test_sends_the_record_in_parts_of_48_bytes(self):
        raw = made(EXAMPLES["phone"])
        self.assertGreater(len(raw), 48)
        parts = (len(raw) + 47) // 48
        r, link = self.run_cli(["twin", "import", raw.hex()], [bytes([0, 0, 0])] * (parts - 1) + [bytes([0, 4, 0])])
        self.assertEqual(len(link.sent), parts)
        for i, (cmd, payload) in enumerate(link.sent):
            self.assertEqual(cmd, 0x63)
            last = i == parts - 1
            self.assertEqual(payload[:3], bytes([12, 0, i | (0x80 if last else 0)]))
            self.assertEqual(len(payload) - 3, 48 if not last else len(raw) - 48 * i)
        self.assertEqual(b"".join(p[3:] for _, p in link.sent), raw)
        self.assertEqual((r["seq"], r["replaced"], r["name"]), (4, False, "LAB AVS PHONE"))
        self.assertEqual(kr.render("twin", r), "imported as twin 4: LAB AVS PHONE")

    def test_name_and_slot(self):
        raw = made(EXAMPLES["laptop"])
        r, link = self.run_cli(["twin", "import", raw.hex(), "--name", "Rig laptop", "--slot", "3", "--confirm"],
                               [bytes([0, 0, 0])] * ((len(raw) + 47) // 48 - 1) + [bytes([0, 3, 1])])
        sent = b"".join(p[3:] for _, p in link.sent)
        self.assertEqual(tp.decode_record(sent)["name"], "Rig laptop")
        self.assertEqual(link.sent[0][1][1], 3)
        self.assertEqual(kr.render("twin", r), "replaced twin 3: Rig laptop")
        with self.assertRaisesRegex(kr.FcRefused, "--confirm"):
            self.run_cli(["twin", "import", raw.hex(), "--slot", "3"], [])

    def test_reads_hex_files_and_export_json(self):
        raw = made(EXAMPLES["eprdev"])
        replies = [bytes([0, 0, 0])] * ((len(raw) + 47) // 48 - 1) + [bytes([0, 1, 0])]
        with tempfile.TemporaryDirectory() as d:
            hexf, js, two = (os.path.join(d, n) for n in ("a.hex", "a.json", "two.json"))
            open(hexf, "w").write(raw.hex() + "\n")
            json.dump([tp.decode_record(raw)], open(js, "w"))
            json.dump([tp.decode_record(raw), dict(tp.decode_record(PIXEL), seq=3)], open(two, "w"))
            for src in (hexf, js):
                _, link = self.run_cli(["twin", "import", src], list(replies))
                self.assertEqual(b"".join(p[3:] for _, p in link.sent), raw)
            with self.assertRaisesRegex(kr.FcRefused, "2 twins"):
                self.run_cli(["twin", "import", two], [])
            _, link = self.run_cli(["twin", "import", two, "--from", "3"], [bytes([0, 1, 0])] * 2)
            self.assertEqual(b"".join(p[3:] for _, p in link.sent), PIXEL)
            with self.assertRaisesRegex(kr.FcRefused, "no twin 9"):
                self.run_cli(["twin", "import", two, "--from", "9"], [])

    def test_a_bad_record_never_reaches_the_k2(self):
        bad = bytearray(made(EXAMPLES["laptop"]))
        bad[20] ^= 1
        with self.assertRaisesRegex(kr.FcRefused, "crc"):
            self.run_cli(["twin", "import", bytes(bad).hex()], [])
        with self.assertRaisesRegex(kr.FcRefused, "not a record"):
            self.run_cli(["twin", "import", "zz"], [])

    def test_a_firmware_without_the_op_is_named(self):
        with self.assertRaisesRegex(kr.FcRefused, "K2_TWIN_IMPORT=1"):
            self.run_cli(["twin", "import", made(EXAMPLES["laptop"]).hex()], [kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_TWIN)])

    def test_the_k2s_refusals_are_worded(self):
        raw = made(EXAMPLES["laptop"])
        replies = [bytes([0, 0, 0])] * ((len(raw) + 47) // 48 - 1)
        for last, why in ((bytes([2, 0, 5]), "crc"), (bytes([2, 0, 6]), "5 V"), (bytes([5, 2, 0]), "name in use"),
                          (bytes([1, 1, 0]), "library full"), (bytes([7]), "busy")):
            with self.assertRaisesRegex(kr.TwinFailed, why):
                self.run_cli(["twin", "import", raw.hex()], replies + [last])


if __name__ == "__main__":
    unittest.main()
