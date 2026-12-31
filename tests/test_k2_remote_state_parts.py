# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""GET_STATE parts (session, diag, strip labels) as `k2_remote --json state` shows them.

The byte vectors are the same literals as tests/test_remote_proto.cpp (test_state_session_part), so both
ends of the wire stay pinned to the layout in include/k2/core/remote_proto.hpp.
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import k2_remote as kr

BASE = bytes([2, 2, 2, 4, 1, 2, 1, 1,
              0x20, 0x4E, 0, 0, 0x24, 0xFA, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0, 7, 0, 0, 0]) + bytes(29)

# Part 1, field by field (33 bytes): the same offsets the C++ test checks.
SESSION = bytes([0x02, 0x01, 0, 0,                # 258 mAh
                 0x04, 0x03, 0, 0,                # 772 s
                 1, 0x88, 0x13, 0x20, 0x4E, 0xB8, 0x0B,   # PD fixed, 5000 mA, 20000 mV, Type-C 3000 mA
                 4, 1, 3, 2, 1,                   # busy pd-hold, fc_release, direct receptacle, charger waiting, silent sink
                 0x54, 0x0B,                      # open CC 2900 mV
                 1, 10, 0xFF, 0xFF,               # depth 1, stack [connection]
                 0x05, 3, 7, 2, 0x14,            # sub 5 = Cable tab + popup, sel 3, count 7, window 10m, flags 0x14
                 2, 4])                           # PC link: host; the ring overlay aims at Link


# Part 2 (29 bytes): the same literal as test_state_diag_part in tests/test_remote_proto.cpp. The last three bytes are the
# HID-cable loop block (k2/core/loop_guard.hpp); a build before it answers the first 26.
DIAG = bytes([0x91, 0x04, 0x03, 0x02, 0x01, 5, 0, 0, 0, 0x0D, 0x0C, 0x0B, 0x0A, 0x2C, 0x01, 0, 0, 2, 0, 0, 0,
              17, 0, 0, 0, 1, 0x09, 0x02, 0x01])


# Part 3 (57 bytes): the same literal as test_state_keys_part in tests/test_remote_proto.cpp.
KEYS = bytes([0x12,
              66, 97, 99, 107, 0, 0, 0,   0, 0, 0, 0, 0, 0, 0,
              45, 0, 0, 0, 0, 0, 0,       80, 114, 101, 118, 0, 0, 0,
              82, 101, 115, 99, 97, 110, 0, 67, 104, 97, 114, 103, 101, 114,
              43, 0, 0, 0, 0, 0, 0,       78, 101, 120, 116, 0, 0, 0])

CALIBRATION = bytes([2,
                     0x00, 0x60, 0xF0, 0xFF,
                     0xCF, 0xFE, 0xFF, 0xFF,
                     0xA2, 0x4E, 0xFB, 0xFF])


def frame_ok(payload):
    return kr.Response(kr.CMD_GET_STATE, 1, 0, payload)


class FakeLink:
    """GET_STATE parts as a firmware answers them; `parts` maps part byte -> payload or a status to refuse with."""

    def __init__(self, parts):
        self.parts, self.sent, self.power = parts, [], None

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, bytes(payload)))
        if cmd == kr.CMD_GET_STATE:
            key = payload[0] if payload else 0
            v = self.parts.get(key, kr.STATUS_BAD_ARG)
            if isinstance(v, int):
                raise kr.RemoteError(v, cmd)
            return frame_ok(v)
        if cmd == kr.CMD_POWER and self.power is not None:
            return frame_ok(self.power)
        raise kr.RemoteError(kr.STATUS_UNKNOWN_CMD, cmd)      # no Apple read on this fake


def state_json(parts):
    a = kr.build_parser().parse_args(["--json", "state"])
    link = FakeLink(parts)
    return kr.COMMANDS["state"](link, a), link


