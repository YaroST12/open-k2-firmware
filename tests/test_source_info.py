# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/source_info.py and `k2_remote.py source-info`: pd::SourceReadout decoded, and the wire it is read over."""
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import k2_remote as kr  # noqa: E402
import source_info as si  # noqa: E402


def readout(ask=(0,) * 6, answers=None, alert=0, alerts=0):
    data, lens = bytearray(70), [0] * 6
    for i, d in (answers or {}).items():
        lens[i] = len(d)
        data[si.SLOTS[i][1]:si.SLOTS[i][1] + len(d)] = d
    return bytes(ask) + bytes(lens) + bytes([alert, alerts]) + bytes(data)


DPS = bytes([45, 45, 65, 0, 90, 0x04, 0x01, 0x40])


class SourceInfoTest(unittest.TestCase):
    def test_answered_refused_silent_and_not_asked_are_told_apart(self):
        q = si.decode(readout(ask=(1, 1, 2, 3, 0, 0), answers={0: DPS}))["questions"]
        self.assertEqual([v["result"] for v in q.values()], ["answered", "no answer", "not supported", "rejected", "not asked", "not asked"])

    def test_source_info(self):
        s = si.decode(readout(answers={0: DPS}))["questions"]["source_info"]
        self.assertEqual((s["max_w"], s["present_w"], s["reported_w"], s["port"]), (65, 45, 45, "managed"))
        self.assertEqual((s["dps"], s["max_pdp_w"], s["guaranteed_w"]), (True, 65.0, 45.0))
        self.assertEqual(s["raw"], DPS.hex())
        one = si.decode(readout(answers={0: bytes([100, 100, 100, 0x80])}))["questions"]["source_info"]
        self.assertEqual((one["port"], one["dps"], one["guaranteed_w"]), ("guaranteed", None, None))   # unknown, not "no"

    def test_status_and_alert(self):
        r = si.decode(readout(answers={1: bytes([45, 0x06, 0, 0x04, 0x04, 0x20, 0x01])}, alert=0x10, alerts=3))
        s = r["questions"]["status"]
        self.assertEqual((s["temp_c"], s["supply"], s["temperature"]), (45, "external AC", "warning"))
        self.assertEqual((s["events"], s["limited_by"], s["power_state"]), (["over temperature"], ["temperature"], "S0"))
        self.assertEqual((r["alerts"], r["last_alert"]), (3, ["operating condition"]))
        old = si.decode(readout(answers={1: bytes([0, 0, 0, 0, 0])}))["questions"]["status"]
        self.assertEqual((old["temp_c"], old["limited_by"]), (None, None))   # a short block does not say

    def test_battery_and_country(self):
        q = si.decode(readout(answers={2: bytes([0x17, 0x27, 0x34, 0x12, 0xD0, 0x02, 0xFF, 0xFF, 0]), 3: bytes([0, 0x06, 0x58, 0x02]),
                                       4: bytes([2, 0]) + b"CNDE", 5: b"CN\0\0" + bytes(range(12))}))["questions"]
        self.assertEqual((q["battery_cap"]["vid"], q["battery_cap"]["design_wh"], q["battery_cap"]["last_full_wh"]), (0x2717, 72.0, None))
        self.assertEqual((q["battery_status"]["state"], q["battery_status"]["charge_wh"]), ("discharging", 60.0))
        self.assertEqual(q["country_codes"]["codes"], ["CN", "DE"])
        self.assertEqual((q["country_info"]["code"], q["country_info"]["cut"]), ("CN", True))

    def test_short_reply(self):
        with self.assertRaises(ValueError):
            si.decode(bytes(si.SIZE - 1))

    def test_command(self):
        rec, calls = readout(ask=(1, 2, 0, 0, 0, 0), answers={0: DPS}), []
        run = iter([bytes([1, 1, 15, 1, 0, 6, 0, 0, 0]), bytes([2, 7, 15, 15, 0, 6, 7, 1, 1])])

        class Link:
            def call(self, cmd, payload=b""):
                calls.append(bytes(payload))
                body = rec[58 * payload[1]:58 * payload[1] + 58] if payload[0] == 9 else next(run)
                return kr.Response(cmd, 0, 0, body)
        out = kr.cmd_source_info(Link(), types.SimpleNamespace(read=False, wait=1), sleep=lambda s: None)
        self.assertEqual(calls, [bytes([9, 0]), bytes([9, 1])])
        self.assertNotIn("read", out)
        calls.clear()
        out = kr.cmd_source_info(Link(), types.SimpleNamespace(read=True, wait=1), sleep=lambda s: None)
        self.assertEqual(calls, [bytes([10, 15]), bytes([0]), bytes([9, 0]), bytes([9, 1])])
        text = kr.render("source-info", out)
        self.assertIn("read: done", text)
        self.assertIn("source info: answered max_w=65", text)
        self.assertIn("status: not supported", text)


if __name__ == "__main__":
    unittest.main()
