# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for the UFCS tuner / probe part of k2_remote (CMD_UFCS 0x52)."""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import k2_remote as kr


class FakeLink:
    """Answers CMD_UFCS from a canned blob and a RAM field array; records every request."""

    def __init__(self, blob=b""):
        self.blob = blob
        self.vals = [f[3] for f in kr.UFCS_FIELDS]
        self.sent = []

    def call(self, cmd, payload=b""):
        assert cmd == kr.CMD_UFCS
        self.sent.append(bytes(payload))
        op = payload[0]
        if op in (kr.UFCS_STATUS, kr.UFCS_RESET, kr.UFCS_PROBE, kr.UFCS_STOP):
            return type("R", (), {"payload": bytes([2, 4, 2, 0]) + len(self.blob).to_bytes(2, "little") + bytes([len(self.vals)])})()
        if op in (kr.UFCS_GET, kr.UFCS_SET):
            i = payload[1]
            if op == kr.UFCS_SET:
                self.vals[i] = int.from_bytes(payload[2:6], "little")
            _, lo, hi, de = kr.UFCS_FIELDS[i]
            return type("R", (), {"payload": bytes([i]) + b"".join(v.to_bytes(4, "little") for v in (self.vals[i], lo, hi, de))})()
        off = int.from_bytes(payload[1:3], "little")
        chunk = self.blob[off:off + kr.UFCS_CHUNK]
        return type("R", (), {"payload": off.to_bytes(2, "little") + len(self.blob).to_bytes(2, "little") + bytes([len(chunk)]) + chunk})()


def make_blob(events, **kw):
    log = b"".join(ms.to_bytes(2, "little") + bytes([k, len(d)]) + d for ms, k, d in events)
    h = bytearray(kr.UFCS_BLOB_HEADER)
    h[0], h[1], h[2], h[3] = 1, 2, kw.get("verdict", 3), 2
    h[4:6] = (989).to_bytes(2, "little", signed=True)
    h[14], h[15] = kw.get("tx", 5), 1
    h[16:18] = (sum(len(d) for _, k, d in events if k == 1)).to_bytes(2, "little")
    h[18:20] = kw.get("framing", 1).to_bytes(2, "little")
    h[26:28] = (5000).to_bytes(2, "little")
    h[34:36] = len(log).to_bytes(2, "little")
    return bytes(h) + log


class Sync(unittest.TestCase):
    def test_fields_match_firmware_table(self):
        src = (ROOT / "include/k2/fastcharge/ufcs_tune.hpp").read_text()
        rows = re.findall(r'\{"(\w+)",\s*(\d+),\s*(\d+),\s*(0x[0-9A-Fa-f]+|\d+)\}', src)
        fw = [(n, int(lo), int(hi), int(d, 0)) for n, lo, hi, d in rows]
        self.assertEqual(fw, kr.UFCS_FIELDS)


class Decode(unittest.TestCase):
    def test_blob_header_and_events(self):
        b = make_blob([(0, 0, bytes.fromhex("aa200806 95".replace(" ", ""))), (130, 1, b"\x00")])
        r = kr.decode_ufcs_blob(b)
        self.assertEqual((r["verdict"], r["class"], r["hs_us"]["rise1"]), ("garbage", "delayed", 989))
        self.assertEqual(r["errors"]["framing"], 1)
        self.assertEqual(r["events"], [{"ms": 0, "dir": "tx", "hex": "aa20080695"}, {"ms": 130, "dir": "rx", "hex": "00"}])

    def test_truncated_log_stops_at_a_whole_event(self):
        b = make_blob([(0, 0, b"\xaa\x20")])
        self.assertEqual(kr.decode_ufcs_blob(b[:-1])["events"], [])

    def test_short_blob_raises(self):
        with self.assertRaises(kr.FrameError):
            kr.decode_ufcs_blob(b"\x01\x02")


def info_reply(live, states, reasons=None, payloads=None):
    """The info op's reply: live, state[n], reason[n], len[n], the payloads in their slots."""
    n = len(kr.UFCS_ASKS)
    states = list(states) + [0] * (n - len(states))
    reasons = list(reasons or []) + [0] * (n - len(reasons or []))
    lens, raw = [0] * n, bytearray(30)
    for i, b in (payloads or {}).items():
        off, size = kr.UFCS_SLOTS[i]
        lens[i] = min(len(b), size)
        raw[off:off + lens[i]] = b[:size]
    return bytes([live] + states + reasons + lens) + bytes(raw)