class SessionDecode(unittest.TestCase):
    def test_fields(self):
        s = kr.decode_session(SESSION)
        self.assertEqual((s["mah"], s["elapsed_s"]), (258, 772))
        self.assertEqual(s["proto"], {"kind": "pd-fixed", "limit_ma": 5000, "max_mv": 20000})
        self.assertEqual(s["typec_ma"], 3000)
        self.assertEqual((s["busy"], s["fc_release"]), ("pd-hold", True))
        self.assertEqual((s["topology"], s["wait_kind"], s["pd_none_why"]),
                         ("direct-receptacle", "charger-waiting", "sink-silent-source-offered"))
        self.assertEqual(s["open_cc_mv"], 2900)
        self.assertEqual(s["ui"], {"stack": ["connection"], "tab": "cable", "popup": True, "details": False,
                                   "sel": 3, "count": 7})
        self.assertEqual(s["home_window"], "10m")
        self.assertEqual({k for k, v in s["flags"].items() if v}, {"em_scanning", "em_quiet"})
        self.assertEqual(s["pc_link"], "host")
        self.assertEqual(s["ring_target"], "link")

    def test_no_ring_overlay_and_old_firmware(self):
        self.assertIsNone(kr.decode_session(SESSION[:32] + b"\0")["ring_target"])
        self.assertIsNone(kr.decode_session(SESSION[:32])["ring_target"])   # a build before the byte

    def test_pc_link_names_and_old_firmware(self):
        p = bytearray(SESSION)
        for i, n in enumerate(["none", "power", "host", "shell"]):
            p[31] = i
            self.assertEqual(kr.decode_session(bytes(p))["pc_link"], n)
        self.assertEqual(kr.decode_session(SESSION[:31])["pc_link"], "none")   # a build before the byte

    def test_ring_view_flag(self):
        p = bytearray(SESSION)
        p[30] = 0x40                               # RingView only (bit 6)
        s = kr.decode_session(bytes(p))
        self.assertEqual({k for k, v in s["flags"].items() if v}, {"ring_view"})

    def test_sentinels_become_null(self):
        p = bytearray(SESSION)
        p[20:22] = b"\xFF\xFF"                  # open CC unknown
        p[27] = 0xFF                            # no list cursor
        s = kr.decode_session(bytes(p))
        self.assertIsNone(s["open_cc_mv"])
        self.assertIsNone(s["ui"]["sel"])

    def test_tab_is_only_for_connection(self):
        p = bytearray(SESSION)
        p[22:26] = bytes([2, 0, 1, 0xFF])       # stack [trigger, emarker]
        s = kr.decode_session(bytes(p))
        self.assertEqual(s["ui"]["stack"], ["trigger", "emarker"])
        self.assertIsNone(s["ui"]["tab"])
        p[22:26] = bytes([0, 0xFF, 0xFF, 0xFF])  # base page: empty stack
        self.assertEqual(kr.decode_session(bytes(p))["ui"]["stack"], [])

    def test_fc_label_names_a_live_vooc_session(self):
        # The firmware sends fastcharge::label(): Protocol::Svooc (18, fastcharge_classify.hpp) while a proven VOOC session
        # is live, where the passive verdict alone says USB DATA (22) or PD (21). The remote prints what Home shows.
        for raw, name in ((18, "SVOOC"), (22, "USB DATA"), (21, "PD")):
            p = bytearray(BASE)
            p[36] = raw
            self.assertEqual(kr.decode_state(bytes(p))["fc"], name)
        self.assertEqual(kr.FC_NAMES[18], "SVOOC")
        self.assertEqual(kr.SESSION_PROTO_KINDS[10], "svooc")      # the session proto block says it too (Home's source)

    def test_every_enum_has_a_name(self):
        # The widest value the firmware sends for each enum (include/k2/ui/ui_types.hpp and friends).
        self.assertEqual(len(kr.SESSION_PROTO_KINDS), 15)
        self.assertEqual(len(kr.SESSION_BUSY), 13)   # BusyWhy::PdSpec = 12 is the last (TwinRun = 9, PdStress = 10, LoopProbe = 11 stay)
        self.assertEqual(kr.SESSION_BUSY[9], "twin-run")
        self.assertEqual(kr.SESSION_BUSY[11], "loop-probe")
        self.assertEqual(kr.SESSION_BUSY[12], "pd-spec")
        self.assertEqual(len(kr.SESSION_TOPOLOGY), 4)
        self.assertEqual(len(kr.SESSION_WAIT_KIND), 4)
        self.assertEqual(len(kr.SESSION_PD_NONE_WHY), 3)
        self.assertEqual(kr.MENU_NAMES[10], "connection")     # Menu::Connection

    def test_truncated_payload_is_rejected(self):
        with self.assertRaises(kr.FrameError):
            kr.decode_session(SESSION[:30])


