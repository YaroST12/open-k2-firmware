# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The web's card name (docs/site/r/card.js title) against tools/report_card.py title, the firmware rule (ui_cards.cpp
cards_title_text): the same dict cases as test_report_card_py.test_title_matches_the_k2, and every golden card record decoded."""
import json
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import report_card  # noqa: E402

CASES = [
    {"no": 3, "name": "", "vid": 0x0B05, "pid": 0x1234, "brand": "ASUS", "pdp_w": 100},
    {"no": 3, "name": "VID 0B05 65W", "name_auto": True, "vid": 0x0B05, "pid": 0x1234, "pdp_w": 65},
    {"no": 12, "name": "Baseus 65W", "name_auto": True},
    {"no": 1, "name": "", "vid": 0, "pid": 0},
    {"no": 1, "name": "Mine"},
    {"no": 3, "name": "", "vid": 0x291A, "pid": 1, "brand": report_card.BRANDS[0x291A], "pdp_w": 100},
    {"no": 3, "name": "", "vid": 0x2B01, "pid": 1, "brand": report_card.BRANDS[0x2B01], "pdp_w": 100},
    {"no": 7, "name": "", "vid": 0xFFFF, "pid": 5, "pdp_w": 45},
    {"no": 8, "name": "", "vid": 0x1234, "pid": 0xABCD},
    {"no": 9, "name": "My 20 char name here", "name_auto": False, "vid": 0x291A, "pdp_w": 100},
]


# a decoded card carries the brand whenever the VID has one (report_card.decode), as the firmware's vendor_find always looks it up
for _c in CASES:
    if "brand" not in _c and _c.get("vid") in report_card.BRANDS:
        _c["brand"] = report_card.BRANDS[_c["vid"]]


def js_titles(cards):
    script = ("const C=require(process.argv[1]);const x=JSON.parse(process.argv[2]);"
              "process.stdout.write(JSON.stringify(x.map(c=>c.hex?C.title(C.decodeRecord(Uint8Array.from(Buffer.from(c.hex,'hex')))):C.title(c))))")
    out = subprocess.run(["node", "-e", script, str(ROOT / "docs/site/r/card.js"), json.dumps(cards)],
                         capture_output=True, text=True, check=True)
    return json.loads(out.stdout)


@unittest.skipUnless(shutil.which("node"), "no node")
class CardTitle(unittest.TestCase):
    def test_dict_cases(self):
        self.assertEqual(js_titles(CASES), [report_card.title(c) for c in CASES])
        self.assertEqual(js_titles(CASES)[5], "ANKER 100W N3")
        # a summary from the cards list carries no brand key: the VID's vendor is looked up, as on the K2
        self.assertEqual(js_titles([{"no": 3, "name": "", "vid": 0x291A, "pid": 1, "pdp_w": 100}]), ["ANKER 100W N3"])

    def test_golden_records(self):
        golden = json.loads((ROOT / "tests/fixtures/web_card_golden.json").read_text())
        recs = [n["record_hex"] for n in golden["notes"]]
        self.assertTrue(recs)
        want = [report_card.title(report_card.decode(bytes.fromhex(h)[4:-2])) for h in recs]   # record: 4-byte head, payload, CRC
        self.assertEqual(js_titles([{"hex": h} for h in recs]), want)


if __name__ == "__main__":
    unittest.main()