class Info(unittest.TestCase):
    def test_every_field_of_an_answer(self):   # the same vectors as tests/test_ufcs.cpp
        p = info_reply(1, [2, 2, 2, 2], payloads={
            0: bytes([0, 3, 75, 0, 3, 0x84, 0, 0xFA]), 1: bytes([0x2C, 0x99, 0, 7, 1, 2, 3, 4]),
            2: bytes([0x12, 0x34, 0, 1, 0, 0xC8, 7, 0xD0, 1, 0xF4]), 3: bytes([0, 0, 1, 0x40])})
        r = kr.decode_ufcs_info(p)
        self.assertEqual(r["source_info"], {"status": "answered", "raw": "00034b00038400fa", "output_mv": 9000, "output_ma": 2500,
                                            "internal_temp_c": 25, "port_temp_c": None, "sink_info_period_ms": 300})
        self.assertEqual((r["device_info"]["vendor_id"], r["device_info"]["sw_version"]), (0x2C99, 0x0304))
        self.assertEqual((r["cable_info"]["impedance_mohm"], r["cable_info"]["max_mv"], r["cable_info"]["max_ma"]), (200, 20000, 5000))
        self.assertEqual(r["error_info"]["faults"], ["CC OVP", "D+ OVP"])

    def test_refused_silent_and_cut_are_told_apart(self):
        r = kr.decode_ufcs_info(info_reply(0, [3, 4, 1, 0], reasons=[2]))
        self.assertEqual(r["source_info"], {"status": "refused", "reason_code": 2, "reason": "not supported"})
        self.assertEqual([r[n]["status"] for n in kr.UFCS_ASKS[1:4]], ["no-answer", "cut", "not-asked"])
        self.assertEqual(kr.decode_ufcs_info(info_reply(1, [1]))["source_info"]["status"], "pending")
        text = kr.render_ufcs({"ufcs_info": r})
        self.assertIn("source_info: refused reason=not supported", text)

    def test_nothing_asked_and_another_charger_in_plain_words(self):
        text = lambda live, *s: kr.render_ufcs({"ufcs_info": kr.decode_ufcs_info(info_reply(live, list(s)))})
        self.assertIn("nothing asked yet", text(0))
        self.assertIn("answers of the last one", text(0, 4))
        self.assertEqual(text(2), "no UFCS session with this charger yet (the last one was with another charger, its answers are not shown)")
        self.assertIn("device_info: cut", text(0, 2, 6))
        self.assertIn("UFCS session running", text(1))

    def test_unknown_length_keeps_the_raw_bytes(self):
        r = kr.decode_ufcs_info(info_reply(1, [2], payloads={0: b"\x01\x02"}))
        self.assertEqual(r["source_info"], {"status": "answered", "raw": "0102"})

    def test_the_extra_questions(self):
        r = kr.decode_ufcs_info(info_reply(0, [2, 2, 2, 2, 5, 2]))
        self.assertEqual((r["config_watchdog"], r["verify_request"]), ({"status": "accepted"}, {"status": "answered"}))

    def test_more_asks_once_and_waits_for_the_rest(self):
        replies = [info_reply(1, [2, 2, 2, 2, 0, 0]), info_reply(1, [2, 2, 2, 2, 5, 5]), info_reply(1, [2, 2, 2, 2, 5, 2])]
        sent = []

        class Link:
            def call(self, cmd, payload=b"", **kw):
                sent.append(bytes(payload))
                return type("R", (), {"payload": replies[len(sent) - 1]})()

        self.assertEqual(kr.ufcs_info(Link(), ask=6)["verify_request"]["status"], "answered")
        self.assertEqual(sent, [bytes([7, 6]), bytes([7]), bytes([7])])
        replies[:] = [info_reply(1, [2, 1, 0, 0]), info_reply(1, [2, 4, 3, 4])]   # the four: done without the other two
        sent.clear()
        self.assertEqual(kr.ufcs_info(Link(), ask=kr.UFCS_ASKS_INFO)["error_info"]["status"], "no-answer")
        self.assertEqual(sent, [bytes([7, 4]), bytes([7])])
        sent.clear()
        replies[:] = [info_reply(1, [])]
        self.assertEqual(kr.ufcs_info(Link())["source_info"]["status"], "not-asked")   # a plain read sends nothing
        self.assertEqual(sent, [bytes([7])])

    def test_sync_with_the_firmware_header(self):
        src = (ROOT / "include/k2/fastcharge/ufcs.hpp").read_text()
        slots = re.findall(r"\{\d+, k(?:Ctl|Data)\w+, (?:kData\w+|0), (\d+), (\d+)\}", src)
        self.assertEqual([(int(a), int(b)) for a, b in slots], kr.UFCS_SLOTS)
        order = re.search(r"enum : int \{([^}]*)\}", src).group(1).replace(" ", "").split(",")
        self.assertEqual(order.index("kAsksInfo"), kr.UFCS_ASKS_INFO)


class Calls(unittest.TestCase):
    def test_set_sends_field_index_and_le_value(self):
        link = FakeLink()
        r = kr.ufcs_set(link, "baud", 57600)
        self.assertEqual(link.sent[0], bytes([kr.UFCS_SET, 13]) + (57600).to_bytes(4, "little"))
        self.assertEqual((r["field"], r["value"], r["default"]), ("baud", 57600, 115200))

    def test_unknown_field_exits(self):
        with self.assertRaises(SystemExit):
            kr.ufcs_set(FakeLink(), "nope", 1)

    def test_blob_is_read_in_chunks(self):
        blob = make_blob([(i, 1, bytes([i % 256] * 7)) for i in range(20)])
        link = FakeLink(blob)
        self.assertGreater(len(blob), kr.UFCS_CHUNK * 2)
        self.assertEqual(kr.ufcs_read_blob(link), blob)
        self.assertEqual(len(link.sent), -(-len(blob) // kr.UFCS_CHUNK))

    def test_status_names(self):
        s = kr.ufcs_status(FakeLink(b"x" * 10))
        self.assertEqual((s["state"], s["verdict"], s["class"], s["start"], s["blob_len"]), ("done", "answered", "delayed", "ok", 10))

    def test_render_result_lists_events(self):
        r = kr.decode_ufcs_blob(make_blob([(0, 0, b"\xaa"), (5, 1, b"\x00")]))
        text = kr.render_ufcs({"ufcs_result": r})
        self.assertIn("tx aa", text)
        self.assertIn("rx 00", text)


if __name__ == "__main__":
    unittest.main()