class DiagDecode(unittest.TestCase):
    def test_fields(self):
        d = kr.decode_diag(DIAG)
        self.assertEqual(d, {"fusb_id": 0x91, "pd_rx": 0x01020304, "usb_resets": 5, "usb_isrs": 0x0A0B0C0D,
                             "log_sent": 300, "log_dropped": 2, "poll_gap_max_ms": 17, "usb_configured": True,
                             "loop": {"locked": True, "reason": "certain", "host": True, "events": 0x0102}})

    def test_loop_block(self):
        # The HID-cable loop 5 V lock (k2/core/loop_guard.hpp): bits 1:0 the reason, bit 2 reserved (0), bit 3 a USB host.
        loop = lambda b: kr.decode_diag(DIAG[:26] + bytes([b, 3, 0]))["loop"]
        self.assertEqual(loop(0x00), {"locked": False, "reason": "none", "host": False, "events": 3})
        self.assertEqual(loop(0x04), {"locked": False, "reason": "none", "host": False, "events": 3})   # reserved bit ignored
        self.assertEqual(loop(0x02), {"locked": True, "reason": "suspected", "host": False, "events": 3})
        self.assertEqual(loop(0x08), {"locked": False, "reason": "none", "host": True, "events": 3})
        self.assertEqual(loop(0x03)["reason"], "reason 3")   # not defined: named, not guessed

    def test_older_firmware_has_no_loop_block(self):
        d = kr.decode_diag(DIAG[:26])
        self.assertNotIn("loop", d)
        self.assertTrue(d["usb_configured"])

    def test_fusb_block(self):
        # The FUSB302 error counts, the VCONN trips and the FUSB bus errors (encode_diag, 18 bytes after the loop block).
        blk = bytes([3, 0, 0x01, 0x02, 1, 0, 7, 0, 9, 0, 1, 0, 1, 2, 4, 0, 0x05, 0x01])
        d = kr.decode_diag(DIAG + blk)   # the 47-byte form: no bus timing
        self.assertEqual(d["pd_errors"], {"collisions": 3, "alerts": 0x0201, "rx_full": 1, "retry_fail": 7, "tx_timeout": 9,
                                          "vconn_ocp": 1, "vconn_ovrtemp": 0})
        self.assertEqual(d["vconn_fault"], "overcurrent")
        self.assertEqual(d["cable_read_fault"], "overtemp")
        self.assertEqual(d["i2c"], {"nacks": 4, "stretch_timeouts": 0x0105})
        for byte, name in ((0, "unchecked"), (1, "fast"), (2, "slow"), (7, "7")):   # the 48th byte: the bus timing
            self.assertEqual(kr.decode_diag(DIAG + blk + bytes([byte]))["i2c"]["speed"], name)
        d = kr.decode_diag(DIAG + blk + bytes([1, 0x03, 0x02]))   # the 50-byte form: + retried-and-failed NACKs
        self.assertEqual(d["i2c"], {"nacks": 4, "stretch_timeouts": 0x0105, "speed": "fast", "nack_fail": 0x0203})
        self.assertNotIn("i2c_ina", d)
        d = kr.decode_diag(DIAG + blk + bytes([1, 0x03, 0x02, 0x05, 0x04]))   # the 52-byte form: + Bus::Ina NACKs
        self.assertEqual(d["i2c_ina"], {"nacks": 0x0405})
        self.assertNotIn("i2c_ina", kr.decode_diag(DIAG + blk + bytes([1, 0x03, 0x02, 0x05])))   # a cut field is ignored
        self.assertNotIn("nack_fail", kr.decode_diag(DIAG + blk + bytes([1, 3]))["i2c"])   # a cut field is ignored
        self.assertNotIn("pd_errors", kr.decode_diag(DIAG))   # a build before the block
        self.assertEqual(kr.decode_diag(DIAG + blk[:13] + bytes([9]) + blk[14:])["cable_read_fault"], "9")   # unknown: named
        with self.assertRaises(kr.FrameError):
            kr.decode_diag(DIAG + blk[:-1])   # a cut block

    def test_truncated_payload_is_rejected(self):
        with self.assertRaises(kr.FrameError):
            kr.decode_diag(DIAG[:25])
        with self.assertRaises(kr.FrameError):
            kr.decode_diag(DIAG[:28])   # a cut loop block


class KeysDecode(unittest.TestCase):
    def test_fields(self):
        k = kr.decode_keys(KEYS)
        self.assertEqual(k, {"back": {"short": "Back", "long": "", "dim": False},
                             "minus": {"short": "-", "long": "Prev", "dim": True},
                             "ok": {"short": "Rescan", "long": "Charger", "dim": False},
                             "plus": {"short": "+", "long": "Next", "dim": False},
                             "hidden": True})

    def test_a_full_width_word_has_no_terminator(self):
        p = bytearray(KEYS)
        p[1:8] = b"Charger"                                    # all 7 bytes used, no NUL
        self.assertEqual(kr.decode_keys(bytes(p))["back"]["short"], "Charger")

    def test_truncated_payload_is_rejected(self):
        with self.assertRaises(kr.FrameError):
            kr.decode_keys(KEYS[:56])


class CalibrationDecode(unittest.TestCase):
    def test_fields(self):
        self.assertEqual(kr.decode_calibration(CALIBRATION),
                         {"status": "corrupt", "voltage_gain": -1_024_000,
                          "current_zero": -305, "current_gain": -307_550})

    def test_status_and_truncation(self):
        self.assertEqual(kr.decode_calibration(b"\x00" + b"\x00" * 12)["status"], "absent")
        self.assertEqual(kr.decode_calibration(b"\x01" + b"\x00" * 12)["status"], "ok")
        with self.assertRaises(kr.FrameError):
            kr.decode_calibration(CALIBRATION[:-1])
        with self.assertRaises(kr.FrameError):
            kr.decode_calibration(b"\x03" + b"\x00" * 12)


