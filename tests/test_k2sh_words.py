# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/k2sh_words.py against tests/fixtures/shell_words.json (tests/test_shell_words.cpp: the real shell parser, the real
remote encoders and the base firmware printers)."""
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import k2sh_words as kw  # noqa: E402

FIXTURE = json.loads((ROOT / "tests/fixtures/shell_words.json").read_text())


def fake_call(calls):
    """call(cmd, payload) answering from the recorded replies, each once, in order per request."""
    left = [list(c) for c in calls]

    def call(cmd, payload):
        for i, (c, req, status, rsp) in enumerate(left):
            if c == cmd and req == payload.hex():
                del left[i]
                return status, bytes.fromhex(rsp)
        raise AssertionError(f"unexpected request 0x{cmd:02X} {payload.hex()}; recorded: {left}")
    return call, left


class TestParse(unittest.TestCase):
    def test_help_is_the_shipping_text(self):
        want = "".join(l + "\r\n" for l in FIXTURE["help"].split("\r\n") if l and not l.startswith("pdstress "))
        self.assertEqual(kw.HELP, want)

    def test_every_corpus_line(self):
        for case in FIXTURE["parse"]:
            with self.subTest(line=case["line"]):
                out, action = kw.parse(case["line"])
                if case["line"].strip().lower().startswith("help"):
                    continue
                self.assertEqual(action, case["calls"])
                if case["calls"]:
                    self.assertEqual(out, "")   # the ok / the readout come from run()
                else:
                    self.assertEqual(out, case["out"])

    def test_line_too_long(self):
        self.assertEqual(kw.parse("x" * 129), ("err: line too long\r\n", ""))
        self.assertEqual(kw.parse("stat\x7fte"), ("", "state;"))
        self.assertEqual(kw.parse("\x1b[Astate"), ("", "state;"))


class TestWords(unittest.TestCase):
    def test_every_word(self):
        for case in FIXTURE["words"]:
            with self.subTest(word=case["name"]):
                call, left = fake_call(case["calls"])
                self.assertEqual(kw.run(case["action"], call), case["out"])
                self.assertEqual(left, [], "recorded replies the translator never asked for")

    def test_names_match_the_firmware(self):
        n = FIXTURE["names"]
        pairs = {"fc_state": kw.FC_STATE, "fc_fail": kw.FC_FAIL, "fc_label": kw.FC_LABEL, "iq_phase": kw.IQ_PHASE,
                 "iq_why": kw.IQ_WHY, "iq_match": kw.IQ_MATCH, "iq_refusal": kw.IQ_REFUSAL, "twin_err": kw.TWIN_ERR, "learn": kw.LEARN,
                 "live_refusal": kw.LIVE_REFUSAL, "live_reason": kw.LIVE_REASON, "live_skip": kw.LIVE_SKIP}
        for key, table in pairs.items():
            with self.subTest(table=key):
                fw = n[key]
                self.assertEqual(table, fw[:len(table)])
                self.assertTrue(all(x == "?" for x in fw[len(table):]), f"{key}: the firmware has names past the host table")

    def test_lab_lines_are_routed_to_cdc(self):
        self.assertIsNone(kw.word("accp read 0x80", lambda c, p: (0, b"")))
        self.assertIsNone(kw.word("selftest", lambda c, p: (0, b"")))

    def test_cdc_port_closed(self):
        self.assertEqual(kw.run("log1;", lambda c, p: (0, bytes([1, 0, 0, 0]))),
                         "err: the CDC port is not open (the stream and the log flow there)\r\n")

    def test_lease(self):
        self.assertTrue(kw.arms_lease("fc1,9000c;"))
        self.assertFalse(kw.arms_lease("fc0,5000;"))
        self.assertTrue(kw.arms_lease("twin2,0,all,c,'';"))
        self.assertFalse(kw.arms_lease("state;"))


if __name__ == "__main__":
    unittest.main()
