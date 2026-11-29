# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The remote Settings table (0x38) agrees in all three places: the firmware's setwire::kDefs/kKeys (dumped by
host-build/test_settings_set as settings_table.json), tools/k2_remote.py SETTINGS and tools/web/k2proto.js SETTINGS.
Skips the firmware half when the dump is absent (run through `make test`, which sets K2_DUMP=host-build)."""
import json
import os
import shutil
import subprocess
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import k2_remote as kr  # noqa: E402

DUMP = os.path.join(os.environ.get("K2_DUMP", os.path.join(ROOT, "host-build")), "settings_table.json")


def py_rows():
    return [{"key": s["key"], "label": s["label"], "kind": s["kind"], "min": s["min"], "max": s["max"],
             "choices": [list(c) if isinstance(c, tuple) else c for c in s["choices"]] if s["choices"] else None}
            for s in kr.SETTINGS]


def js_rows():
    js = os.path.join(ROOT, "tools", "web", "k2proto.js")
    out = subprocess.run(["node", "-e", "const k=require(process.argv[1]);process.stdout.write(JSON.stringify("
                          "k.SETTINGS.map(s=>({key:s.key,label:s.label,kind:s.kind,min:s.min,max:s.max,choices:s.choices}))))",
                          js], capture_output=True, text=True, check=True)
    return json.loads(out.stdout)


class HostTables(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "no node")
    def test_js_matches_python(self):
        self.assertEqual(js_rows(), py_rows())

    def test_python_choices_cover_the_range(self):
        for s in kr.SETTINGS:
            if s["kind"] in ("toggle", "pick"):
                self.assertEqual(len(s["choices"]), s["max"] - s["min"] + 1, s["key"])


@unittest.skipUnless(os.path.exists(DUMP), "no settings_table.json (run make test)")
class FirmwareTable(unittest.TestCase):
    def test_python_matches_firmware(self):
        with open(DUMP) as f:
            fw = json.load(f)
        self.assertEqual([r["key"] for r in fw], [s["key"] for s in kr.SETTINGS])
        for r, s in zip(fw, kr.SETTINGS):
            self.assertEqual((r["kind"], r["min"], r["max"]), (s["kind"], s["min"], s["max"]), s["key"])
            if s["kind"] in ("list", "usb"):
                self.assertEqual(r["values"], sorted(v for v, _ in s["choices"]), s["key"])
            if r["names"]:   # Long Back, Sweep resolution, Home boxes: the K2's own tail words, in wire order
                self.assertEqual(r["names"], s["choices"], s["key"])


if __name__ == "__main__":
    unittest.main()