class StateJson(unittest.TestCase):
    def test_json_state_carries_the_keys_block(self):
        out, link = state_json({0: BASE, 1: SESSION, 2: DIAG, 3: KEYS, 4: CALIBRATION})
        self.assertEqual(out["keys"]["ok"]["long"], "Charger")
        self.assertEqual(out["diag"]["fusb_id"], 0x91)        # the earlier parts are still merged in
        self.assertIn((kr.CMD_GET_STATE, b"\x03"), link.sent)
        self.assertEqual(out["cal"]["status"], "corrupt")
        self.assertIn((kr.CMD_GET_STATE, b"\x04"), link.sent)

    def test_firmware_without_part_3_has_no_keys(self):
        out, _ = state_json({0: BASE, 1: SESSION, 2: DIAG})
        self.assertNotIn("keys", out)
        self.assertIn("diag", out)

    def test_old_firmware_refusing_part_3_by_length(self):
        out, _ = state_json({0: BASE, 1: SESSION, 2: DIAG, 3: kr.STATUS_BAD_LENGTH})
        self.assertNotIn("keys", out)

    def test_json_state_carries_the_diag_block(self):
        out, link = state_json({0: BASE, 1: SESSION, 2: DIAG})
        self.assertEqual(out["diag"]["fusb_id"], 0x91)
        self.assertEqual(out["diag"]["log_dropped"], 2)
        self.assertEqual(out["mah"], 258)                    # the session block is still merged in
        self.assertIn((kr.CMD_GET_STATE, b"\x02"), link.sent)

    def test_session_only_firmware_has_no_diag(self):
        out, _ = state_json({0: BASE, 1: SESSION})
        self.assertNotIn("diag", out)
        self.assertEqual(out["mah"], 258)

    def test_json_state_carries_the_session(self):
        out, link = state_json({0: BASE, 1: SESSION})
        self.assertEqual(out["page"], 2)                     # the base block is still there
        self.assertEqual(out["mah"], 258)
        self.assertEqual(out["proto"]["kind"], "pd-fixed")
        self.assertIn((kr.CMD_GET_STATE, b"\x01"), link.sent)

    def test_old_firmware_leaves_the_parts_out(self):
        for status in (kr.STATUS_BAD_LENGTH, kr.STATUS_BAD_ARG):
            out, _ = state_json({0: BASE, 1: status})
            self.assertEqual(out["page"], 2)
            self.assertNotIn("mah", out)
            self.assertNotIn("ui", out)

    def test_other_errors_are_not_swallowed(self):
        with self.assertRaises(kr.RemoteError):
            state_json({0: BASE, 1: kr.STATUS_BUSY})

    def test_plain_state_does_not_ask_for_parts(self):
        a = kr.build_parser().parse_args(["state"])
        link = FakeLink({0: BASE})
        out = kr.COMMANDS["state"](link, a)
        self.assertEqual(link.sent, [(kr.CMD_GET_STATE, b"")])
        self.assertNotIn("mah", out)

    def test_info_is_ping_plus_the_calibration_object(self):
        a = kr.build_parser().parse_args(["--json", "info"])
        link = FakeLink({4: CALIBRATION})
        ping = {"proto": 1, "uptime_ms": 0, "git": "abc", "version": "1.0", "hw": "Q6.03"}
        orig = kr.cmd_ping
        kr.cmd_ping = lambda _link, _a: dict(ping)
        try:
            out = kr.COMMANDS["info"](link, a)
        finally:
            kr.cmd_ping = orig
        self.assertEqual(out, {**ping, "cal": kr.decode_calibration(CALIBRATION)})
        self.assertEqual(link.sent, [(kr.CMD_GET_STATE, b"\x04"), (kr.CMD_POWER, b"")])   # older firmware: no power answer, no clock fields
        self.assertIn("\ncal ", kr.render("info", out))

    def test_info_reports_the_clock_source(self):
        a = kr.build_parser().parse_args(["--json", "info"])
        link = FakeLink({4: CALIBRATION})
        link.power = bytes(18) + bytes([2, 0x00, 0x30])
        orig = kr.cmd_ping
        kr.cmd_ping = lambda _link, _a: {"proto": 1, "uptime_ms": 0, "git": "abc", "version": "1.0", "hw": "Q6.03"}
        try:
            out = kr.COMMANDS["info"](link, a)
        finally:
            kr.cmd_ping = orig
        self.assertEqual((out["clock_src"], out["hext_wait"]), ("hick", 0x3000))
        self.assertIn("\nclock HICK fallback: no crystal", kr.render("info", out))


if __name__ == "__main__":
    unittest.main()
