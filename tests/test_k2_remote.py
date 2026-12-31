# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Unit tests for the k2_remote framing and payload decoders (no device needed).

The byte vectors are the same literals as tests/test_remote_proto.cpp, so both ends of the
protocol are pinned to the layout documented in include/k2/core/remote_proto.hpp.
"""
import os
import struct
import contextlib
import io
import sys
import types
import unittest
from unittest import mock
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import cxx_names
import k2_flasher
import k2_remote as kr


def rsp(cmd, seq, status, payload=b""):
    """A response frame as the firmware lays it out."""
    return (bytes([0xA6, 0x4B, cmd, seq, status, len(payload)]) + payload).ljust(64, b"\x00")


class CommandIds(unittest.TestCase):
    def test_ids_are_unique_and_match_the_firmware_table(self):
        ids = {n: v for n, v in vars(kr).items() if n.startswith("CMD_") and n != "CMD_SCREEN_DATA"
               and n != "CMD_RIPPLE_DATA" and isinstance(v, int)}
        self.assertEqual(len(set(ids.values())), len(ids), ids)
        self.assertEqual((kr.CMD_DEBUG_FAULT, kr.CMD_FC, kr.CMD_DFU_ENTER), (0x31, 0x32, 0x30))


class PackRequest(unittest.TestCase):
    def test_button_request_bytes(self):
        frame = kr.pack_request(kr.CMD_BUTTON, 7, bytes([2, 100, 0]))
        self.assertEqual(len(frame), 64)
        self.assertEqual(frame[:8], bytes([0xA5, 0x4B, 0x02, 0x07, 0x03, 2, 100, 0]))
        self.assertEqual(frame[8:], bytes(56))

    def test_empty_payload(self):
        frame = kr.pack_request(kr.CMD_PING, 255, b"")
        self.assertEqual(frame[:5], bytes([0xA5, 0x4B, 0x01, 0xFF, 0x00]))

    def test_oversize_payload_rejected(self):
        kr.pack_request(kr.CMD_PING, 0, bytes(59))
        with self.assertRaises(ValueError):
            kr.pack_request(kr.CMD_PING, 0, bytes(60))

    def test_seq_wraps_to_a_byte(self):
        self.assertEqual(kr.pack_request(kr.CMD_PING, 256, b"")[3], 0)

    def test_not_a_bootloader_frame(self):
        frame = kr.pack_request(kr.CMD_PING, 1, b"")
        self.assertEqual(frame[:2], b"\xA5\x4B")
        self.assertNotEqual(frame[:2], b"\xFF\x55")           # k2_flasher.build_frame magic
        self.assertNotEqual(frame[:2], k2_flasher.build_frame(1)[:2])


class DebugPdMsg(unittest.TestCase):
    def test_parse(self):
        sop, header, objects = kr.parse_pd_msg("4f10 01a000ff", "sop1")
        self.assertEqual((sop, header, objects), (1, b"\x4f\x10", b"\x01\xa0\x00\xff"))
        self.assertEqual(kr.parse_pd_msg("0x4f:10:01:a0:00:ff")[0], 0)

    def test_parse_errors(self):
        for bad in ("zz", "4f", "4f1001", "4f10"):
            with self.assertRaises(ValueError):
                kr.parse_pd_msg(bad)

    def test_parser_and_request(self):
        a = kr.build_parser().parse_args(["debug", "pd-msg", "4110", "--sop", "sop2"])
        self.assertEqual((a.debug_cmd, a.hex, a.sop), ("pd-msg", "4110", "sop2"))
        frame = kr.pack_request(kr.CMD_DEBUG_PD_MSG, 3, bytes([2]) + b"\x41\x00")
        self.assertEqual(frame[:8], bytes([0xA5, 0x4B, 0x23, 0x03, 0x03, 2, 0x41, 0x00]))


class DebugPdos(unittest.TestCase):
    def test_request_bytes(self):
        frame = kr.pack_request(kr.CMD_DEBUG_PDOS, 2, bytes([7]))
        self.assertEqual(frame[:6], bytes([0xA5, 0x4B, 0x20, 0x02, 0x01, 7]))

    def test_parser(self):
        a = kr.build_parser().parse_args(["debug", "pdos", "--fake", "11"])
        self.assertEqual((a.command, a.debug_cmd, a.fake), ("debug", "pdos", 11))
        for bad in ("12", "-1"):
            with self.assertRaises(SystemExit):
                kr.build_parser().parse_args(["debug", "pdos", "--fake", bad])

    def test_command_sends_count(self):
        sent = []

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, payload))

        a = kr.build_parser().parse_args(["debug", "pdos", "--fake", "5"])
        self.assertEqual(kr.COMMANDS["debug"](Link(), a), {"fake_pdos": 5})
        self.assertEqual(sent, [(kr.CMD_DEBUG_PDOS, bytes([5]))])
        self.assertIn("5", kr.render("debug", {"fake_pdos": 5}))
        self.assertIn("off", kr.render("debug", {"fake_pdos": 0}))


class ParseResponse(unittest.TestCase):
    def test_valid(self):
        r = kr.parse_response(rsp(2, 9, 0, bytes([2, 100, 0])))
        self.assertEqual((r.cmd, r.seq, r.status), (2, 9, 0))
        self.assertEqual(r.payload, bytes([2, 100, 0]))

    def test_error_status(self):
        r = kr.parse_response(rsp(2, 3, 3))
        self.assertEqual(r.status, kr.STATUS_BAD_ARG)
        self.assertEqual(r.payload, b"")

    def test_log_text_is_not_a_response(self):
        text = b"[SYS] Heartbeat: up=2s presses=0 page=0\n".ljust(64, b"\x00")
        self.assertFalse(kr.is_response(text))
        with self.assertRaises(kr.FrameError):
            kr.parse_response(text)

    def test_wrong_length_rejected(self):
        with self.assertRaises(kr.FrameError):
            kr.parse_response(rsp(1, 1, 0)[:10])

    def test_payload_length_beyond_frame_rejected(self):
        bad = bytearray(rsp(1, 1, 0))
        bad[5] = 59
        with self.assertRaises(kr.FrameError):
            kr.parse_response(bytes(bad))

    def test_bootloader_frame_is_recognised(self):
        boot = k2_flasher.build_frame(2)                    # what the bootloader answers with
        self.assertTrue(kr.is_bootloader_frame(boot))
        self.assertFalse(kr.is_response(boot))
        self.assertFalse(kr.is_bootloader_frame(rsp(1, 1, 0)))


class FlasherMonitorFilter(unittest.TestCase):
    def test_responses_are_not_log_reports(self):
        self.assertFalse(k2_flasher.is_log_report(rsp(1, 1, 0)))
        self.assertTrue(k2_flasher.is_log_report(b"[BOOT] hello\n".ljust(64, b"\x00")))

    def test_empty_and_zero_reports_are_not_logs(self):
        self.assertFalse(k2_flasher.is_log_report(b""))
        self.assertFalse(k2_flasher.is_log_report(bytes(64)))


class Decoders(unittest.TestCase):
    def test_ping(self):
        payload = (bytes([1, 0x04, 0x03, 0x02, 0x01]) + b"abc1234".ljust(24, b"\x00") + b"1.0")
        self.assertEqual(kr.decode_ping(payload),
                         {"proto": 1, "uptime_ms": 0x01020304, "git": "abc1234", "version": "1.0"})

    def test_ping_new_firmware_full_version_and_raw_git(self):
        # `version` is the one version string, `git` the raw describe (24 bytes, full: no NUL in the field)
        payload = (bytes([1, 0, 0, 0, 0]) + b"v1.0-435-g26b245ac-dirty" + b"1.0.0-435-26b245ac-dirty")
        self.assertEqual(kr.decode_ping(payload),
                         {"proto": 1, "uptime_ms": 0, "git": "v1.0-435-g26b245ac-dirty", "version": "1.0.0-435-26b245ac-dirty"})

    def test_ping_old_firmware_still_reads(self):
        # firmware before the version string: version "1.0", git is the bare hash
        payload = bytes([1, 0, 0, 0, 0]) + b"26b245ac".ljust(24, b"\x00") + b"1.0"
        r = kr.decode_ping(payload)
        self.assertEqual((r["version"], r["git"]), ("1.0", "26b245ac"))

    def test_ping_hardware_parts(self):
        self.assertEqual(kr.decode_ping_hw(bytes([0x11, 2, 3, 1])),
                         {"hw": "Q6.03", "accel": "SC7A20", "monitor": "INA226", "minor": "03"})
        self.assertEqual(kr.decode_ping_hw(bytes([0x33, 3, 0xFF, 0]))["hw"], "N7.--")

    def test_ping_hardware_part_carries_the_serial(self):
        # appended to the 4 hardware bytes (u32 LE): older clients read the 4, older firmware sends only them
        r = kr.decode_ping_hw(bytes([0x11, 2, 3, 1, 0x38, 0x31, 0xD1, 0x4E]))
        self.assertEqual((r["hw"], r["serial"]), ("Q6.03", "4ED13138"))
        self.assertEqual(kr.decode_ping_hw(bytes([0x11, 2, 3, 1, 9, 0, 0, 0]))["serial"], "00000009")
        self.assertNotIn("serial", kr.decode_ping_hw(bytes([0x11, 2, 3, 1])))

    def test_ping_and_info_text_show_the_serial(self):
        r = {"proto": 1, "uptime_ms": 0, "git": "abc", "version": "1.0", "hw": "Q6.03", "serial": "4ED13138"}
        for name in ("ping", "info"):
            self.assertEqual(kr.render(name, r), "K2 firmware 1.0 HW Q6.03 serial 4ED13138 git abc proto 1 uptime 0.0 s")

    def test_ping_text_shows_the_full_version(self):
        r = {"proto": 1, "uptime_ms": 2000, "git": "v1.0-435-g26b245ac", "version": "1.0.0-435-26b245ac"}
        self.assertEqual(kr.render("ping", r), "K2 firmware 1.0.0-435-26b245ac git v1.0-435-g26b245ac proto 1 uptime 2.0 s")

    def test_ping_text_shows_hardware_revision(self):
        r = {"proto": 1, "uptime_ms": 0, "git": "abc", "version": "1.0", "hw": "Q6.03",
             "accel": "SC7A20", "monitor": "INA226", "minor": "03"}
        self.assertEqual(kr.render("info", r), "K2 firmware 1.0 HW Q6.03 git abc proto 1 uptime 0.0 s")

    def test_ping_keeps_a_dirty_hash(self):
        payload = bytes([1, 0, 0, 0, 0]) + b"cef22c4-dirty".ljust(24, b"\x00") + b"1.0"
        self.assertEqual(kr.decode_ping(payload)["git"], "cef22c4-dirty")

    def test_state(self):
        payload = bytes([2, 2, 2, 4, 1, 2, 1, 1,
                         0x20, 0x4E, 0, 0, 0x24, 0xFA, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0, 7, 0, 0, 0])
        s = kr.decode_state(payload)
        self.assertEqual(s["page"], 2)
        self.assertEqual(s["page_name"], "chargertest")
        self.assertEqual(s["active_cc"], 2)
        self.assertEqual(s["spec_rev"], "PD3.x")
        self.assertEqual(s["num_pdos"], 4)
        self.assertEqual(s["chip"], "INA226")
        self.assertTrue(s["pm_online"])
        self.assertTrue(s["log_on"])
        self.assertEqual((s["vbus_mv"], s["current_ma"], s["power_mw"], s["energy_mwh"]),
                         (20000, -1500, 74565, 7))
        self.assertEqual(s["direction"], "down")

    def test_state_link_fields(self):
        base = bytes([1, 2, 2, 4, 1, 2, 1, 1,
                      0x20, 0x4E, 0, 0, 0x24, 0xFA, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0, 7, 0, 0, 0])
        base += bytes(17)  # fields up to the link block (zero filled)
        base = base[:40] + bytes([1 | 4 | 8 | 16]) + (83).to_bytes(4, "little") + (7).to_bytes(4, "little")
        s = kr.decode_state(base)
        self.assertTrue(s["stale"] and s["inline"] and s["cable_stale"] and s["cable_scanned"])
        self.assertFalse(s["waiting"])
        self.assertEqual((s["age_s"], s["cable_age_s"]), (83, 7))
        self.assertIn("LAST, 1m 23s ago", kr.render("state", s))

    def test_state_crossed_cc_flags(self):
        base = bytes(40)
        s = kr.decode_state(base + bytes([0]) + bytes(8))
        self.assertFalse(s["crossed"] or s["flip_hint"])
        s = kr.decode_state(base + bytes([32]) + bytes(8))        # kLinkCrossed
        self.assertTrue(s["crossed"])
        self.assertFalse(s["flip_hint"])
        s = kr.decode_state(base + bytes([64]) + bytes(8))        # kLinkFlipHint
        self.assertTrue(s["flip_hint"])
        self.assertFalse(s["crossed"])

    def test_state_survey(self):
        base = bytes(54)
        self.assertNotIn("survey", kr.decode_state(base))          # a build before the survey bytes
        s = kr.decode_state(base + bytes([1, 3, 7]))
        self.assertEqual(s["survey"], {"running": True, "due": False, "resolved": 3, "planned": 7})
        self.assertFalse(kr.decode_state(base + bytes([0, 7, 7]))["survey"]["running"])
        self.assertTrue(kr.decode_state(base + bytes([2, 0, 0]))["survey"]["due"])   # the attach's auto read is owed

    def test_state_no_pd_flag(self):
        base = bytes(40)
        s = kr.decode_state(base + bytes([0]) + bytes(8))
        self.assertFalse(s["no_pd"])
        s = kr.decode_state(base + bytes([128]) + bytes(8))       # kLinkNoPd: settled "no PD this attach"
        self.assertTrue(s["no_pd"])
        self.assertFalse(s["crossed"] or s["flip_hint"] or s["inline"])
        s = kr.decode_state(base + bytes([32 | 64]) + bytes(8))   # the neighbours do not leak into bit 7
        self.assertFalse(s["no_pd"])

    def test_state_reset_cause(self):
        base = bytes(40) + bytes([0]) + bytes(8)            # 49 B: everything up to the link block
        self.assertNotIn("reset_cause", kr.decode_state(base))   # older firmware: field absent
        por_pin = kr.decode_state(base + ((1 << 27) | (1 << 26)).to_bytes(4, "little"))
        self.assertEqual(por_pin["reset_flags"], (1 << 27) | (1 << 26))
        self.assertEqual(por_pin["reset_cause"], "POR")      # power-on also sets PIN; the name picks POR
        self.assertEqual(kr.decode_state(base + (1 << 26).to_bytes(4, "little"))["reset_cause"], "PIN")
        self.assertEqual(kr.decode_state(base + ((1 << 29) | (1 << 26)).to_bytes(4, "little"))["reset_cause"], "IWDG")
        self.assertEqual(kr.decode_state(base + (1 << 28).to_bytes(4, "little"))["reset_cause"], "SW")
        self.assertEqual(kr.decode_state(base + bytes(4))["reset_cause"], "none")
        self.assertIn("reset_cause: POR", kr.render("state", por_pin))

    def test_ago_suffix_only_when_stale(self):
        self.assertEqual(kr._ago({"stale": False, "age_s": 5}), "")
        self.assertEqual(kr._ago({"stale": True, "age_s": 5}), " (LAST, 5s ago)")
        self.assertEqual(kr._ago({"stale": True, "age_s": 3700}), " (LAST, 1h 01m ago)")

    def test_debug_detach_attach(self):
        sent = []

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, payload))

        for word, val in (("detach", 0), ("attach", 1), ("vbus-glitch", 2)):
            a = kr.build_parser().parse_args(["debug", word])
            kr.COMMANDS["debug"](Link(), a)
            self.assertEqual(sent[-1], (kr.CMD_DEBUG_LINK, bytes([val])))

    def test_debug_mcu_temp(self):
        sent = []

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, payload[:1]))

        for word, deci in (("80", 800), ("71.5", 715), ("-40", -400), ("off", -32768)):
            a = kr.build_parser().parse_args(["debug", "mcu-temp", word])
            r = kr.COMMANDS["debug"](Link(), a)
            self.assertEqual(sent[-1], (kr.CMD_DEBUG_LINK, bytes([3]) + deci.to_bytes(2, "little", signed=True)))
            self.assertIn("mcu_temp", kr.render("debug", r).replace("-", "_"))
        for bad in ("151", "-41", "nan", "inf", "hot"):
            with self.assertRaises(SystemExit):
                kr.build_parser().parse_args(["debug", "mcu-temp", bad])

    def test_debug_epr_info_and_lcd(self):
        sent = []
        replies = {
            kr.CMD_DEBUG_EPR_INFO: bytes([1, 0, 2, 9]) + b"\0" * 28 + (0xA0000000).to_bytes(4, "little")
                                   + (0xCAFEF00D).to_bytes(4, "little"),
            kr.CMD_DEBUG_LCD: bytes([3]) + (1234).to_bytes(4, "little") + (0).to_bytes(4, "little"),
        }

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, replies[cmd]))

        a = kr.build_parser().parse_args(["debug", "epr-info", "force"])
        r = kr.COMMANDS["debug"](Link(), a)
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_EPR_INFO, bytes([2])))
        self.assertEqual(r["epr_info"]["state"], "got")
        self.assertEqual(r["epr_info"]["epr_pdos"], ["8:0xA0000000", "9:0xCAFEF00D"])
        # every raw word by position, zero (padding) ones included
        self.assertEqual(len(r["epr_info"]["words"]), 9)
        self.assertEqual(r["epr_info"]["words"][6], "7:0x00000000 (empty)")
        self.assertEqual(r["epr_info"]["words"][8], "9:0xCAFEF00D")
        self.assertIn("state=got", kr.render("debug", r))
        r = kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "lcd"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, b""))
        self.assertEqual(r["lcd"], {"dma": "ok", "transfers": 1234, "stalls": 0})
        self.assertEqual(kr.decode_lcd(bytes([1]) + bytes(8))["dma"], "stalled")
        self.assertEqual(kr.decode_lcd(bytes(9))["dma"], "disabled")
        # A newer firmware appends the paint totals since boot: pixels, ms inside lcd stream calls, ms inside fs flash writes.
        full = bytes([3]) + (1234).to_bytes(4, "little") + (0).to_bytes(4, "little") \
            + (987654).to_bytes(4, "little") + (1500).to_bytes(4, "little") + (42).to_bytes(4, "little")
        d = kr.decode_lcd(full)
        self.assertEqual(d["dma"], "ok")
        self.assertEqual(d["paint_px"], 987654)
        self.assertEqual(d["paint_ms"], 1500)
        self.assertEqual(d["fs_ms"], 42)
        # The old 9-byte reply stays readable and carries no paint keys.
        self.assertNotIn("paint_px", kr.decode_lcd(bytes(9)))
        # The divider byte comes last; a 21-byte reply (before the lab switch) carries no spi_div.
        self.assertNotIn("spi_div", d)
        self.assertEqual(kr.decode_lcd(full + bytes([4]))["spi_div"], 4)
        self.assertEqual(kr.decode_lcd(full + bytes([8]))["spi_div"], 8)
        self.assertIn("spi_div=4", kr.render("debug", {"lcd": kr.decode_lcd(full + bytes([4]))}))
        self.assertIn("paint_px=987654", kr.render("debug", {"lcd": d}))
        # The run's worst blocked-paint window (u16 ms) rides behind the divider; shorter replies carry no blocked_ms.
        self.assertNotIn("blocked_ms", kr.decode_lcd(full + bytes([4])))
        r = kr.decode_lcd(full + bytes([8]) + (3100).to_bytes(2, "little"))
        self.assertEqual(r["spi_div"], 8)
        self.assertEqual(r["blocked_ms"], 3100)
        self.assertEqual(kr.decode_lcd(full + bytes([8, 0, 0]))["blocked_ms"], 0)
        self.assertIn("blocked_ms=3100", kr.render("debug", {"lcd": r}))
        # Newer firmware appends the flash store totals (cycle counter), then the interrupts-during-wait switch and the bank.
        self.assertNotIn("erases", r)
        tail = b"".join(v.to_bytes(4, "little") for v in (3, 180, 66051, 700, 21, 9000))
        f = kr.decode_lcd(full + bytes([4, 0, 0]) + tail)
        self.assertEqual((f["erases"], f["erase_ms"], f["erase_max_us"]), (3, 180, 66051))
        self.assertEqual((f["prog_hw"], f["prog_ms"], f["prog_max_us"]), (700, 21, 9000))
        self.assertNotIn("bank", f)
        f = kr.decode_lcd(full + bytes([4, 0, 0]) + tail + bytes([3, 2]))
        self.assertEqual((f["irq_wait"], f["bank"]), (3, 2))
        self.assertNotIn("lost_ms", f)
        f = kr.decode_lcd(full + bytes([4, 0, 0]) + tail + bytes([3, 2]) + (59).to_bytes(4, "little"))
        self.assertEqual(f["lost_ms"], 59)
        self.assertNotIn("prog_words", f)
        self.assertIn("erase_max_us=66051", kr.render("debug", {"lcd": f}))
        f = kr.decode_lcd(full + bytes([4, 0, 0]) + tail + bytes([3, 2]) + (59).to_bytes(4, "little") + (128).to_bytes(4, "little"))
        self.assertEqual(f["prog_words"], 128)

    def test_debug_flash(self):
        sent = []

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                return types.SimpleNamespace(payload=bytes([2, 0, 0, 5, 1]) + (15000).to_bytes(4, "little")
                                             + (61234).to_bytes(4, "little") + (61).to_bytes(4, "little")
                                             + (256).to_bytes(2, "little") + (0).to_bytes(2, "little"))
        r = kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "bench-half", "--confirm"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 2, 1])))
        f = r["flash"]
        self.assertEqual((f["op"], f["err"], f["flash"], f["sector"], f["irq_wait"]), ("bench-half", "ok", "ok", 5, 1))
        self.assertEqual((f["prog_us"], f["erase_us"], f["lost_ms"], f["units"], f["bad"]), (15000, 61234, 61, 256, 0))
        self.assertNotIn("wait_spins", f)
        self.assertIn("erase_us=61234", kr.render("debug", r))
        f = kr.decode_flash(bytes([2, 0, 0, 5, 3]) + bytes(12) + bytes(4) + (70000).to_bytes(4, "little"))
        self.assertEqual(f["wait_spins"], 70000)
        kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "reset"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 0, 0])))
        kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "bench-word"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 3, 0])))
        kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "irq", "both"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 1, 3])))
        kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "irq", "erase"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 1, 1])))
        kr.COMMANDS["debug"](Link(), kr.build_parser().parse_args(["debug", "flash", "irq", "off"]))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([3, 1, 0])))
        # Refusals say why: no confirm, or a test / stepped write running.
        self.assertIn("add --confirm", str(kr.RemoteError(kr.STATUS_NEED_CONFIRM, kr.CMD_DEBUG_LCD)))
        self.assertIn("flash bench refused", str(kr.RemoteError(kr.STATUS_BUSY, kr.CMD_DEBUG_LCD)))
        # The shipping image has neither experiment (K2_DIAG_CMDS=0): the answer names the build that does.
        for cmd in (kr.CMD_DEBUG_LCD, kr.CMD_DEBUG_CC_PROBE):
            self.assertIn("K2_DIAG_CMDS=1", str(kr.RemoteError(kr.STATUS_UNKNOWN_CMD, cmd)))

    def test_debug_loop(self):
        # DebugLcd op 1 [1, page, flags]: elapsed u32, pass gap max u16 + 8 buckets, PD service gap max u16 + 8 buckets,
        # the asked page's longest pass (page u8, us u32, px u32), the longest pass on any page.
        def u16s(v):
            return b"".join(x.to_bytes(2, "little") for x in v)
        reply = (60000).to_bytes(4, "little") + u16s([151]) + u16s([5000, 9, 8, 7, 6, 5, 0, 40]) \
            + u16s([30]) + u16s([5000, 9, 8, 300, 6, 5, 0, 0]) \
            + bytes([1]) + (47000).to_bytes(4, "little") + (87024).to_bytes(4, "little") \
            + bytes([0]) + (214500).to_bytes(4, "little") + (115200).to_bytes(4, "little")
        self.assertEqual(len(reply), 58)
        over = [0] * 33
        over[5], over[30] = 216, 1
        stages = bytes([5]) + (42000).to_bytes(4, "little") + (3).to_bytes(4, "little") + bytes([33] + over)
        sent = []

        class Link:
            timeout_s = 1.0
            old = False

            def call(self, cmd, payload=b""):
                sent.append((cmd, payload))
                if payload[:1] == b"\x02":
                    if self.old:
                        raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
                    return kr.parse_response(rsp(cmd, 1, 0, stages))
                return kr.parse_response(rsp(cmd, 1, 0, reply))

        a = kr.build_parser().parse_args(["debug", "loop", "--page", "1", "--reset"])
        r = kr.COMMANDS["debug"](Link(), a)
        self.assertEqual(sent[-2], (kr.CMD_DEBUG_LCD, bytes([1, 1, 1])))
        self.assertEqual(sent[-1], (kr.CMD_DEBUG_LCD, bytes([2, 0, 1])))
        d = r["loop"]
        self.assertEqual(d["elapsed_ms"], 60000)
        self.assertEqual(d["loop_max_ms"], 151)
        self.assertEqual(d["loop_hist"], {"<=1": 5000, "<=2": 9, "<=5": 8, "<=10": 7, "<=20": 6, "<=50": 5, "<=100": 0, ">100": 40})
        self.assertEqual(d["svc_max_ms"], 30)
        self.assertEqual(d["svc_hist"]["<=10"], 300)
        self.assertEqual((d["page"], d["page_ms"], d["page_px"]), (1, 47.0, 87024))
        self.assertEqual((d["worst_page"], d["worst_ms"], d["worst_px"]), (0, 214.5, 115200))
        self.assertEqual(d["over_20ms"], 45)   # passes longer than one slow-task period
        self.assertEqual((d["worst_stage"], d["worst_stage_ms"], d["stalls_since_boot"]), ("remote", 42.0, 3))
        self.assertEqual(d["stage_over_20ms"], {"remote": 216, "ui": 1})
        a = kr.build_parser().parse_args(["debug", "loop"])
        kr.COMMANDS["debug"](Link(), a)
        self.assertEqual(sent[-2][1], bytes([1, 0, 0]))   # page 0 (Home), no reset
        self.assertIn("loop_max_ms=151", kr.render("debug", r))
        self.assertIn("worst_stage=remote", kr.render("debug", r))
        self.assertIn("stage_over_20ms=remote:216,ui:1", kr.render("debug", r))
        old = Link()
        old.old = True
        r = kr.COMMANDS["debug"](old, a)   # firmware without op 2: the loop counters alone
        self.assertNotIn("worst_stage", r["loop"])
        self.assertNotIn("busy_pct", kr.COMMANDS["debug"](Link(), a)["loop"])   # firmware before the sleep meter
        stages += (45000).to_bytes(4, "little")
        d = kr.COMMANDS["debug"](Link(), a)["loop"]
        self.assertEqual((d["idle_ms"], d["busy_pct"]), (45000, 25.0))   # 45 s asleep of 60
        with self.assertRaises(Exception):
            kr.decode_stages(stages[:9])
        with self.assertRaises(Exception):
            kr.decode_loop(reply[:57])

    def test_debug_cc_probe(self):
        sent = []
        # snapshot: flags=restored, n=2, sw0=0x03, sw1=0x00, pc=7, modes=0x333
        reply = bytes([2, 2, 0x03, 0x00, 7]) + (0x333).to_bytes(2, "little")
        reply += (1000).to_bytes(4, "little") + (2048).to_bytes(2, "little") + (0xFFFF).to_bytes(2, "little") \
            + (0).to_bytes(2, "little") + bytes([0x21, 0x80])
        reply += (500000).to_bytes(4, "little") + (100).to_bytes(2, "little") + (4095).to_bytes(2, "little") \
            + (0xFFFF).to_bytes(2, "little") + bytes([0, 0])

        class Link:
            timeout_s = 1.0

            def call(self, cmd, payload=b""):
                sent.append((cmd, payload, self.timeout_s))
                return kr.parse_response(rsp(cmd, 1, 0, reply))

        link = Link()
        a = kr.build_parser().parse_args(["debug", "cc-probe", "--sw0", "28", "--pc", "0", "--ms", "500"])
        r = kr.COMMANDS["debug"](link, a)
        self.assertEqual(sent[-1][:2], (kr.CMD_DEBUG_CC_PROBE, bytes([0x28, 0]) + (500).to_bytes(2, "little")))
        self.assertGreaterEqual(sent[-1][2], 2.5)   # the K2 blocks for the hold
        self.assertEqual(link.timeout_s, 1.0)       # restored
        p = r["cc_probe"]
        self.assertTrue(p["restored"])
        self.assertFalse(p["aborted"])
        self.assertEqual(p["snapshot"], {"sw0": "0x03", "sw1": "0x00", "pc": 7, "modes": "0x333"})
        self.assertEqual(len(p["samples"]), 2)
        s0, s1 = p["samples"]
        self.assertEqual((s0["t_us"], s0["cc1_raw"], s0["cc1_mv"], s0["cc2_raw"], s0["vbus_mv"]), (1000, 2048, 1650, None, 0))
        self.assertEqual((s0["meas_cc1"]["bc_lvl"], s0["meas_cc1"]["comp"], s0["meas_cc2"]["vbusok"]), (1, True, True))
        self.assertEqual((s1["cc2_raw"], s1["cc2_mv"], s1["vbus_mv"]), (4095, 3299, None))
        text = kr.render("debug", r)
        self.assertIn("restored", text)
        self.assertIn("500.000 ms", text)
        # modes are appended when given
        a = kr.build_parser().parse_args(["debug", "cc-probe", "--sw0", "0", "--pc", "7", "--ms", "10", "--modes", "333"])
        kr.COMMANDS["debug"](link, a)
        self.assertEqual(sent[-1][1], bytes([0, 7]) + (10).to_bytes(2, "little") + (0x333).to_bytes(2, "little"))
        # hold time outside 10..5000 and pc above 7 are refused by the parser
        for bad in (["--ms", "9"], ["--ms", "5001"], ["--pc", "8"]):
            args = ["debug", "cc-probe", "--sw0", "0", "--pc", "0", "--ms", "100"]
            args[args.index(bad[0]) + 1] = bad[1]
            with self.assertRaises(SystemExit):
                with contextlib.redirect_stderr(io.StringIO()):
                    kr.build_parser().parse_args(args)

    def test_emarker_probe(self):
        sent = []
        # refusal 0, flags=restored, n=9, sw0=0, sw1=0x20, pc=6, vconn_pc=0, vbus_max=3 mV, then 9 raw cc1/cc2 pairs
        raws = [(8, 2100), (8, 2101), (8, 2099),      # idle: the CC2 bias
                (3560, 2100), (3561, 2101), (3562, 2100),   # VCONN on CC1: bare line
                (8, 2100), (8, 2101), (8, 2102)]
        reply = bytes([0, 2, 9, 0, 0x20, 6, 0]) + (3).to_bytes(2, "little") + b"".join(
            a.to_bytes(2, "little") + b.to_bytes(2, "little") for a, b in raws)

        class Link:
            timeout_s = 1.0

            def call(self, cmd, payload=b""):
                sent.append((cmd, payload, self.timeout_s))
                return kr.parse_response(rsp(cmd, 1, 0, reply))

        link = Link()
        a = kr.build_parser().parse_args(["emarker", "probe"])
        r = kr.COMMANDS["emarker"](link, a)
        self.assertEqual(sent[-1][:2], (kr.CMD_EMARKER_PROBE, b""))
        self.assertGreaterEqual(sent[-1][2], 2.0)   # the K2 blocks for the ~330 ms plan
        self.assertEqual(link.timeout_s, 1.0)       # restored
        p = r["ra_probe"]
        self.assertTrue(p["restored"])
        self.assertFalse(p["aborted"])
        self.assertEqual(p["snapshot"], {"sw0": "0x00", "sw1": "0x20", "pc": 6})
        self.assertEqual((p["vconn_pc"], p["vbus_max_mv"]), (0, 3))
        self.assertEqual(len(p["samples"]), 9)
        s0, s3 = p["samples"][0], p["samples"][3]
        self.assertEqual((s0["phase"], s0["t_ms"], s0["cc1_raw"], s0["cc2_raw"], s0["cc2_mv"]), ("idle", 2, 8, 2100, 1691))
        self.assertEqual((s3["phase"], s3["t_ms"], s3["cc1_mv"]), ("vconn_cc1", 2, 2868))
        self.assertEqual(p["samples"][8]["phase"], "vconn_cc2")
        self.assertEqual(p["samples"][8]["t_ms"], 100)
        text = kr.render("emarker", r)
        self.assertIn("restored", text)
        self.assertIn("vconn_cc1", text)
        # the optional argument: PC14/15 closed for the VCONN phases
        a = kr.build_parser().parse_args(["emarker", "probe", "--vconn-pc", "6"])
        kr.COMMANDS["emarker"](link, a)
        self.assertEqual(sent[-1][1], bytes([6]))
        with self.assertRaises(SystemExit):
            with contextlib.redirect_stderr(io.StringIO()):
                kr.build_parser().parse_args(["emarker", "probe", "--vconn-pc", "8"])
        # no reading is None, a short frame is a protocol error
        reply = bytes([0, 0, 1, 0, 0, 6, 0]) + (3).to_bytes(2, "little") + (0xFFFF).to_bytes(2, "little") + (5).to_bytes(2, "little")
        s = kr.COMMANDS["emarker"](link, kr.build_parser().parse_args(["emarker", "probe"]))["ra_probe"]["samples"][0]
        self.assertEqual((s["cc1_raw"], s["cc1_mv"], s["cc2_raw"]), (None, None, 5))
        reply = bytes([0, 2, 9, 0, 0x20, 6, 0, 3])
        with self.assertRaises(kr.FrameError):
            kr.COMMANDS["emarker"](link, kr.build_parser().parse_args(["emarker", "probe"]))

    def test_emarker_probe_refusals_name_their_reason(self):
        for code, word in ((1, "inline"), (2, "contract"), (3, "Rd"), (6, "VBUS reading"), (7, "VBUS is 1 V or more"),
                           (9, "source level")):
            e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_EMARKER_PROBE, bytes([code]))
            self.assertIn(word, str(e))
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_EMARKER_PROBE, bytes([2]))
        self.assertIn("PC13", str(e))
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_EMARKER_PROBE, b"")
        self.assertIn("not passive", str(e))

    def test_pd_request_busy_names_the_gate_once(self):
        # 2026-11-15 UGREEN QA: "busy (busy (identify running))" for a request refused while the previous one was in flight.
        for why, word in ((1, "protocol scan"), (2, "legacy"), (3, "identify"), (4, "probe"), (5, "re-announcing"),
                          (6, "in flight")):
            text = str(kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_REQUEST, bytes([kr.PD_ERR_BUSY, why])))
            self.assertIn(word, text)
            self.assertEqual(text.count("busy"), 1, text)
        # an older firmware (one byte) and the other PD commands: the status name only, never "busy (busy)"
        for cmd in (kr.CMD_PD_REQUEST, kr.CMD_PD_RESET, kr.CMD_PD_RELEASE, kr.CMD_PD_ATTACH):
            self.assertEqual(str(kr.RemoteError(kr.STATUS_BUSY, cmd, bytes([kr.PD_ERR_BUSY]))), f"command {cmd} failed: busy")
        # a non-busy refusal still carries its pd::Err text
        self.assertIn("live sink", str(kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_REQUEST, bytes([kr.PD_ERR_INLINE]))))

    def test_busy_why_names_match_the_firmware(self):
        import re
        hdr = cxx_names.read(ROOT / "include/k2/pd/pd_sink.hpp")
        enum = re.search(r"enum class BusyWhy[^{]*\{([^}]*)\}", hdr).group(1).split(",")
        src = re.sub(r'K2_P\(\s*("(?:[^"\\]|\\.)*")\s*\)', r"\1", cxx_names.read(ROOT / "src/pd/pd_sink.cpp"))   # names may be K2_P-packed
        body = src[src.index("const char* busy_why_name"):]
        body = body[:body.index('return "?";')]
        self.assertEqual(re.findall(r'return "((?:[^"\\]|\\.)*)";', body), kr.BUSY_WHYS)
        self.assertEqual(len(enum), len(kr.BUSY_WHYS))

    def test_direction_and_magnitude_readout(self):
        def st(ma, mw):
            return {"vbus_mv": 20000, "current_ma": ma, "power_mw": mw, "energy_mwh": 1,
                    "page_name": "home", "direction": kr.direction_of(ma)}
        self.assertEqual(kr.direction_of(1500), "up")
        self.assertEqual(kr.direction_of(-1500), "down")
        self.assertEqual(kr.direction_of(0), "idle")
        for ma, mw in ((-1500, -30000), (-2, 0), (1500, 30000), (0, 0)):
            self.assertNotIn("-", kr.fmt_readout(st(ma, mw)).split(" mWh")[0])
        self.assertIn("down", kr.fmt_readout(st(-1500, -30000)))
        self.assertIn("idle", kr.fmt_readout(st(0, 0)))

    def test_pdo_fixed(self):
        payload = bytes([1, 2, 2, 0, 1, 0x2C, 0x91, 0x01, 0x00, 0x88, 0x13, 0x88, 0x13,
                         0xB8, 0x0B, 0x98, 0x3A, 0, 0])
        head, pdo = kr.decode_pdo(payload)   # older firmware: no tail
        self.assertEqual(head, {"valid": True, "spec_rev": "PD3.x", "num_pdos": 2, "index": 0,
                                "pdp_w": None, "pdp_src": None, "epr_pdp_w": None, "raw_header": None})
        self.assertEqual(pdo, {"type": "fixed", "raw": 0x0001912C, "min_mv": 5000, "max_mv": 5000,
                               "max_ma": 3000, "max_mw": 15000})

    def test_pdo_header_only(self):
        head, pdo = kr.decode_pdo(bytes([0, 0, 0, 0]))
        self.assertFalse(head["valid"])
        self.assertIsNone(pdo)

    def test_pdo_tail(self):   # 1.4: pdp_w pdp_src epr_pdp_w raw_header after the PDO record, or after the head when there is none
        payload = bytes([1, 2, 2, 0, 1, 0x2C, 0x91, 0x01, 0x00, 0x88, 0x13, 0x88, 0x13,
                         0xB8, 0x0B, 0x98, 0x3A, 0, 0, 65, 1, 0, 0xA1, 0x21])
        head, pdo = kr.decode_pdo(payload)
        self.assertEqual((head["pdp_w"], head["pdp_src"], head["epr_pdp_w"], head["raw_header"]), (65, "sce", 0, 0x21A1))
        self.assertEqual(pdo["max_mw"], 15000)
        head, pdo = kr.decode_pdo(bytes([1, 2, 0, 0, 45, 2, 0, 0x61, 0x11]))
        self.assertIsNone(pdo)
        self.assertEqual((head["pdp_w"], head["pdp_src"], head["raw_header"]), (45, "derived", 0x1161))

    def test_transcap_status_tag(self):   # 26 bytes from older firmware, 38 with the tag
        base = bytes([3, 7, 0, 0x40, 0x06, 5]) + bytes(20)
        r = kr.decode_transcap_status(base)
        self.assertEqual((r["state"], r["reason"], r["samples"], r["seq"], r["tool"]), ("frozen", "voltage", 1600, None, None))
        import struct
        tag = struct.pack("<IHHBHB", 0x1234, 6, 9, 2, 9000, 1 | 4 | 8)
        r = kr.decode_transcap_status(base + tag)
        self.assertEqual((r["run_id"], r["step"], r["seq"], r["pos"], r["mv"]), (0x1234, 6, 9, 2, 9000))
        self.assertEqual((r["tool"], r["hold"], r["early"], r["pass_row"]), ("charger-test", True, True, None))
        r = kr.decode_transcap_status(base + struct.pack("<IHHBHB", 77, 0x8003, 10, 4, 11000, 2))
        self.assertEqual((r["tool"], r["pass_row"], r["step"] & 0x7FFF), ("pd-spec", True, 3))

    def test_emarker(self):
        part0 = (bytes([1, 1, 0xAC, 0x05, 0x34, 0x12, 0x44, 0x33, 0x22, 0x11, 2, 3, 5, 50, 240, 0, 2])
                 + b"Apple\x00USB4")
        part1 = bytes([0xDD, 0xCC, 0xBB, 0xAA, 0x04, 0x03, 0x02, 0x01])
        e = kr.decode_emarker(part0, part1)
        self.assertEqual(e["vid"], 0x05AC)
        self.assertEqual(e["pid"], 0x1234)
        self.assertEqual(e["xid"], 0x11223344)
        self.assertEqual((e["max_current_a"], e["max_voltage_v"], e["max_power_w"]), (5, 50, 240))
        self.assertEqual((e["vendor"], e["speed"]), ("Apple", "USB4"))
        self.assertTrue(e["active"])
        self.assertEqual(e["vdos"], [0xAABBCCDD, 0x01020304])
        self.assertNotIn("sop", e)

    def test_emarker_vid_0_prints_no_zero_ids(self):
        part0 = bytes([1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 5, 20, 100, 0, 0]) + b"Unknown\x00USB2.0"
        e = kr.decode_emarker(part0)
        text = kr.render("emarker", e)
        self.assertIn("vid=none pid=none", text)
        self.assertNotIn("0x0000", text)
        self.assertNotIn("Unknown", text)
        self.assertEqual(e["vid"], 0)   # --json keeps what the cable said

    def test_emarker_detail_and_identity(self):
        part0 = bytes([1, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0, 0, 2, 3, 5, 50, 240, 0, 0]) + b"Apple\x00USB4"
        p2 = bytes([1, 2, 1, 3, 3, 0x8C, 60, 70, 2, 2])
        e = kr.decode_emarker(part0, b"", p2)
        self.assertEqual((e["sop"], e["pd_rev"], e["vdo_version"]), ("SOP'", "3.x", 1))
        self.assertEqual(e["latency"], "20-30 ns (~3 m)")
        self.assertTrue(e["epr_cable"] and e["vdo2_valid"] and e["thunderbolt"])
        self.assertFalse(e["usb4"] or e["optical"])
        self.assertEqual((e["max_temp_c"], e["shutdown_temp_c"], e["usb_lanes"]), (60, 70, 2))
        self.assertIn("Thunderbolt", kr.render("emarker", e))
        pid = (bytes([5, 1, 0xAC, 0x05, 0x34, 0x12, 0x00, 0x01, 2, 0x01, 0xFF, 0x87, 0x80])
               + b"Apple\x00iPad")
        i = kr.decode_identity(pid)
        self.assertEqual((i["vid"], i["pid"], i["bcd"]), (0x05AC, 0x1234, 0x0100))
        self.assertEqual(i["svids"], [0xFF01, 0x8087])
        self.assertEqual((i["vendor"], i["model"]), ("Apple", "iPad"))
        self.assertTrue(i["epr"] and i["cuktech"] and not i["xiaomi"])
        self.assertIn("iPad", kr.render("identity", i))
        self.assertNotIn("login", kr.render("identity", i))

    def test_identity_vendor_login(self):
        # flags bits 4..7 = pd::vauth::End; the rating rides the model field when no model is known
        i = kr.decode_identity(bytes([0x50, 0, 0, 0, 0, 0, 0, 0, 1, 0xB8, 0x22]) + b"\x00068A")
        self.assertEqual((i["login"], i["model"], i["xiaomi"]), ("refused", "068A", False))
        text = kr.render("identity", i)
        self.assertIn("charger rating: 068A", text)
        self.assertIn("vendor login: refused", text)
        for code, why in ((9, "not asked, the K2 runs on this charger"), (10, "not asked, it dropped the link on this before")):
            i = kr.decode_identity(bytes([code << 4, 0, 0, 0, 0, 0, 0, 0, 1, 0xB8, 0x22]) + b"\x00")
            self.assertIn(f"vendor login: {why}", kr.render("identity", i))

    def test_placeholder_vid_prints_no_ids(self):
        for vid in (0, 0xFFFF):
            zero = "0000:0000" if vid == 0 else "FFFF:FFFF"
            i = {"valid": True, "vid": vid, "pid": vid, "bcd": 0x100, "vendor": "", "model": "", "svids": [], "epr": False,
                 "epr_partial": False, "cuktech": False, "xiaomi": False, "usb": None}
            text = kr.render("identity", i)
            self.assertIn("source vid=none pid=none", text)
            twin = {"seq": 1, "name": "Phone", "vid": vid, "pid": vid, "pdos": [], "epr": [], "bytes": 10,
                    "request": False, "declared": False, "observed": False}
            text = kr.render("twin", {"twin": "list", "list": [twin]})
            self.assertNotIn(zero, text)
            text = kr.render("cards", {"cards": "set-id", "no": 3, "card": {"name": "x", "vid": vid, "pid": vid}})
            self.assertEqual(text, "card 3 charger id none (x)")
            text = kr.render("cards", {"cards": "list", "list": [{"no": 1, "name": "x", "fp": "00", "vid": vid, "pid": vid, "runs": 1,
                                                                 "pass": 0, "fail": 0, "skip": 0, "state": "ok"}]})
            self.assertNotIn(zero, text)

    PART0 = bytes([1, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0, 0, 2, 3, 5, 50, 240, 0, 0]) + b"Apple\x00USB4"
    P2_OLD = bytes([1, 2, 1, 3, 3, 0x8C, 60, 70, 2, 2])

    def test_emarker_answered_baseus(self):
        # Orientation B, PD 3.x header, SVDM 1.0, second attempt: the 100 W cable that answers only that.
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([2, 2, 1, 2]))
        self.assertEqual((e["orientation"], e["header_rev"], e["svdm"], e["attempt"]), ("B", "PD 3.x", "1.0", 2))
        self.assertEqual((e["max_temp_c"], e["usb_lanes"]), (60, 2))   # the old part-2 fields are unchanged
        self.assertIn("answered: orientation B (CC2 BMC, CC1 VCONN), PD 3.x header, SVDM 1.0, attempt 2",
                      kr.render("emarker", e))

    def test_emarker_answered_cuktech_first_attempt(self):
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([1, 2, 2, 1]))
        self.assertEqual((e["orientation"], e["header_rev"], e["svdm"], e["attempt"]), ("A", "PD 3.x", "2.0", 1))
        self.assertIn("answered: orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 2.0, attempt 1",
                      kr.render("emarker", e))

    def test_emarker_answered_pd2_row(self):
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([1, 1, 1, 3]))
        self.assertEqual((e["header_rev"], e["svdm"], e["attempt"]), ("PD 2.0", "1.0", 3))
        self.assertIn("PD 2.0 header, SVDM 1.0, attempt 3", kr.render("emarker", e))

    def test_emarker_answered_old_firmware_and_none(self):
        # A 10-byte part 2 (firmware before the tail): the fields decode, as null, and no answered line is printed.
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD)
        for k in ("orientation", "header_rev", "svdm", "attempt"):
            self.assertIn(k, e)
            self.assertIsNone(e[k])
        self.assertNotIn("answered:", kr.render("emarker", e))
        # A 14-byte part 2 with nothing answered (a sniffed cable): the same.
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes(4))
        self.assertIsNone(e["orientation"])
        self.assertNotIn("answered:", kr.render("emarker", e))
        # Without part 2 at all nothing changes (no detail keys).
        self.assertNotIn("orientation", kr.decode_emarker(self.PART0, b""))

    def test_emarker_read_mode_attached_and_alone(self):
        # The 16-byte part 2: the answered tail, then [read mode (1 alone, 2 attached), query variants acknowledged].
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([2, 2, 1, 2, 2, 1]))
        self.assertEqual((e["read_mode"], e["attached"], e["acks"]), ("attached", True, 1))
        self.assertIn("read: source attached (Rd kept), 1 variant(s) acknowledged", kr.render("emarker", e))
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([1, 2, 2, 1, 1, 0]))
        self.assertEqual((e["read_mode"], e["attached"], e["acks"]), ("alone", False, 0))
        self.assertIn("read: cable alone", kr.render("emarker", e))
        # Nothing answered, the chip acknowledged with the source attached: the silent-with-source fact.
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + bytes([0, 0, 0, 0, 2, 1]))
        self.assertEqual((e["attached"], e["acks"]), (True, 1))
        self.assertIn("acked, no answer", kr.render("emarker", e))

    def test_emarker_pull_down_verdict_and_its_text(self):
        # The 17-byte part 2: the read tail, then the Ra probe's verdict (0 not probed, 1 none, 2 CC1, 3 CC2, 4 unclear).
        tail = bytes([0, 0, 0, 0, 1, 1])            # nothing answered, read alone, the chip acknowledged one variant
        for code, name in ((0, "not-probed"), (1, "none"), (2, "cc1"), (3, "cc2"), (4, "unclear")):
            e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([code]))
            self.assertEqual(e["pull_down"], name)
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([3]))
        self.assertIn("no answer, but a chip's pull-down is on CC2: read this cable with the charger attached, "
                      "or try its other end", kr.render("emarker", e))
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([2]))
        self.assertIn("pull-down is on CC1", kr.render("emarker", e))
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([1]))
        self.assertIn("no chip found", kr.render("emarker", e))
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([4]))
        self.assertIn("pull-down unclear", kr.render("emarker", e))
        self.assertNotIn("read this cable", kr.render("emarker", e))
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([0]))
        self.assertNotIn("pull-down", kr.render("emarker", e))
        self.assertNotIn("no chip found", kr.render("emarker", e))
        # A value this tool does not know is shown as a number, never dropped.
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD + tail + bytes([9]))
        self.assertEqual(e["pull_down"], "9")

    def test_emarker_pull_down_unknown_on_older_firmware(self):
        for p2 in (self.P2_OLD, self.P2_OLD + bytes(4), self.P2_OLD + bytes([0, 0, 0, 0, 2, 1])):
            e = kr.decode_emarker(self.PART0, b"", p2)
            self.assertIn("pull_down", e)
            self.assertIsNone(e["pull_down"])
            self.assertNotIn("pull-down", kr.render("emarker", e))

    def test_emarker_read_mode_unknown_on_older_firmware(self):
        for p2 in (self.P2_OLD, self.P2_OLD + bytes([2, 2, 1, 2]), self.P2_OLD + bytes([0, 0, 0, 0, 0, 0])):
            e = kr.decode_emarker(self.PART0, b"", p2)
            self.assertIn("attached", e)
            self.assertIsNone(e["attached"])
            self.assertNotIn("read:", kr.render("emarker", e))

    # Parts 3 and 4: the full read. SOP' answered SVIDs 0x8087 (TBT3 active 10/20G retimer) and 0xFF01 (DP UHBR20 optical,
    # pins C and D) plus one unknown SVID that did not answer Discover Modes; SOP'' answered identity and no SVIDs.
    P3 = (bytes([1, 1, 3, 0b011]) + (0x8087).to_bytes(2, "little") + (0x02430003).to_bytes(4, "little")
          + (0xFF01).to_bytes(2, "little") + (0x3000_0C0C).to_bytes(4, "little")
          + (0x1234).to_bytes(2, "little") + bytes(4))
    P4 = bytes([1, 2]) + (0xAAAAAAAA).to_bytes(4, "little") + (0xBBBBBBBB).to_bytes(4, "little") + bytes([1, 0, 0])

    def test_cable_full_decoded(self):
        f = kr.decode_emarker(self.PART0, b"", self.P2_OLD, self.P3, self.P4)["full"]
        s = f["sop1"]["svids"]
        self.assertTrue(f["sop1"]["svids_ack"])
        self.assertEqual([e["svid"] for e in s], [0x8087, 0xFF01, 0x1234])
        self.assertEqual((s[0]["name"], s[1]["name"], s[2]["name"]), ("tbt3", "dp", None))
        self.assertEqual(s[0]["tbt"], {"tbt_mode": True, "speed": "10/20G", "rounded": False, "optical": False,
                                       "retimer": True, "uni_training": False, "active": True})
        self.assertEqual(s[1]["dp"], {"rate": "UHBR20", "cable": "optical", "pins": "CD"})
        self.assertFalse(s[2]["mode_answered"])
        self.assertNotIn("tbt", s[2])
        self.assertEqual((f["sop2"]["id_ack"], f["sop2"]["id_vdos"]), (True, [0xAAAAAAAA, 0xBBBBBBBB]))
        self.assertEqual(f["sop2"]["svids"], [])
        self.assertTrue(f["sop2"]["svids_ack"])

    def test_cable_full_absent(self):
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD, bytes(4), bytes(5))
        self.assertNotIn("full", e)                       # no read ran on this cable
        self.assertNotIn("full", kr.decode_emarker(self.PART0, b"", self.P2_OLD))   # older firmware: parts unknown
        e = kr.decode_emarker(self.PART0, b"", self.P2_OLD, self.P3)       # part 4 missing: SOP' only
        self.assertIn("sop1", e["full"])
        self.assertNotIn("sop2", e["full"])

    def test_cable_full_short_frames(self):
        with self.assertRaises(kr.FrameError):
            kr.decode_emarker(self.PART0, b"", self.P2_OLD, self.P3[:10])
        with self.assertRaises(kr.FrameError):
            kr.decode_emarker(self.PART0, b"", self.P2_OLD, self.P3, self.P4[:6])

    def test_cable_full_text(self):
        t = kr.render("emarker", kr.decode_emarker(self.PART0, b"", self.P2_OLD, self.P3, self.P4))
        self.assertIn("SOP' tbt3: 10/20G active retimer", t)
        self.assertIn("SOP' dp: UHBR20 optical pins CD", t)
        self.assertIn("SOP' 0x1234: no mode reply", t)
        self.assertIn("SOP'' identity: answered, 2 VDOs", t)

    def test_active_extra(self):
        # VDO 2: U3 power code 2 (bits 14:12), hub hops 1, USB 2.0 and USB 3.2 present, optical + retimer (v1.3), asym.
        v = 2 << 12 | 1 << 6 | 1 << 10 | 1 << 9 | 1 << 1
        x = kr.decode_active_extra(v, True)
        self.assertEqual((x["u3_power_text"], x["hub_hops"], x["asym"]), ("1-5mW", 1, True))
        self.assertTrue(x["optical"] and x["retimer"] and x["usb2"] and x["usb32"])
        y = kr.decode_active_extra(v, False)
        self.assertFalse(y["optical"] or y["retimer"])
        self.assertEqual(kr.decode_active_extra(7 << 12, True)["u3_power_text"], "?")


def rle_runs(px):
    """Reference encoder: runs only (valid RLE565)."""
    out, i = bytearray(), 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 128:
            j += 1
        out += bytes([j - i - 1, px[i] & 0xFF, px[i] >> 8])
        i = j
    return bytes(out)


class UsbLinkDetail(unittest.TestCase):
    """usblink / identity: the mode and product VDOs, and the one verdict per link. The words are what a Thunderbolt 3 dock sent."""
    SUMMARY = bytes([4, 0, 2, 2, 0, 0x10, 0x27, 0, 0]) + b"USB 3.2 Gen2 10G (adv)"
    DOCK = struct.pack("<4B5I", 5, 5, 1 | 4 << 2, 3, 0x00000001, 0x00003C46, 0, 0, 0)

    def link(self, detail=None):
        summary, detail = self.SUMMARY, self.DOCK if detail is None else detail

        class Link:
            def call(self, cmd, payload=b""):
                if cmd == kr.CMD_USB_LINK and payload == b"\x01":
                    if not detail:
                        raise kr.RemoteError(3, cmd)   # BadLength: firmware before the detail block
                    return kr.parse_response(rsp(cmd, 1, 0, detail))
                assert cmd == kr.CMD_USB_LINK and payload == b"", (cmd, payload)
                return kr.parse_response(rsp(cmd, 1, 0, summary))

        return Link()

    def test_dock_read(self):
        r = kr.cmd_usblink(self.link(), None)
        self.assertEqual(r["partner_tbt"], "Thunderbolt 3, mode read")
        self.assertEqual(r["partner_dp"], "DisplayPort source, pins CDEF, mode read")
        self.assertEqual(r["cable_allows"], "Thunderbolt 3 at 40G")
        d = r["detail"]
        self.assertEqual((d["tbt_seen"], d["dp_seen"], d["cable_tbt_gbps"]), ("read", "read", 40))
        self.assertEqual(d["tbt_mode"], {"raw": "0x00000001", "adapter": "legacy", "intel_specific": False,
                                         "vendor_b0": False, "vendor_b1": False})
        self.assertEqual(d["dp_mode"], {"raw": "0x00003C46", "role": "source", "pins": "CDEF", "receptacle": True,
                                        "signalling": "HBR3"})
        self.assertIsNone(d["ufp_vdo"])
        text = kr.render("usblink", r)
        self.assertEqual(text.splitlines()[0].split()[0], "ok")
        for s in ("text=USB 3.2 Gen2 10G (adv)", "Thunderbolt 3, mode read: adapter legacy",
                  "DisplayPort source, pins CDEF, mode read: HBR3, receptacle", "cable allows: Thunderbolt 3 at 40G"):
            self.assertIn(s, text)

    def test_outcomes_without_a_mode(self):
        for seen, want in ((1, "Thunderbolt listed"), (2, "Thunderbolt listed, Discover Modes NAK"),
                           (3, "Thunderbolt listed, Discover Modes BUSY"), (4, "Thunderbolt listed, no reply to Discover Modes")):
            r = kr.cmd_usblink(self.link(struct.pack("<4B5I", seen, 0, 0, 1, 0, 0, 0, 0, 0)), None)
            self.assertEqual(r["partner_tbt"], want)
            self.assertNotIn("partner_dp", r)
            self.assertEqual(r["cable_allows"], "not read")
            self.assertIsNone(r["detail"]["tbt_mode"])

    def test_entered_and_class_words(self):
        r = kr.cmd_usblink(self.link(struct.pack("<4B5I", 6, 6, 1 | 1 << 2, 3, 0, 0, 0, 0, 0)), None)
        self.assertEqual(r["partner_tbt"], "Thunderbolt 3, entered on the wire")
        self.assertEqual(r["partner_dp"], "DisplayPort, entered on the wire")
        self.assertEqual(r["cable_allows"], "Thunderbolt speed not stated")

    def test_vdos(self):
        d = kr.decode_usb_detail(struct.pack("<4B5I", 5, 0, 1 | 3 << 2 | 2, 1, 0x84010001, 0, 0x02EA0001,
                                             0x6B80000B, 0x45800000))
        self.assertEqual(d["tbt_mode"]["adapter"], "TBT3")
        self.assertEqual((d["tbt_mode"]["intel_specific"], d["tbt_mode"]["vendor_b1"]), (True, True))
        self.assertEqual(d["cable"], {"active": True, "speed_code": 3})
        self.assertEqual((d["cable_tbt_mode"]["speed"], d["cable_tbt_mode"]["retimer"], d["cable_tbt_mode"]["active"]),
                         ("10G", True, True))
        self.assertEqual(d["cable_tbt_gbps"], 20)
        self.assertEqual(d["ufp_vdo"], {"raw": "0x6B80000B", "device": ["USB2", "billboard", "USB4"],
                                        "alt_modes": ["TBT3"], "speed_code": 3})
        self.assertEqual(d["dfp_vdo"], {"raw": "0x45800000", "host": ["USB2", "USB4"]})

    def test_older_firmware_keeps_the_summary(self):
        r = kr.cmd_usblink(self.link(detail=b""), None)
        self.assertEqual(r["text"], "USB 3.2 Gen2 10G (adv)")
        self.assertNotIn("detail", r)
        self.assertNotIn("partner_tbt", r)


class Screenshot(unittest.TestCase):
    def setUp(self):
        # a K2 on this desk must not turn the fake-transport tests into CDC ones
        self._port = kr.find_cdc_port
        kr.find_cdc_port = lambda: None
        self.addCleanup(setattr, kr, "find_cdc_port", self._port)

    def test_old_firmware_rejects_the_cdc_option(self):
        # BadLength to the option byte: ask again without it and stream over HID
        calls = []

        class Link:
            tap = None

            def call(self, cmd, payload=b""):
                calls.append(payload)
                if payload:
                    raise kr.RemoteError(kr.STATUS_BAD_LENGTH, cmd)
                return kr.Response(cmd, 1, 0, bytes([240, 0, 240, 0, 4, 60, 1]))

            def read_stream(self, seq):
                raise kr.RemoteTimeout("end of test")
        cdc = kr.CdcStream.__new__(kr.CdcStream)
        with self.assertRaises(kr.RemoteTimeout):
            kr._receive_screenshot(Link(), types.SimpleNamespace(debug=False), print, cdc)
        self.assertEqual(calls, [bytes([kr.SHOT_OPT_CDC | kr.SHOT_OPT_CDC_PACKED]), b""])

    def test_cdc_stream_resyncs_on_text_and_false_magic(self):
        r, w = os.pipe()
        cdc = kr.CdcStream.__new__(kr.CdcStream)
        cdc.fd, cdc.buf = r, bytearray()
        good = rsp(kr.CMD_SCREEN_DATA, 3, 0, bytes([1, 1, 7, 8]))
        os.write(w, b"shell text\r\n" + kr.RSP_MAGIC + b"\xff" + b"junk" + good + good)
        self.assertEqual(cdc.read_frame(0.5), good)
        self.assertEqual(cdc.read_frame(0.5), good)
        self.assertIsNone(cdc.read_frame(0.05))
        os.close(r)
        os.close(w)

    def test_cdc_bulk_resyncs_on_text_and_false_magic(self):
        r, w = os.pipe()
        cdc = kr.CdcStream.__new__(kr.CdcStream)
        cdc.fd, cdc.buf = r, bytearray()

        def chunk(seq, strip, flags, payload):
            return kr.SHOT_BULK_MAGIC + bytes([seq, strip, flags]) + len(payload).to_bytes(2, "little") + payload

        class Link:
            tap = None

            def call(self, cmd, payload=b""):
                self.got = payload
                # 1-row test geometry: 2 strips would exceed height, so use 240 strips? Wait: decode_screen_info enforces rows*strips==240
                return kr.Response(cmd, 5, 0, bytes([240, 0, 240, 0, 120, 2, 1, kr.SHOT_VIA_CDC_BULK]))

        # Strip 0 split into 2 chunks, strip 1 split into 2 chunks; each strip has 240*120 = 28800 px = 225 * 128-px runs.
        half = bytes([127, 0x34, 0x12]) * 112
        rest0 = bytes([127, 0x34, 0x12]) * 113
        half1 = bytes([127, 0x00, 0x00]) * 112
        rest1 = bytes([127, 0x00, 0x00]) * 113
        false_bad_flags = kr.SHOT_BULK_MAGIC + bytes([5, 0, 0x04, 1, 0]) + b"\x00"
        false_nonzero_abort = kr.SHOT_BULK_MAGIC + bytes([5, 0, kr.SHOT_FLAG_ABORT, 1, 0]) + b"\x00"
        wrong_seq = chunk(4, 0, kr.SHOT_FLAG_LAST, b"\x00\x00\x00")
        stream = (
            b"log line\r\n" + false_bad_flags + false_nonzero_abort + wrong_seq
            + chunk(5, 0, 0, half) + chunk(5, 0, kr.SHOT_FLAG_LAST, rest0)
            + b"mid-text" + chunk(5, 1, 0, half1) + chunk(5, 1, kr.SHOT_FLAG_LAST, rest1)
        )
        os.write(w, stream)
        os.close(w)
        link = Link()
        info, strips, total, _ = kr._receive_screenshot(link, types.SimpleNamespace(debug=False), print, cdc)
        os.close(r)
        self.assertEqual(link.got, bytes([kr.SHOT_OPT_CDC | kr.SHOT_OPT_CDC_PACKED]))
        self.assertEqual(info["transport"], kr.SHOT_VIA_CDC_BULK)
        self.assertEqual(len(strips[0]), 240 * 120)
        self.assertTrue(all(px == 0x1234 for px in strips[0]))
        self.assertTrue(all(px == 0x0000 for px in strips[1]))
        self.assertEqual(total, len(half) + len(rest0) + len(half1) + len(rest1))

    def test_decode_runs_and_literals(self):
        data = bytes([0x02, 0x34, 0x12, 0x81, 0x01, 0x00, 0x02, 0x00])
        self.assertEqual(kr.rle565_decode(data, 5), [0x1234] * 3 + [1, 2])

    def test_decode_matches_firmware_vector(self):
        # Same bytes tests/test_capture.cpp produces for 100 equal pixels.
        self.assertEqual(kr.rle565_decode(bytes([99, 5, 0]), 100), [5] * 100)

    def test_decode_rejects_truncated_and_wrong_count(self):
        with self.assertRaises(kr.FrameError):
            kr.rle565_decode(bytes([0x05, 0x34]), 6)
        with self.assertRaises(kr.FrameError):
            kr.rle565_decode(bytes([0x82, 1, 0, 2, 0]), 3)
        with self.assertRaises(kr.FrameError):
            kr.rle565_decode(bytes([0x00, 1, 0]), 2)

    def test_screen_info(self):
        info = kr.decode_screen_info(bytes([240, 0, 240, 0, 16, 15, 1]))
        self.assertEqual(info, {"width": 240, "height": 240, "strip_rows": 16, "num_strips": 15, "transport": 0})
        self.assertEqual(kr.decode_screen_info(bytes([240, 0, 240, 0, 16, 15, 1, 1]))["transport"], kr.SHOT_VIA_CDC)
        with self.assertRaises(kr.FrameError):
            kr.decode_screen_info(bytes([240, 0, 240, 0, 16, 14, 1]))
        with self.assertRaises(kr.FrameError):
            kr.decode_screen_info(bytes([240, 0, 240, 0, 16, 15, 2]))

    def test_colour_expansion(self):
        self.assertEqual(kr.rgb565_to_rgb888([0xFFFF, 0x0000, 0xF800, 0x07E0, 0x001F]),
                         bytes([255] * 3 + [0] * 3 + [255, 0, 0, 0, 255, 0, 0, 0, 255]))

    def test_png_roundtrip(self):
        import zlib, struct
        rgb = bytes([255, 0, 0, 0, 255, 0, 0, 0, 255, 9, 8, 7])
        png = kr.png_bytes(rgb, 2, 2)
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        pos, idat = 8, b""
        while pos < len(png):
            n, tag = struct.unpack(">I4s", png[pos:pos + 8])
            body = png[pos + 8:pos + 8 + n]
            self.assertEqual(struct.unpack(">I", png[pos + 8 + n:pos + 12 + n])[0],
                             zlib.crc32(tag + body) & 0xFFFFFFFF)
            if tag == b"IDAT":
                idat += body
            pos += 12 + n
        raw = zlib.decompress(idat)
        self.assertEqual(raw, b"\x00" + rgb[:6] + b"\x00" + rgb[6:])

    def test_scale(self):
        rgb, w, h = kr.scale_rgb(bytes([1, 2, 3, 4, 5, 6]), 2, 1, 2)
        self.assertEqual((w, h), (4, 2))
        self.assertEqual(rgb, bytes([1, 2, 3] * 2 + [4, 5, 6] * 2) * 2)

    def test_scale_keeps_every_row(self):
        # 2x2 image, four different pixels: each source row must stay its own row (regression:
        # the upscaler once repeated row 0 for the whole image).
        rgb = bytes([1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4])
        out, w, h = kr.scale_rgb(rgb, 2, 2, 3)
        self.assertEqual((w, h), (6, 6))
        rows = [out[y * 18:(y + 1) * 18] for y in range(6)]
        self.assertEqual(rows[0], bytes([1] * 9 + [2] * 9))
        self.assertEqual(rows[2], rows[0])
        self.assertEqual(rows[3], bytes([3] * 9 + [4] * 9))
        self.assertEqual(rows[5], rows[3])

    def test_dump_raw_and_strip_stats(self):
        import tempfile, os
        frames = [rsp(kr.CMD_SCREENSHOT, 1, 0, bytes([240, 0, 240, 0, 16, 15, 1]))]
        for s in range(15):
            px = [s * 3 + (i % 3) for i in range(3840)]
            enc = b"".join(bytes([0x80 + len(px[i:i + 27]) - 1] + [x for v in px[i:i + 27] for x in (v & 0xFF, v >> 8)])
                           for i in range(0, 3840, 27))
            # split on token boundaries (55 byte literal tokens, one per frame)
            pos, toks = 0, []
            while pos < len(enc):
                n = (enc[pos] - 0x7F) * 2 + 1
                toks.append(enc[pos:pos + n]); pos += n
            for k, tk in enumerate(toks):
                frames.append(rsp(kr.CMD_SCREEN_DATA, 1, 0, bytes([s, 1 if k == len(toks) - 1 else 0]) + tk))

        class T:
            def __init__(self): self.q = list(frames)
            def write(self, d): pass
            def read(self, ms): return self.q.pop(0) if self.q else b""
        d = tempfile.mkdtemp()
        raw_path, png = os.path.join(d, "r.bin"), os.path.join(d, "s.png")
        args = kr.build_parser().parse_args(["screenshot", png, "--dump-raw", raw_path, "--debug"])
        lines = []
        res = kr.cmd_screenshot(kr.RemoteLink(T(), 1.0), args, out=lines.append)
        self.assertEqual(len(res["strip_stats"]), 15)
        self.assertEqual(res["strip_stats"][2], {"strip": 2, "pixels": 3840, "colours": 3, "bytes": res["strip_stats"][2]["bytes"]})
        self.assertEqual(len(lines), 15)
        dumped = Path(raw_path).read_bytes()
        self.assertEqual(len(dumped) % 64, 0)
        self.assertEqual(dumped[:64], frames[0])           # the response frame is recorded too
        self.assertEqual(len(dumped), 64 * len(frames))

    def test_end_to_end_with_chunked_strips_and_log_noise(self):
        import tempfile, os
        W, H, ROWS = 240, 240, 16
        screen = [(i * 37) % 7 * 0x1111 for i in range(W * H)]
        frames = [rsp(kr.CMD_SCREENSHOT, 1, 0, bytes([240, 0, 240, 0, 16, 15, 1]))]
        for s in range(15):
            enc = rle_runs(screen[s * W * ROWS:(s + 1) * W * ROWS])
            chunks = [enc[i:i + 56] for i in range(0, len(enc), 56)]
            for k, c in enumerate(chunks):
                flags = 1 if k == len(chunks) - 1 else 0
                frames.append(rsp(kr.CMD_SCREEN_DATA, 1, 0, bytes([s, flags]) + c))
            frames.append(b"[LOG] noise\n".ljust(64, b"\x00"))

        class T:
            def __init__(self): self.q = list(frames); self.sent = []
            def write(self, d): self.sent.append(bytes(d))
            def read(self, ms): return self.q.pop(0) if self.q else b""
        t = T()
        out = os.path.join(tempfile.mkdtemp(), "s.png")
        args = kr.build_parser().parse_args(["screenshot", out, "--scale", "2"])
        res = kr.cmd_screenshot(kr.RemoteLink(t, 1.0), args)
        self.assertEqual(t.sent[0][:5], bytes([0xA5, 0x4B, 10, 1, 0]))
        self.assertEqual((res["width"], res["height"]), (480, 480))
        data = Path(out).read_bytes()
        self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
        self.assertGreater(res["rle_bytes"], 0)

    def test_timing_run_refusal(self):
        frames = [rsp(kr.CMD_SCREENSHOT, 1, kr.STATUS_BUSY, bytes([kr.SHOT_REFUSED_TIMING]))]

        class T:
            def __init__(self): self.q = list(frames)
            def write(self, d): pass
            def read(self, ms): return self.q.pop(0) if self.q else b""
        args = kr.build_parser().parse_args(["screenshot", "/dev/null"])
        with self.assertRaises(kr.RemoteError) as cm:
            kr.cmd_screenshot(kr.RemoteLink(T(), 1.0), args)
        self.assertIn("PD timing run", str(cm.exception))
        self.assertEqual(kr.RemoteError(kr.STATUS_BUSY, kr.CMD_SCREENSHOT).args[0], f"command {kr.CMD_SCREENSHOT} failed: busy")

    def test_abort_frame_raises(self):
        frames = [rsp(kr.CMD_SCREENSHOT, 1, 0, bytes([240, 0, 240, 0, 16, 15, 1])),
                  rsp(kr.CMD_SCREEN_DATA, 1, 0, bytes([3, 0x80]))]

        class T:
            def __init__(self): self.q = list(frames)
            def write(self, d): pass
            def read(self, ms): return self.q.pop(0) if self.q else b""
        args = kr.build_parser().parse_args(["screenshot", "/dev/null"])
        with self.assertRaises(kr.RemoteError):
            kr.cmd_screenshot(kr.RemoteLink(T(), 1.0), args)


class CableRCommands(unittest.TestCase):
    """cable-r reads GET_STATE only (tests/test_cable_r.py has its rules); the old command 0x50 stays a reserved id."""
    def test_reads_the_state_only(self):
        sent = []

        class Link:
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd) if payload else SystemExit("read")
        a = kr.build_parser().parse_args(["cable-r", "--wait", "0"])
        with self.assertRaises(SystemExit):
            kr.COMMANDS["cable-r"](Link(), a)
        self.assertEqual(sent, [(kr.CMD_GET_STATE, b"")])
        self.assertEqual(kr.CMD_CABLE_R, 0x50)

    def test_retired_page(self):
        with self.assertRaises(ValueError) as cm:
            kr.page_index("cabler")
        self.assertIn("removed in 1.4", str(cm.exception))

    def test_blackbox_captures_list_renders(self):
        # Regression: `blackbox captures` returns a list and crashed on r.get("emlib").
        self.assertEqual(kr.render("blackbox", []), "no captures")
        text = kr.render("blackbox", [{"slot": 0, "trigger": "hard-reset", "bytes": 1234, "age_ms": 5000},
                                      {"slot": 2, "trigger": "detach", "bytes": 80, "age_ms": 61500}])
        self.assertIn("slot 0", text)
        self.assertIn("hard-reset", text)
        self.assertIn("1234 bytes", text)
        self.assertIn("61.5 s ago", text)
        self.assertEqual(len(text.splitlines()), 2)
        self.assertIn("frozen", kr.render("blackbox", {"frozen": True, "oldest": 0, "head": 10, "used": 10}))
        self.assertIn("cleared", kr.render("blackbox", {"cleared": True}))

    def test_blackbox_file_round_trip_and_offline_decode(self):
        # the web's Download and "blackbox save" write one format; decode reads it (and raw dumps) with no K2
        import json, tempfile
        import pd_trace
        rec = bytes([10, 14]) + struct.pack("<I", 1000) + bytes([1, 0, 0, 0])   # one Mark record
        doc = kr.blackbox_file("capture", rec + rec, slot=2, trigger="reboot", previous_boot=True, age_ms_at_read=0)
        self.assertEqual((doc["format"], doc["version"], doc["bytes"]), ("k2-blackbox", 1, 20))
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "bb.json")
            Path(f).write_text(json.dumps(dict(doc, events=[], identity={})))   # the web adds decoded extras
            meta, data = kr.blackbox_file_load(f)
            self.assertEqual(data, rec + rec)
            self.assertEqual((meta["kind"], meta["slot"], meta["previous_boot"]), ("capture", 2, True))
            self.assertNotIn("events", meta)
            self.assertEqual(pd_trace.load_records(f), rec + rec)
            raw = os.path.join(d, "bb.raw")
            Path(raw).write_bytes(rec)
            self.assertEqual(kr.blackbox_file_load(raw), (None, rec))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                self.assertEqual(kr.main(["--json", "blackbox", "decode", f]), 0)
            out = json.loads(buf.getvalue())
            self.assertEqual(len(out["events"]), 2)
            self.assertEqual(out["meta"]["trigger"], "reboot")
            old = os.path.join(d, "old.json")   # a download from before: decoded events only
            Path(old).write_text(json.dumps({"source": "open-k2 PD black box", "events": []}))
            with self.assertRaises(SystemExit):
                kr.blackbox_file_load(old)

    def test_blackbox_file_decodes_like_the_raw_dump(self):
        # a real capture (the bbdiag fixture) through the file decodes event for event like the raw records
        import json, tempfile
        import pd_trace
        raw = (ROOT / "tests" / "fixtures" / "bbdiag" / "fh22_request_5a.raw").read_bytes()[:2048]
        n = 0
        while n < len(raw) and raw[n] >= 6 and n + raw[n] <= len(raw):
            n += raw[n]
        rec = raw[:n]
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "cap.json")
            Path(f).write_text(json.dumps(kr.blackbox_file("capture", rec, slot=0, trigger="contract")))
            a, _, _ = pd_trace.decode_buffer(rec)
            b, _, _ = pd_trace.decode_buffer(pd_trace.load_records(f))
            self.assertGreater(len(a), 10)
            self.assertEqual(json.dumps(a), json.dumps(b))

    def test_blackbox_previous_boot_and_noinit(self):
        # RAM-only firmware: per-slot flags (bit0 previous boot) and the boot's RetainInfo after the 25-byte list.
        p = (struct.pack("<I", 10000) + struct.pack("<BHI", 7, 1536, 0) + bytes(7) + struct.pack("<BHI", 1, 16, 5)
             + bytes([1, 0, 0]) + bytes([5, 1]) + struct.pack("<H", 1536))
        caps = kr.blackbox_captures_of(p)
        self.assertEqual(caps[0], {"slot": 0, "trigger": "reboot", "bytes": 1536, "age_ms": 0, "previous_boot": True})
        self.assertEqual(caps[1]["previous_boot"], False)
        self.assertEqual(kr.blackbox_noinit_of(p), {"result": "kept", "kept": 1, "tail_bytes": 1536})
        self.assertIn("slot 0: reboot, 1536 bytes, previous boot", kr.render("blackbox", caps))
        self.assertIsNone(kr.blackbox_noinit_of(p[:25]))   # older firmware
        cleared = p[:28] + bytes([1, 0, 0, 0])
        self.assertEqual(kr.blackbox_noinit_of(cleared)["result"], "por")


class FcCommands(unittest.TestCase):
    """fc scan / trigger / reset: the confirm rules hold on the client too, before anything is sent."""
    INFO = bytes([2, 0, 0, 1, 3, 0x28, 0x23, 0xF6, 0x22, 2, 3, 1, 0x32, 0x23, 4, 2, 0, 0])

    def test_seven_results_include_qc3plus(self):
        payload = bytes([0, 0, 0, 2, 7, 0, 0, 0x88, 0x13, 7])
        payload += bytes([4, 2, 0, 0]) * 6 + bytes([2, 1, 0x70, 0x17])
        result = kr.decode_fc(payload)
        self.assertEqual(len(result["scan"]["results"]), 7)
        self.assertEqual(result["scan"]["results"][-1], {"proto": "QC3+", "outcome": "accepted", "mv": 6000})
        self.assertIn("QC3+ accepted 6000 mV", kr.render("fc", result))

    def test_a_vooc_result_reads_detected_not_a_reached_voltage(self):
        # the wire says accepted: VOOC is only ever detected (the K2 asks it for no voltage), its mv is the VBUS reading
        payload = bytes([0, 0, 0, 2, 7, 0, 0, 0x88, 0x13, 2, 6, 1, 0x88, 0x13, 3, 1, 0x32, 0x23])
        result = kr.decode_fc(payload)
        self.assertEqual(result["scan"]["results"], [{"proto": "VOOC", "outcome": "detected", "mv": 5000},
                                                     {"proto": "AFC", "outcome": "accepted", "mv": 9010}])
        text = kr.render("fc", result)
        self.assertIn("VOOC detected", text)
        self.assertNotIn("VOOC detected 5000", text)
        self.assertIn("AFC accepted 9010 mV", text)

    def link(self, sent):
        class Link:
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, FcCommands.INFO))
        return Link()

    def run_cmd(self, argv, sent):
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS["fc"](self.link(sent), a)

    def test_ufcs_vivo_triggers_need_confirm_above_5v(self):
        for proto, idx in (("ufcs", 9), ("vivo", 10)):
            sent = []
            with self.assertRaises(kr.FcRefused):
                self.run_cmd(["fc", "trigger", proto, "--volts", "9"], sent)
            self.assertEqual(sent, [])
            self.run_cmd(["fc", "trigger", proto, "--volts", "9", "--confirm"], sent)
            self.assertEqual(sent[0][1][:2], bytes([3, idx]))

    def test_parser(self):
        a = kr.build_parser().parse_args(["fc", "trigger", "qc2", "--volts", "9", "--confirm"])
        self.assertEqual((a.command, a.fc_cmd, a.proto, a.volts, a.confirm), ("fc", "trigger", "qc2", 9.0, True))
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["fc", "trigger", "nope", "--volts", "9"])

    def test_trigger_bytes(self):
        sent = []
        r = self.run_cmd(["fc", "trigger", "qc2", "--volts", "9", "--confirm"], sent)
        self.assertEqual(sent, [(kr.CMD_FC, bytes([3, 0, 0x28, 0x23, 1]))])
        self.assertEqual((r["state"], r["proto"], r["target_mv"], r["vbus_mv"]), ("active", "QC2", 9000, 8950))
        sent.clear()
        self.run_cmd(["fc", "trigger", "vooc", "--volts", "5"], sent)         # 5 V: no confirm needed
        self.assertEqual(sent, [(kr.CMD_FC, bytes([3, 6, 0x88, 0x13, 0]))])

    def test_refused_without_confirm_sends_nothing(self):
        sent = []
        with self.assertRaises(kr.FcRefused):
            self.run_cmd(["fc", "trigger", "qc2", "--volts", "9"], sent)
        with self.assertRaises(kr.FcRefused):
            self.run_cmd(["fc", "scan"], sent)
        self.assertEqual(sent, [])

    def test_allow_inline_flag(self):
        sent = []
        with self.assertRaises(kr.FcRefused):                 # at 5 V too: both flags, nothing is sent
            self.run_cmd(["fc", "trigger", "vooc", "--volts", "5", "--allow-inline"], sent)
        self.assertEqual(sent, [])
        self.run_cmd(["fc", "trigger", "vooc", "--volts", "5", "--confirm", "--allow-inline"], sent)
        self.assertEqual(sent[-1], (kr.CMD_FC, bytes([3, 6, 0x88, 0x13, 3])))
        self.run_cmd(["fc", "trigger", "qc2", "--volts", "9", "--confirm", "--allow-inline"], sent)
        self.assertEqual(sent[-1], (kr.CMD_FC, bytes([3, 0, 0x28, 0x23, 3])))
        self.run_cmd(["fc", "scan", "--confirm", "--allow-inline"], sent)
        self.assertEqual(sent[-1], (kr.CMD_FC, bytes([2, 3])))
        with self.assertRaises(kr.FcRefused):                 # the override is no confirmation
            self.run_cmd(["fc", "trigger", "qc2", "--volts", "9", "--allow-inline"], sent)

    def test_guard_refusal_names_the_reason(self):
        calls = []
        refused = bytes([0, 0, kr.FC_FAILS.index("PD or load active"), 0, 0, 0x88, 0x13, 0, 0, 0])   # idle + reason
        class Link:
            def call(self_, cmd, payload=b""):
                calls.append(payload[0])
                if payload[0] == kr.FC_OP_STATUS:
                    return kr.parse_response(rsp(cmd, 1, 0, refused))
                raise kr.RemoteError(3, cmd)
        a = kr.build_parser().parse_args(["fc", "trigger", "vooc", "--volts", "5"])
        with self.assertRaises(kr.FcRefused) as cm:
            kr.COMMANDS["fc"](Link(), a)
        self.assertIn("PD or load active", str(cm.exception))
        self.assertIn("--allow-inline", str(cm.exception))
        self.assertEqual(calls, [kr.FC_OP_TRIGGER, kr.FC_OP_STATUS])

    def test_scan_reset_status(self):
        sent = []
        r = self.run_cmd(["fc", "scan", "--confirm"], sent)
        self.assertEqual(sent, [(kr.CMD_FC, bytes([2, 1]))])
        self.assertEqual(r["scan"]["results"], [{"proto": "AFC", "outcome": "accepted", "mv": 9010},
                                                 {"proto": "FCP", "outcome": "rejected", "mv": 0}])
        self.assertTrue(r["scan"]["running"])
        sent.clear()
        self.run_cmd(["fc", "reset"], sent)
        self.assertEqual(sent, [(kr.CMD_FC, bytes([1]))])
        sent.clear()
        self.run_cmd(["fc", "status"], sent)
        self.assertEqual(sent, [(kr.CMD_FC, bytes([0]))])

    def test_render(self):
        sent = []
        text = kr.render("fc", self.run_cmd(["fc", "status"], sent))
        self.assertIn("QC2", text)
        self.assertIn("AFC accepted 9010 mV", text)


class StoreCommands(unittest.TestCase):
    """store list / save-emarker / save-log; erase was retired with the native-page writer."""
    def link(self, sent, info):
        class Link:
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, info))
        return Link()

    def run_cmd(self, argv, sent, info=bytes([0, 3, 5, 2, 0x02, 0x01, 2, 4])):
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS["store"](self.link(sent, info), a)

    def test_list(self):
        sent = []
        r = self.run_cmd(["store", "list"], sent)
        self.assertEqual(kr.CMD_STORE, 0x60)      # storage range 0x60-0x6F, 0x50 is CABLE_R
        self.assertEqual(sent, [(kr.CMD_STORE, bytes([0]))])
        self.assertEqual((r["count"], r["native_slot"], r["foreign"], r["saved_log"], r["log_len"], r["bank"]),
                         (3, True, False, True, 258, 2))
        text = kr.render("store", r)
        self.assertEqual(r["native_records"], 4)
        self.assertIn("4 native library records", text)
        self.assertIn("3 e-marker", text)
        self.assertIn("258 bytes", text)

    def test_save(self):
        sent = []
        r = self.run_cmd(["store", "save-emarker"], sent)
        self.assertEqual(sent, [(kr.CMD_STORE, bytes([1]))])
        self.assertEqual(r["slot"], 2)
        sent.clear()
        self.run_cmd(["store", "save-log"], sent)
        self.assertEqual(sent, [(kr.CMD_STORE, bytes([3]))])

    def test_read_log(self):
        log = b"[BOOT] saved line one\n" * 4            # 88 bytes: two chunks of 48 + 40
        sent = []

        class Link:
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                off = payload[1] | payload[2] << 8
                part = log[off:off + 48]
                body = bytes([off & 0xFF, off >> 8, len(log) & 0xFF, len(log) >> 8, len(part)]) + part
                return kr.parse_response(rsp(cmd, 1, 0, body))
        a = kr.build_parser().parse_args(["store", "read-log"])
        r = kr.COMMANDS["store"](Link(), a)
        self.assertEqual(sent, [(kr.CMD_STORE, bytes([8, 0, 0])), (kr.CMD_STORE, bytes([8, 48, 0]))])
        self.assertEqual((r["action"], r["bytes"], r["text"]), ("read-log", 88, log.decode()))
        self.assertIn("saved line one", kr.render("store", r))

    def test_read_log_empty(self):
        class Link:
            def call(self_, cmd, payload=b""):
                return kr.parse_response(rsp(cmd, 1, 0, bytes([0, 0, 0, 0, 0])))
        r = kr.COMMANDS["store"](Link(), kr.build_parser().parse_args(["store", "read-log"]))
        self.assertEqual(r["bytes"], 0)
        self.assertIn("no saved log", kr.render("store", r))

    def test_erase_is_gone(self):
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["store", "erase", "2", "--confirm"])

    def test_device_error_is_reported(self):
        sent = []
        with self.assertRaises(kr.StoreFailed) as cm:
            self.run_cmd(["store", "save-emarker"], sent, bytes([2, 3, 0, 0, 0, 0, 2, 0]))   # err 2 = BadSlot
        self.assertIn("BadSlot", str(cm.exception))


class RealPages(unittest.TestCase):
    """Frames produced by the real Ui + capture_screen() on the host (tests/test_ui_capture.cpp)
    must decode to exactly the pixels the renderer drew, through the full scaled PNG path."""
    HOST = Path(__file__).resolve().parent.parent / "host-build"

    def png_rgb(self, data):
        try:                                          # Pillow writes filtered rows; let it decode
            from PIL import Image
            import io
            im = Image.open(io.BytesIO(data)).convert("RGB")
            return im.width, im.height, im.tobytes()
        except ImportError:
            pass
        import struct, zlib
        pos, idat, w, h = 8, b"", 0, 0
        while pos < len(data):
            n, tag = struct.unpack(">I4s", data[pos:pos + 8])
            if tag == b"IHDR":
                w, h = struct.unpack(">II", data[pos + 8:pos + 16])
            if tag == b"IDAT":
                idat += data[pos + 8:pos + 8 + n]
            pos += 12 + n
        raw = zlib.decompress(idat)
        return w, h, b"".join(raw[y * (w * 3 + 1) + 1:(y + 1) * (w * 3 + 1)] for y in range(h))

    PAGES = ("home", "chargertest", "pd", "diag", "tools", "fc_scan")
    MORE = ("fc_setup", "fc_edit", "fc_edit_coarse", "fc_review", "fc_armed", "fc_requesting", "fc_run", "fc_live_edit",
            "fc_live_review", "fc_live_edit_down", "fc_releasing", "fc_release_after_exit", "fc_safe", "fc_scanning", "fc_refused")

    def test_pages(self):
        found = 0
        for name in self.PAGES + (() if os.environ.get("K2_TEST_QUICK") else self.MORE):
            rawf, panelf = self.HOST / f"k2_{name}.raw", self.HOST / f"k2_{name}.panel"
            if not (rawf.exists() and panelf.exists()):
                continue
            found += 1
            raw = rawf.read_bytes()
            frames = [raw[i:i + 64] for i in range(0, len(raw), 64)]
            frames.insert(0, rsp(kr.CMD_SCREENSHOT, 7, 0, bytes([240, 0, 240, 0, 6, 40, 1])))

            class T:
                def __init__(self): self.q = list(frames)
                def write(self, d): pass
                def read(self, ms): return self.q.pop(0) if self.q else b""
            link = kr.RemoteLink(T(), 1.0)
            link.seq = 6                              # next request carries seq 7
            panel = panelf.read_bytes()
            px = [int.from_bytes(panel[2 * i:2 * i + 2], "little") for i in range(240 * 240)]
            for scale in (1, 2):
                out = str(self.HOST / f"k2_{name}_scale{scale}.png")
                T.__init__ = lambda self: setattr(self, "q", list(frames))
                link.transport = T()
                link.seq = 6
                args = kr.build_parser().parse_args(["screenshot", out, "--scale", str(scale)])
                kr.cmd_screenshot(link, args)
                w, h, rgb = self.png_rgb(Path(out).read_bytes())
                want, _, _ = kr.scale_rgb(kr.rgb565_to_rgb888(px), 240, 240, scale)
                self.assertEqual((w, h), (240 * scale, 240 * scale), name)
                self.assertTrue(rgb == want, f"{name} scale {scale}: PNG differs from the rendered panel")
        if found == 0:
            self.skipTest("run `make test`: tests/test_ui_capture.cpp produces the frames")


class Session(unittest.TestCase):
    """RemoteLink against a scripted transport: seq matching, log skipping, bootloader detection."""

    class Fake:
        def __init__(self, incoming):
            self.incoming = list(incoming)
            self.sent = []

        def write(self, frame):
            self.sent.append(frame)

        def read(self, timeout_ms):
            return self.incoming.pop(0) if self.incoming else b""

    def test_skips_logs_and_stale_responses(self):
        log = b"[SYS] Heartbeat\n".ljust(64, b"\x00")
        t = self.Fake([log, rsp(1, 99, 0), log, rsp(1, 1, 0, b"\x01")])
        link = kr.RemoteLink(t, timeout_s=0.2)
        r = link.call(kr.CMD_PING)
        self.assertEqual(r.seq, 1)
        self.assertEqual(t.sent[0][:5], bytes([0xA5, 0x4B, 0x01, 0x01, 0x00]))

    def test_seq_increments(self):
        t = self.Fake([rsp(1, 1, 0), rsp(1, 2, 0)])
        link = kr.RemoteLink(t, timeout_s=0.2)
        link.call(kr.CMD_PING)
        link.call(kr.CMD_PING)
        self.assertEqual([f[3] for f in t.sent], [1, 2])

    def test_bootloader_reply_is_reported(self):
        t = self.Fake([k2_flasher.build_frame(1)])
        link = kr.RemoteLink(t, timeout_s=0.2)
        with self.assertRaises(kr.BootloaderDetected):
            link.call(kr.CMD_PING)

    def test_timeout(self):
        link = kr.RemoteLink(self.Fake([]), timeout_s=0.05)
        with self.assertRaises(kr.RemoteTimeout):
            link.call(kr.CMD_PING)

    def test_error_status_raises(self):
        t = self.Fake([rsp(2, 1, 4)])
        link = kr.RemoteLink(t, timeout_s=0.2)
        with self.assertRaises(kr.RemoteError) as ctx:
            link.call(kr.CMD_BUTTON, bytes([1, 100, 0]))
        self.assertEqual(ctx.exception.status, kr.STATUS_BUSY)


class ActivePd(unittest.TestCase):
    class Link:
        def __init__(self, replies):
            self.replies, self.calls = replies, []

        def call(self, cmd, payload=b""):
            self.calls.append((cmd, bytes(payload)))
            r = self.replies.get(cmd, b"")
            if isinstance(r, Exception):
                raise r
            return kr.Response(cmd, 0, 0, r)

    TRIG = bytes([5, 1, 1, 0, 4, 0x20, 0x4E, 0xB8, 0x0B, 1, 0, 0, 0])

    def args(self, **kw):
        import argparse
        return argparse.Namespace(**kw)

    def test_request_payload_and_status(self):
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        r = kr.cmd_pd(link, self.args(pd_cmd="request", pos=4, mv=20000, ma=3000, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_REQUEST, bytes([4, 1, 0x20, 0x4E, 0xB8, 0x0B])))
        self.assertEqual(r["state"], "ready")
        self.assertEqual((r["pos"], r["mv"], r["ma"], r["hard_resets"]), (4, 20000, 3000, 1))
        self.assertIn("20 V", kr.render("pd", r))

    def trig(self, state, result, pos=1, mv=5000):
        return bytes([kr.SINK_STATES.index(state), kr.SINK_RESULTS.index(result), 1, 0, pos]) + mv.to_bytes(2, "little") + bytes(6)

    def test_a_request_waits_for_what_the_charger_makes_of_it(self):
        class Seq(self.Link):
            def call(self, cmd, payload=b""):
                self.calls.append((cmd, bytes(payload)))
                r = self.replies.pop(0) if cmd in (kr.CMD_PD_TRIGGER_STATUS, kr.CMD_PD_ATTACH) else b""
                return kr.Response(cmd, 0, 0, r)

        # Hardware 2026-12-24 (UGREEN 65W): the Request met a new attach, the port sat at 5 V and the command said ok.
        lost = [self.trig("requesting", "none"), self.trig("requesting", "none"), self.trig("ready", "bad-choice")]
        for argv in (dict(pd_cmd="request", pos=7, mv=10500, confirm=True), dict(pd_cmd="attach", mv=10500, ma=0, confirm=True)):
            link = Seq(list(lost))
            with self.assertRaises(kr.FcRefused) as ctx:
                kr.cmd_pd(link, self.args(**argv))
            self.assertIn("does not offer", str(ctx.exception))
            self.assertIn("5000 mV", str(ctx.exception))
            self.assertEqual(link.replies, [])
        got = Seq([self.trig("requesting", "none"), self.trig("ready", "ok", 7, 10500)])
        self.assertEqual(kr.cmd_pd(got, self.args(pd_cmd="request", pos=7, mv=10500, confirm=True))["mv"], 10500)
        # A 5 V attach returns at once: no charger may be there yet, and an older command's result is no refusal of this one.
        idle = Seq([self.trig("idle", "tx-failed", 0, 0)])
        self.assertEqual(kr.cmd_pd(idle, self.args(pd_cmd="attach", mv=5000, ma=0, confirm=False))["state"], "idle")

    def test_the_wait_for_a_request_is_bounded(self):
        now = [0.0]
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.trig("requesting", "none")})
        with self.assertRaises(kr.FcRefused):
            kr.pd_outcome(link, "request", kr.decode_pd_trigger(self.trig("requesting", "none")),
                          sleep=lambda s: now.__setitem__(0, now[0] + s), clock=lambda: now[0])
        self.assertLess(now[0], kr.PD_OUTCOME_S + 1)

    def test_request_over_load_sets_flag_bit_1(self):
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        # each `pd request` call is a CMD_PD_REQUEST followed by a CMD_PD_TRIGGER_STATUS read
        # --over-load with --confirm: flags = 3
        kr.cmd_pd(link, self.args(pd_cmd="request", pos=6, mv=5500, ma=2000, confirm=True, over_load=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_REQUEST,
                                         bytes([6, 3]) + (5500).to_bytes(2, "little") + (2000).to_bytes(2, "little")))
        # --over-load alone: flags = 2 (bit 1, no confirm)
        kr.cmd_pd(link, self.args(pd_cmd="request", pos=6, mv=5500, ma=2000, over_load=True))
        self.assertEqual(link.calls[2], (kr.CMD_PD_REQUEST,
                                         bytes([6, 2]) + (5500).to_bytes(2, "little") + (2000).to_bytes(2, "little")))
        # without --over-load the flag stays clear
        kr.cmd_pd(link, self.args(pd_cmd="request", pos=6, mv=5500, ma=2000, confirm=True))
        self.assertEqual(link.calls[4][1], bytes([6, 1]) + (5500).to_bytes(2, "little") + (2000).to_bytes(2, "little"))

    def test_over_load_is_only_on_pd_request(self):
        a = kr.build_parser().parse_args(["pd", "request", "6", "--mv", "5500", "--ma", "2000",
                                          "--confirm", "--over-load"])
        self.assertTrue(a.over_load)
        self.assertTrue(a.confirm)
        for other in (["pd", "release"], ["pd", "reset"], ["pd", "status"], ["fc", "trigger", "qc2", "--volts", "9"]):
            with self.assertRaises(SystemExit):
                kr.build_parser().parse_args(other + ["--over-load"])


    def test_source_hard_resets_is_appended_and_optional(self):
        self.assertEqual(kr.decode_pd_trigger(self.TRIG)["source_hard_resets"], 0)   # older firmware: 13 bytes
        r = kr.decode_pd_trigger(self.TRIG + bytes([2, 0, 0, 0]))
        self.assertEqual((r["hard_resets"], r["source_hard_resets"]), (1, 2))
        self.assertIn("source_hard_resets=2", kr.render("pd", r))

    def test_pd_status_carries_the_rd_pin(self):
        # 18 bytes: ..., source_hard_resets u32, then the appended pin byte (0/1/2 = Rd pinned on CC1/CC2)
        r = kr.decode_pd_trigger(self.TRIG + bytes([2, 0, 0, 0]) + bytes([2]))
        self.assertEqual((r["source_hard_resets"], r["pin"]), (2, 2))
        self.assertIn("Rd pin CC2", kr.render("pd", r))
        self.assertEqual(kr.decode_pd_trigger(self.TRIG)["pin"], 0)                # older firmware: no pin byte
        self.assertNotIn("Rd pin", kr.render("pd", kr.decode_pd_trigger(self.TRIG)))

    def test_pd_status_carries_the_direct_plug_line_trial(self):
        # 20 bytes: ..., pin u8, then trial_line u8 (the line our single Rd is trying while the schedule is live) and trial_moves u8
        base = self.TRIG + bytes([2, 0, 0, 0]) + bytes([0])
        r = kr.decode_pd_trigger(base + bytes([2, 1]))
        self.assertEqual((r["pin"], r["trial_line"], r["trial_moves"]), (0, 2, 1))
        self.assertIn("Rd trying CC2", kr.render("pd", r))
        self.assertIn("line_moves=1", kr.render("pd", r))
        idle = kr.decode_pd_trigger(base + bytes([0, 3]))   # schedule over: no line, the moves stay readable
        self.assertEqual((idle["trial_line"], idle["trial_moves"]), (0, 3))
        self.assertNotIn("Rd trying", kr.render("pd", idle))
        old = kr.decode_pd_trigger(base)                    # firmware before the fallback: 18 bytes
        self.assertEqual((old["trial_line"], old["trial_moves"]), (0, 0))
        self.assertNotIn("line_moves", kr.render("pd", old))

    def test_pd_status_marks_the_drivers_own_hold(self):
        # 21 bytes: ..., trial_moves u8, then auto_hold u8 (the hold is the K2's own PDO 1 answer, not a trigger)
        base = bytearray(self.TRIG + bytes([2, 0, 0, 0]) + bytes([0]) + bytes([0, 0]))
        base[2] = 1                                         # held
        r = kr.decode_pd_trigger(bytes(base) + bytes([1]))
        self.assertEqual((r["held"], r["auto_hold"]), (True, True))
        self.assertIn("held=True(auto)", kr.render("pd", r))
        user = kr.decode_pd_trigger(bytes(base) + bytes([0]))
        self.assertFalse(user["auto_hold"])
        self.assertIn("held=True ", kr.render("pd", user))
        self.assertFalse(kr.decode_pd_trigger(bytes(base))["auto_hold"])   # firmware before the mark: 20 bytes

    def test_pd_status_reports_the_observed_inline_contract(self):
        # 27 bytes: ..., auto_hold u8, then the contract the K2 sniffed inline: flags u8 (bit0 valid), pos u8, mv u16, ma u16.
        # Inline the K2 is not the sink: its own trigger reads "hard-reset 5 V" after a limiter-off reset; the live one is this.
        base = bytes(self.TRIG + bytes([2, 0, 0, 0]) + bytes([0]) + bytes([0, 0]) + bytes([0]))
        r = kr.decode_pd_trigger(base + bytes([1, 3]) + (12000).to_bytes(2, "little") + (3000).to_bytes(2, "little"))
        self.assertEqual((r["observed"], r["obs_pos"], r["obs_mv"], r["obs_ma"]), (True, 3, 12000, 3000))
        text = kr.render("pd", r)
        self.assertIn("contract pdo=3 12 V 3 A (observed inline)", text)
        self.assertNotIn("pdo=", text.split("contract")[0])   # the K2's own sink snapshot is not shown
        old = kr.decode_pd_trigger(base)                   # firmware before: 21 bytes, the K2's own snapshot
        self.assertFalse(old["observed"])
        self.assertNotIn("observed", kr.render("pd", old))

    def test_pd_status_names_the_rd_held_after_a_vbus_cut(self):
        # 33 bytes: ..., the contract (valid u8, mv u16, ma u16), then cut_line u8 (pattern vbus-cut-rp-stays)
        base = bytes(self.TRIG + bytes([2, 0, 0, 0]) + bytes([0]) + bytes([0, 0]) + bytes([0]) + bytes(6) + bytes(5))
        r = kr.decode_pd_trigger(base + bytes([1]))
        self.assertEqual(r["cut_line"], 1)
        self.assertIn("VBUS cut, Rd held on CC1", kr.render("pd", r))
        old = kr.decode_pd_trigger(base)                   # firmware before: 32 bytes
        self.assertEqual(old["cut_line"], 0)
        self.assertNotIn("VBUS cut", kr.render("pd", old))

    def test_request_without_confirm_sends_flag_zero(self):
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="request", pos=2, mv=0, ma=0, confirm=False))
        self.assertEqual(link.calls[0][1], bytes([2, 0, 0, 0, 0, 0]))

    def test_need_confirm_is_an_error_with_hint(self):
        link = self.Link({kr.CMD_PD_REQUEST: kr.RemoteError(kr.STATUS_NEED_CONFIRM, kr.CMD_PD_REQUEST)})
        with self.assertRaises(kr.RemoteError) as ctx:
            kr.cmd_pd(link, self.args(pd_cmd="request", pos=2, mv=0, ma=0, confirm=False))
        self.assertIn("--confirm", str(ctx.exception))

    def test_error_names_the_pd_err(self):
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_REQUEST, bytes([5]))
        self.assertIn("inline", str(e))

    def test_identify_inline_refusal_names_inline(self):
        # an inline Identify refusal is BadArg + pd::Err::Inline on the wire: the tool must say
        # "refused: inline ...", not "busy" (ROADMAP row "Inline Identify refusal answers busy")
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_IDENTIFY_DEVICE, bytes([kr.PD_ERR_INLINE]))
        self.assertIn("refused: inline - the Sink tab shows the sniffed identity", str(e))

    def test_identify_busy_stays_busy(self):
        # a running charger test still answers Busy with no payload: plain "busy", no inline text
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_IDENTIFY_DEVICE)
        self.assertIn("busy", str(e))
        self.assertNotIn("refused: inline", str(e))

    def test_emlib_busy_refusal_names_the_owner(self):
        # a library write during a charger test is Busy + kEmErrBusy: the message says what owns the link
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_EM_LIB, bytes([7]))
        self.assertIn("busy", str(e))
        self.assertIn("protocol scan", str(e))

    def test_emarker_spoof_status_names_a_builtin(self):
        # a built-in identity has no library id: byte 8 names it (id + 1); an 8-byte reply (older firmware) prints no "id 0"
        st = kr._em_status(bytes([0, 1, 3, 0, 3, 0, 0, 0, 2]))
        self.assertEqual(st["builtin"], 1)
        out = kr._render("emarker", {"emlib": "spoof", **st})
        self.assertIn("ARMED built-in EPR 50V 5A (builtin:1)", out)
        self.assertNotIn("id 0", out)
        old = kr._render("emarker", {"emlib": "spoof", **kr._em_status(bytes([0, 1, 3, 0, 3, 0, 0, 0]))})
        self.assertIn("ARMED (identity not named)", old)
        saved = kr._render("emarker", {"emlib": "spoof", **kr._em_status(bytes([0, 1, 0, 0, 0, 0, 7, 0, 0]))})
        self.assertIn("ARMED id 7", saved)

    def test_store_busy_refusal_names_the_owner(self):
        # a store save during a charger test or an FC release is Busy with no payload
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_STORE)
        self.assertIn("busy", str(e))
        self.assertIn("protocol scan", str(e))

    def test_action_busy_is_not_need_confirm(self):
        # a declined action (ports busy, negotiation in flight) is Busy, and the message says so
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_ACTION)
        self.assertIn("busy", str(e))
        self.assertIn("protocol scan", str(e))
        self.assertNotIn("confirm", str(e).lower())

    def test_identify_device_confirm_help_says_it_does_nothing(self):
        help_text = kr.build_parser()._subparsers._group_actions[0].choices["identify-device"].format_help()
        self.assertIn("no effect", help_text)

    def test_reset_release_status(self):
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="reset"))
        kr.cmd_pd(link, self.args(pd_cmd="release"))
        kr.cmd_pd(link, self.args(pd_cmd="status"))
        self.assertEqual([c[0] for c in link.calls],
                         [kr.CMD_PD_RESET, kr.CMD_PD_TRIGGER_STATUS, kr.CMD_PD_RELEASE, kr.CMD_PD_TRIGGER_STATUS,
                          kr.CMD_PD_TRIGGER_STATUS])

    def test_reset_without_flags_sends_empty_payload(self):
        # as today: no flags -> the old empty payload, an older firmware accepts it too
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="reset"))
        self.assertEqual(link.calls[0], (kr.CMD_PD_RESET, b""))

    def test_reset_inline_confirm_sends_flags_3(self):
        # lab-only inline Hard Reset: bit0 confirm | bit1 inline (kPdFlagResetInline) = 0x03
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="reset", inline=True, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_RESET, bytes([3])))

    def test_reset_inline_alone_sends_flags_2(self):
        # --inline without --confirm still reaches the firmware (it answers NeedConfirm), the tool does not gate it
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="reset", inline=True, confirm=False))
        self.assertEqual(link.calls[0], (kr.CMD_PD_RESET, bytes([2])))

    def test_reset_confirm_alone_sends_flags_1(self):
        link = self.Link({kr.CMD_PD_TRIGGER_STATUS: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="reset", inline=False, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_RESET, bytes([1])))

    def test_reset_parser_has_inline_and_confirm(self):
        p = kr.build_parser()
        a = p.parse_args(["pd", "reset"])
        self.assertEqual((a.pd_cmd, a.inline, a.confirm), ("reset", False, False))
        a = p.parse_args(["pd", "reset", "--inline", "--confirm"])
        self.assertEqual((a.inline, a.confirm), (True, True))
        # the flags exist only on the reset subparser, never on request/release/attach
        self.assertFalse(hasattr(p.parse_args(["pd", "request", "1"]), "inline"))
        self.assertFalse(hasattr(p.parse_args(["pd", "release"]), "inline"))

    def test_reset_inline_error_names_the_pd_err(self):
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_RESET, bytes([5]))
        self.assertIn("inline: a live sink is attached", str(e))

    def test_handback_confirm_sends_flags_1(self):
        # phase-1 lab op: bit0 confirm only; the reply's payload byte is the verdict
        link = self.Link({kr.CMD_PD_HANDBACK: bytes([0])})
        r = kr.cmd_pd(link, self.args(pd_cmd="handback", confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_HANDBACK, bytes([1])))
        self.assertEqual(r["verdict"], "allowed")

    def test_handback_without_confirm_sends_empty_payload(self):
        link = self.Link({kr.CMD_PD_HANDBACK: bytes([2])})   # verdict 2 = confirm needed
        r = kr.cmd_pd(link, self.args(pd_cmd="handback", confirm=False))
        self.assertEqual(link.calls[0], (kr.CMD_PD_HANDBACK, b""))
        self.assertEqual(r["verdict"], "confirm needed")

    def test_handback_refusal_verdict_is_named(self):
        link = self.Link({kr.CMD_PD_HANDBACK: bytes([4])})   # verdict 4 = no contract owned
        r = kr.cmd_pd(link, self.args(pd_cmd="handback", confirm=True))
        self.assertEqual(r["verdict"], "no contract owned")

    def test_handback_parser_has_only_confirm(self):
        p = kr.build_parser()
        a = p.parse_args(["pd", "handback"])
        self.assertEqual((a.pd_cmd, a.confirm), ("handback", False))
        a = p.parse_args(["pd", "handback", "--confirm"])
        self.assertEqual(a.confirm, True)
        # the hand-back is lab-only: no --inline-style extra flags, and the other pd subcommands have no handback flag
        self.assertFalse(hasattr(p.parse_args(["pd", "reset"]), "confirm_only_marker"))
        for other in (["pd", "request", "1"], ["pd", "reset"], ["pd", "release"], ["pd", "status"]):
            with self.assertRaises(SystemExit):
                kr.build_parser().parse_args(other + ["--handback"])

    def test_handback_error_names_the_verdict(self):
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_HANDBACK, bytes([4]))
        self.assertIn("no contract owned", str(e))

    def test_attach_default_5000mv(self):
        # no target = 5 V; nothing above 5 V without --confirm
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        r = kr.cmd_pd(link, self.args(pd_cmd="attach"))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([136, 19])))
        self.assertEqual(r["target_mv"], 5000)
        self.assertEqual(r["target_ma"], 0)
        self.assertEqual(r["state"], "ready")

    def test_attach_custom_mv_and_ma(self):
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        r = kr.cmd_pd(link, self.args(pd_cmd="attach", mv=12000, ma=2000))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([224, 46, 208, 7])))
        self.assertEqual(r["target_mv"], 12000)
        self.assertEqual(r["target_ma"], 2000)

    def test_attach_confirm_sends_the_flag_byte(self):
        # [mv, ma, flags]: bit0 confirm (the PD_REQUEST bit); ma rides along as 0 when only the flag is set
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="attach", mv=9000, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([40, 35, 0, 0, 1])))
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="attach", mv=9000, ma=3000, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([40, 35, 184, 11, 1])))

    def test_attach_without_confirm_sends_no_flag_byte(self):
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        kr.cmd_pd(link, self.args(pd_cmd="attach", mv=9000, confirm=False))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([40, 35])))

    def refused(self, asked_mv, asked_ma, offered_ma, state="ready", mv=5000):
        """PD_TRIGGER_STATUS of a refused `pd attach`: the 42-byte form with the level and what there is of it."""
        head = bytes([kr.SINK_STATES.index(state), kr.SINK_RESULTS.index("not-offered"), 1, 0, 1]) + mv.to_bytes(2, "little")
        return head + bytes(29) + b"".join(v.to_bytes(2, "little") for v in (asked_mv, asked_ma, offered_ma))

    def test_attach_refuses_a_level_that_is_not_offered(self):
        def attach(trig, **kw):
            link = self.Link({kr.CMD_PD_ATTACH: trig, kr.CMD_PD_TRIGGER_STATUS: trig})
            return kr.cmd_pd(link, self.args(pd_cmd="attach", confirm=True, **kw))
        with self.assertRaises(kr.FcRefused) as e:
            attach(self.refused(24000, 0, 0), mv=24000)
        self.assertEqual(str(e.exception), "pd attach: 24000 mV is not offered; no Request for it was sent (now ready, 5000 mV)")
        with self.assertRaises(kr.FcRefused) as e:
            attach(self.refused(9000, 3000, 2000), mv=9000, ma=3000)
        self.assertEqual(str(e.exception), "pd attach: 9000 mV at 3000 mA is not offered (that voltage goes up to 2000 mA); "
                                           "no Request for it was sent (now ready, 5000 mV)")
        with self.assertRaises(kr.FcRefused):   # a current at 5 V can be refused too
            attach(self.refused(5000, 4000, 3000), mv=5000, ma=4000)

    def test_attach_status_names_the_refused_level(self):
        r = kr.decode_pd_trigger(self.refused(24000, 0, 0))
        self.assertEqual((r["result"], r["asked_mv"], r["offered_ma"]), ("not-offered", 24000, 0))
        self.assertIn("24000 mV asked, not offered", kr.render("pd", r))
        r = kr.decode_pd_trigger(self.refused(9000, 3000, 2000))
        self.assertIn("9000 mV at 3000 mA asked, not offered (up to 2000 mA)", kr.render("pd", r))
        self.assertEqual(kr.decode_pd_trigger(self.TRIG)["asked_mv"], 0)     # older firmware
        self.assertNotIn("not offered", kr.render("pd", kr.decode_pd_trigger(self.TRIG)))

    def test_attach_sends_the_asked_level_unclamped(self):
        # 50 V asked of a 36 V unit is refused by the K2, never lowered to its ceiling on the host
        link = self.Link({kr.CMD_PD_ATTACH: self.refused(50000, 0, 0), kr.CMD_PD_TRIGGER_STATUS: self.refused(50000, 0, 0)})
        with self.assertRaises(kr.FcRefused):
            kr.cmd_pd(link, self.args(pd_cmd="attach", mv=50000, confirm=True))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, (50000).to_bytes(2, "little") + bytes([0, 0, 1])))
        with self.assertRaises(kr.FcRefused) as e:   # does not fit the wire: refused here, nothing sent
            kr.cmd_pd(self.Link({}), self.args(pd_cmd="attach", mv=70000, confirm=True))
        self.assertIn("70000 mV", str(e.exception))

    def test_attach_with_a_cable_waits_for_the_level(self):
        trig = self.refused(28000, 0, 0)
        with mock.patch.object(kr, "_pd_attach_cable", return_value=kr.decode_pd_trigger(trig)):
            with self.assertRaises(kr.FcRefused):
                kr.cmd_pd(self.Link({}), self.args(pd_cmd="attach", mv=28000, cable="epr-50v", confirm=True))

    def test_attach_warns_when_older_firmware_took_another_level(self):
        # firmware before the refusal took the nearest offer: exit 0, but never a silent one
        def attach(mv, trig=self.TRIG):
            return kr.cmd_pd(self.Link({kr.CMD_PD_ATTACH: trig}), self.args(pd_cmd="attach", mv=mv, confirm=True))
        r = attach(24000)
        self.assertEqual((r["asked_mv"], r["mv"], r["level_met"]), (24000, 20000, False))
        self.assertEqual(kr.render("pd", r).splitlines()[-1], "WARNING: asked 24000 mV, the port is at 20000 mV")
        met = attach(20000)
        self.assertEqual((met["asked_mv"], met["level_met"]), (20000, True))
        self.assertNotIn("WARNING", kr.render("pd", met))
        self.assertIs(attach(20050)["level_met"], True)   # an AVS level between two steps is asked as the step below
        # no contract at all: above 5 V that is not the level either; at 5 V the attach is only not over yet
        idle = bytes(13)
        none = attach(9000, idle)
        self.assertIs(none["level_met"], False)
        self.assertIn("WARNING: asked 9000 mV, no contract (idle)", kr.render("pd", none))
        soon = attach(5000, idle)
        self.assertIsNone(soon["level_met"])
        self.assertNotIn("WARNING", kr.render("pd", soon))

    def test_attach_refusals_name_the_reason(self):
        e = kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_ATTACH, bytes([5]))
        self.assertIn("inline: a live sink is attached", str(e))     # inline: no Rd, no TX
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_ATTACH, bytes([6]))
        self.assertIn("busy", str(e))
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_ATTACH, bytes([6, 3]))   # the gate is named, as for pd request
        self.assertIn("identify running", str(e))
        e = kr.RemoteError(kr.STATUS_NEED_CONFIRM, kr.CMD_PD_ATTACH, bytes([0]))
        self.assertIn("needs --confirm", str(e))

    # ---- `pd attach --cable` ----
    class CableLink:
        """PD_TRIGGER_STATUS answers from a list (the last one repeats); PD_ATTACH answers the first one still detached."""
        def __init__(self, *status):
            self.status, self.calls = list(status), []

        def call(self, cmd, data=b""):
            self.calls.append((cmd, bytes(data)))
            if cmd == kr.CMD_PD_ATTACH:
                return types.SimpleNamespace(payload=self.status[0])
            return types.SimpleNamespace(payload=self.status.pop(0) if len(self.status) > 1 else self.status[0])

    @staticmethod
    def snap(cable=0, asked=0, detached=0, state=5, length=36, pos=0, seq=0):
        return (bytes([state]) + bytes(3) + bytes([pos]) + bytes(28) + bytes([detached, cable, asked]) + bytes(6)
                + seq.to_bytes(2, "little"))[:length]

    def cable_attach(self, link, text="epr-50v", **kw):
        now = iter(range(1000))
        return kr._pd_attach_cable(link, text, 5000, 0, False, sleep=lambda s: None, clock=lambda: next(now) * 0.5)

    def test_attach_cable_sends_the_byte_and_waits_for_the_attach(self):
        link = self.CableLink(self.snap(detached=1, cable=2, state=0), self.snap(detached=1, cable=2, state=0),
                              self.snap(cable=2, state=3), self.snap(cable=2, asked=1))
        r = self.cable_attach(link)
        self.assertEqual(link.calls[0], (kr.CMD_PD_TRIGGER_STATUS, b""))   # asked before a byte an old K2 would ignore
        self.assertEqual(link.calls[1], (kr.CMD_PD_ATTACH, (5000).to_bytes(2, "little") + bytes([0, 0, 0, 2])))
        self.assertEqual((r["cable"], r["cable_asked"], r["detached"], r["state"]), ("epr-50v", True, False, "ready"))
        self.assertIn("cable=epr-50v (charger asked it)", kr.render("pd", {"pd_cmd": "attach", **r}))

    def test_attach_cable_is_never_silently_dropped(self):
        old = self.CableLink(self.snap(length=34))
        with self.assertRaisesRegex(kr.FcRefused, "not supported by this firmware"):
            self.cable_attach(old)
        self.assertNotIn(kr.CMD_PD_ATTACH, [c for c, _ in old.calls])
        dropped = self.CableLink(self.snap(), self.snap(cable=2, state=3), self.snap(cable=0))
        with self.assertRaisesRegex(kr.FcRefused, "'epr-50v' was dropped"):
            self.cable_attach(dropped)
        stuck = self.CableLink(self.snap(cable=2, detached=1, state=0))
        with self.assertRaisesRegex(kr.FcRefused, "still detached"):
            self.cable_attach(stuck)
        with self.assertRaisesRegex(kr.FcRefused, "--cable takes"):
            self.cable_attach(self.CableLink(self.snap()), "5a")

    def test_cable_words_and_bytes(self):
        for text, byte in (("none", 0), ("generic", 1), ("epr-50v", 2), ("builtin:epr-50v", 2), ("1", 2), ("xiaomi-6a", 3),
                           ("oneplus", 5), ("3", 5), ("4", 5)):
            self.assertEqual(kr.parse_port_cable(text), byte, text)
        self.assertIsNone(kr.parse_port_cable("saved:1"))
        self.assertEqual([kr.cable_name(b) for b in (0, 1, 2, 3, 5, 0xFF)],
                         ["none", "generic", "epr-50v", "xiaomi-6a", "oneplus", "other"])
        a = kr.build_parser().parse_args(["pd", "attach", "--cable", "none"])
        self.assertEqual((a.pd_cmd, a.cable, a.mv), ("attach", "none", 5000))
        for n, name in ((34, "none"), (36, "epr-50v")):
            self.assertEqual(kr.decode_pd_trigger(self.snap(cable=2, length=n))["cable"], name)

    def test_the_lenovo_cable_is_a_built_in_everywhere(self):
        for slug, bid, label in (("lenovo-135w", 8, "Lenovo 135W"), ("lenovo-140w", 9, "Lenovo 140W"),
                                 ("lenovo-150w", 10, "Lenovo 150W"), ("lenovo-170w", 11, "Lenovo 170W")):
            self.assertEqual(kr.parse_port_cable(slug), bid + 1)
            self.assertEqual(kr.parse_port_cable(f"builtin:{bid}"), bid + 1)
            self.assertEqual(kr.cable_name(bid + 1), slug)
            self.assertEqual(kr.parse_cable(f"builtin:{slug}"), (1, bid))
            self.assertEqual(kr.spoof_target(slug, "spoof")[1], bid)
            self.assertEqual(kr.BUILTIN_LABELS[bid], label)
            self.assertIn(bid, kr.DIALOG_BUILTINS)
        # the numbers that were: unchanged
        self.assertEqual([kr.BUILTIN_NAMES[n] for n in ("generic", "epr-50v", "xiaomi-6a", "oneplus")], [0, 1, 2, 4])

    def test_attach_saved_cable(self):
        link = self.CableLink(self.snap(detached=1, cable=0xFF, state=0), self.snap(cable=0xFF, asked=1, pos=1))
        r = self.cable_attach(link, "saved:258")
        self.assertEqual(link.calls[1], (kr.CMD_PD_ATTACH, (5000).to_bytes(2, "little") + bytes([0, 0, 0, 0xFE, 2, 1])))
        self.assertEqual((r["cable"], r["cable_asked"]), ("saved:258", True))
        self.assertIn("cable=saved:258 (charger asked it)", kr.render("pd", {"pd_cmd": "attach", **r}))
        with self.assertRaisesRegex(kr.FcRefused, "--cable takes"):
            self.cable_attach(self.CableLink(self.snap()), "saved:0")

    def test_a_saved_cable_is_named_by_its_id(self):
        named = self.snap(cable=0xFF, asked=1, pos=1, length=44, seq=258)
        r = kr.decode_pd_trigger(named)
        self.assertEqual(r["cable"], "saved:258")
        self.assertIn("cable=saved:258 (charger asked it)", kr.render("pd", {"pd_cmd": "status", **r}))
        # older firmware, or a clone armed by `emarker spoof` (no id): "other", as before
        for st in (self.snap(cable=0xFF), self.snap(cable=0xFF, length=42), self.snap(cable=0xFF, length=44)):
            self.assertEqual(kr.decode_pd_trigger(st)["cable"], "other")
        r = self.cable_attach(self.CableLink(self.snap(detached=1, cable=0xFF, state=0), named), "saved:258")
        self.assertEqual(r["cable"], "saved:258")
        other = self.snap(cable=0xFF, asked=1, pos=1, length=44, seq=7)
        with self.assertRaisesRegex(kr.FcRefused, "'saved:258' was dropped, the port has 'saved:7'"):
            self.cable_attach(self.CableLink(self.snap(), other), "saved:258")

    def test_attach_saved_cable_refusals(self):
        class Refusing(self.CableLink):
            def __init__(link, status, payload, *snaps):
                super().__init__(*snaps)
                link.status_code, link.payload = status, payload

            def call(link, cmd, data=b""):
                if cmd == kr.CMD_PD_ATTACH:
                    raise kr.RemoteError(link.status_code, cmd, link.payload)
                return super().call(cmd, data)

        with self.assertRaisesRegex(kr.FcRefused, "no saved cable 7"):
            self.cable_attach(Refusing(kr.STATUS_BAD_ARG, bytes([0]), self.snap()), "saved:7")
        with self.assertRaisesRegex(kr.FcRefused, "newer firmware"):
            self.cable_attach(Refusing(kr.STATUS_BAD_LENGTH, b"", self.snap()), "saved:7")
        with self.assertRaisesRegex(kr.RemoteError, "spoof is armed"):
            self.cable_attach(Refusing(kr.STATUS_BUSY, bytes([8]), self.snap()), "saved:7")

    def test_status_says_the_charger_did_not_ask_for_the_cable(self):
        def line(**kw):
            return kr.render("pd", {"pd_cmd": "status", **kr.decode_pd_trigger(self.snap(**kw))})
        self.assertIn("cable=epr-50v (charger did not ask for it)", line(cable=2, pos=1))
        self.assertIn("cable=epr-50v (charger asked it)", line(cable=2, pos=1, asked=1))
        self.assertNotIn("ask", line(cable=2))                      # no list yet: it may still ask
        self.assertNotIn("ask", line(cable=2, pos=1, detached=1))
        self.assertNotIn("NOTE", line(cable=2, pos=1))              # the advice goes with `pd attach`

    def test_attach_without_cable_says_how_to_put_the_ra_on(self):
        def attach(*snaps):
            link = self.CableLink(*snaps)
            return kr.cmd_pd(link, self.args(pd_cmd="attach", mv=5000)), link
        # `emarker spoof 1` then `pd attach`: waits for the list, then says it in words
        r, link = attach(self.snap(cable=0xFF, state=1), self.snap(cable=0xFF, pos=1))
        out = kr.render("pd", r)
        self.assertIn("cable=other (charger did not ask for it)", out)
        self.assertIn("NOTE: `emarker spoof` puts no Ra on", out)
        self.assertIn("`emarker spoof off`, then `pd attach --cable saved:N`", out)
        r, _ = attach(self.snap(cable=2, pos=1))
        self.assertIn("`pd attach --cable epr-50v`", kr.render("pd", r))
        r, link = attach(self.snap(cable=2, asked=1, pos=1))
        self.assertNotIn("NOTE", kr.render("pd", r))
        r, link = attach(self.snap(pos=1))                          # no cable: nothing to wait for, nothing to say
        self.assertEqual(len(link.calls), 1)
        self.assertNotIn("NOTE", kr.render("pd", r))

    def test_attach_cable_refusals_name_the_reason(self):
        for code, text in ((8, "spoof is armed"), (9, "straight in the top port"), (10, "powered from this port"), (11, "pinned Rd"),
                           (40, "(reason 40)")):
            self.assertIn(text, str(kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_ATTACH, bytes([code]))))

    def test_pd_err_names_cover_the_firmware_enum(self):
        import re
        hdr = cxx_names.read(ROOT / "include/k2/pd/pd_sink.hpp")
        enum = re.search(r"enum class Err[^{]*\{([^}]*)\}", hdr).group(1).split(",")
        self.assertEqual(len(enum), len(kr.PD_ERRS))

    def test_detach_word(self):
        link = self.Link({kr.CMD_PD_DETACH: bytes([0]) + (123456).to_bytes(4, "little") + (20010).to_bytes(2, "little")})
        r = kr.cmd_pd(link, self.args(pd_cmd="detach"))
        self.assertEqual(link.calls, [(kr.CMD_PD_DETACH, b"")])   # one frame: no trigger status read behind it
        self.assertEqual(r, {"pd_cmd": "detach", "result": "detached", "t_ms": 123456, "vbus_mv": 20010})
        self.assertIn("detached at K2 t=123456 ms, VBUS was 20.01 V", kr.render("pd", r))
        link = self.Link({kr.CMD_PD_DETACH: bytes([1]) + (123456).to_bytes(4, "little") + bytes(2)})
        r = kr.cmd_pd(link, self.args(pd_cmd="detach"))
        self.assertEqual(r["result"], "already detached")
        self.assertNotIn("VBUS was", kr.render("pd", r))

    def test_detach_refusal_and_old_firmware_are_told_apart(self):
        def refused(status, payload):
            class Link:
                def call(_, cmd, data=b""):
                    raise kr.RemoteError(status, cmd, payload)
            with self.assertRaises(kr.PdDetachRefused) as c:
                kr.cmd_pd(Link(), self.args(pd_cmd="detach"))
            return c.exception.result, str(c.exception)
        for code, why in enumerate(kr.PD_DETACH_RESULTS[2:], 2):
            result, text = refused(kr.STATUS_BUSY, bytes([code]))
            self.assertEqual(result, {"pd_cmd": "detach", "result": "refused", "reason": why})
            self.assertIn(why, text)
            self.assertIn("nothing changed", text)
        result, text = refused(kr.STATUS_UNKNOWN_CMD, b"")
        self.assertEqual(result, {"pd_cmd": "detach", "result": "not-supported"})
        self.assertIn("not supported", text)

    def test_detach_parses_and_the_snapshot_says_detached(self):
        a = kr.build_parser().parse_args(["--json", "pd", "detach"])
        self.assertEqual((a.command, a.pd_cmd, a.json), ("pd", "detach", True))
        self.assertFalse(kr.decode_pd_trigger(bytes(33))["detached"])      # older firmware
        self.assertFalse(kr.decode_pd_trigger(bytes(34))["detached"])
        r = kr.decode_pd_trigger(bytes(33) + b"\x01")
        self.assertTrue(r["detached"])
        self.assertIn("detached by command", kr.render("pd", {"pd_cmd": "status", **r}))
        state = bytearray(57)
        state[54] = 0x80
        st = kr.decode_state(bytes(state))
        self.assertTrue(st["pd_detached"])
        self.assertFalse(st["survey"]["running"])
        self.assertFalse(st["cable_kept_3a"])
        state[54] = 0x04
        self.assertTrue(kr.decode_state(bytes(state))["cable_kept_3a"])

    def test_the_request_ceiling_per_monitor(self):
        self.assertEqual(kr.request_ceiling_mv("INA237"), 48000)
        self.assertEqual(kr.request_ceiling_mv("INA226"), 36000)
        self.assertEqual(kr.request_ceiling_mv(None), 36000)

    def test_attach_only_mv_no_ma(self):
        link = self.Link({kr.CMD_PD_ATTACH: self.TRIG})
        r = kr.cmd_pd(link, self.args(pd_cmd="attach", mv=15000))
        self.assertEqual(link.calls[0], (kr.CMD_PD_ATTACH, bytes([152, 58])))
        self.assertEqual(r["target_mv"], 15000)
        self.assertEqual(r["target_ma"], 0)

    def test_parser(self):
        a = kr.build_parser().parse_args(["pd", "request", "3", "--mv", "9000", "--confirm"])
        self.assertEqual((a.pos, a.mv, a.confirm), (3, 9000, True))
        a = kr.build_parser().parse_args(["identify-device", "--confirm"])
        self.assertTrue(a.confirm)
        self.assertEqual(kr.ACTIONS["identify"], 6)
        self.assertEqual(kr.ACTIONS["twin-save"], 7)   # remote::kActionTwinSave
        a = kr.build_parser().parse_args(["action", "twin-save", "--confirm"])
        self.assertEqual((a.name, a.confirm), ("twin-save", True))
        a = kr.build_parser().parse_args(["pd", "attach"])
        self.assertEqual((a.pd_cmd, a.mv, a.ma, a.confirm), ("attach", 5000, 0, False))
        a = kr.build_parser().parse_args(["pd", "attach", "12000", "--confirm"])
        self.assertEqual((a.pd_cmd, a.mv, a.ma, a.confirm), ("attach", 12000, 0, True))
        a = kr.build_parser().parse_args(["pd", "attach", "15000", "2000"])
        self.assertEqual((a.pd_cmd, a.mv, a.ma, a.confirm), ("attach", 15000, 2000, False))

    IDENT_RUN = bytes([1, 1, 0, 0, 0, 0, 0, 0, 0, 0])
    IDENT_DONE = bytes([2, 6, 0x0B, 0x24, 1, 1, 0x00, 0x00, 0x20, 0x31, 0x2C, 0x91, 0x01, 0x00])
    IDENTITY = bytes([0, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0]) + b"Apple\x00iPad"
    # op 3: ok 0x40B (identity, svids, sink-cap, sink-cap-ext), skipped 0x24, dual-role toggle + sink PDO, a 24-byte SKEDB
    SKEDB = bytes([0x16, 0x07, 0x60, 0x50, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0x23, 1, 15, 33, 0, 0, 0])
    IDENT_EXT = bytes([0x0B, 0x04, 0x24, 0x00, 3, 24]) + SKEDB

    def test_identify_polls_until_done(self):
        replies = [self.IDENT_RUN, self.IDENT_RUN, self.IDENT_DONE]

        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                if cmd == kr.CMD_IDENTIFY_DEVICE and payload == bytes([kr.ID_OP_EXT]):
                    return kr.Response(cmd, 0, 0, self.IDENT_EXT)
                if cmd == kr.CMD_IDENTIFY_DEVICE:
                    return kr.Response(cmd, 0, 0, replies.pop(0))
                return kr.Response(cmd, 0, 0, self.IDENTITY)
        link = L({})
        naps = []
        out = kr.cmd_identify_device(link, self.args(confirm=False, wait=5), sleep=naps.append)
        self.assertEqual(link.calls[0], (kr.CMD_IDENTIFY_DEVICE, bytes([1])))
        self.assertEqual(link.calls[1], (kr.CMD_IDENTIFY_DEVICE, bytes([0])))
        self.assertEqual(out["identify"]["state"], "done")
        self.assertEqual(link.calls[3], (kr.CMD_IDENTIFY_DEVICE, bytes([kr.ID_OP_EXT])))
        self.assertEqual(out["identify"]["answered"], ["identity", "svids", "sink-cap", "sink-cap-ext"])
        self.assertEqual(out["identify"]["no_answer"], ["modes", "revision"])
        self.assertEqual((out["identify"]["dual_role"], out["identify"]["dual_role_why"]), (True, ["cc-toggle", "sink-pdo"]))
        self.assertEqual(out["identify"]["sink_ext"], self.SKEDB.hex())
        s = out["identify"]["skedb"]
        self.assertEqual((s["spr_min_w"], s["spr_op_w"], s["spr_max_w"], s["modes"]), (1, 15, 33, ["PPS", "VBUS powered", "AVS"]))
        text = kr.render("identify-device", out)
        self.assertIn("dual-role (cc-toggle, sink-pdo)", text)
        self.assertIn("SPR PDP min 1W op 15W max 33W", text)
        self.assertEqual(out["identify"]["sink_pdos"], [0x0001912C])
        self.assertEqual(out["identity"]["vendor"], "Apple")
        self.assertEqual(len(naps), 2)
        self.assertIn("Apple", kr.render("identify-device", out))

    def test_identify_old_firmware_refuses_op_3(self):
        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                if cmd == kr.CMD_IDENTIFY_DEVICE and payload == bytes([kr.ID_OP_EXT]):
                    raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
                if cmd == kr.CMD_IDENTIFY_DEVICE:
                    return kr.Response(cmd, 0, 0, self_done)
                return kr.Response(cmd, 0, 0, self_identity)
        self_done, self_identity = self.IDENT_DONE, self.IDENTITY
        out = kr.cmd_identify_device(L({}), self.args(confirm=False, wait=1), sleep=lambda s: None)
        self.assertEqual(out["identify"]["answered"], ["identity", "svids", "sink-cap"])
        self.assertNotIn("dual_role", out["identify"])
        self.assertNotIn("dual-role", kr.render("identify-device", out))

    def test_identify_confirm_uses_op_2(self):
        link = self.Link({kr.CMD_IDENTIFY_DEVICE: self.IDENT_DONE, kr.CMD_GET_IDENTITY: self.IDENTITY})
        kr.cmd_identify_device(link, self.args(confirm=True, wait=1), sleep=lambda s: None)
        self.assertEqual(link.calls[0][1], bytes([2]))

    REREAD_RUN = bytes([1, 1, 15, 1, 0, 6, 0, 0, 0])
    REREAD_DONE = bytes([2, 7, 15, 15, 0, 6, 7, 1, 1])   # step 7 = RereadStep::Done

    def test_reread_decodes_the_status(self):
        d = kr.decode_reread(self.REREAD_DONE)
        self.assertEqual((d["state"], d["step"], d["mask"]), ("done", "done", 15))
        self.assertEqual(d["answered"], ["caps-ext", "identity", "svids", "get-cap"])
        self.assertEqual(d["skipped"], [])
        self.assertEqual((d["pdos_before"], d["pdos_last"], d["caps_rx"], d["avs"]), (6, 7, 1, True))
        r = kr.decode_reread(bytes([2, 7, 8, 0, 8, 6, 0, 0, 0]))
        self.assertEqual((r["answered"], r["skipped"], r["avs"]), ([], ["get-cap"], False))
        with self.assertRaises(kr.FrameError):
            kr.decode_reread(self.REREAD_DONE[:8])

    def test_reread_starts_with_the_mask_then_polls_until_done(self):
        replies = [self.REREAD_RUN, self.REREAD_RUN, self.REREAD_DONE]

        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                return kr.Response(cmd, 0, 0, replies.pop(0))
        link = L({})
        naps = []
        out = kr.cmd_pd_reread(link, self.args(mask=8, wait=5), sleep=naps.append)
        self.assertEqual(link.calls[0], (kr.CMD_PD_REREAD, bytes([1, 8])))
        self.assertEqual(link.calls[1], (kr.CMD_PD_REREAD, bytes([0])))
        self.assertEqual(out["state"], "done")
        self.assertEqual(len(naps), 2)
        text = kr.render("pd-reread", out)
        self.assertIn("pdos 6 -> 7", text)
        self.assertIn("avs=yes", text)

    def test_reread_lab_ops_pin_and_relook(self):
        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                return kr.Response(cmd, 0, 0, self.REREAD_DONE)
        link = L({})
        out = kr.cmd_pd_reread(link, self.args(mask=None, wait=1, pin=2, no_run=True), sleep=lambda s: None)
        self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([6, 2]))])   # op 6: pin the Rd on CC2, no run
        self.assertEqual(out["state"], "done")
        link = L({})
        kr.cmd_pd_reread(link, self.args(mask=None, wait=1, pin=0, no_run=True), sleep=lambda s: None)
        self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([6, 0]))])   # 0 releases it
        link = L({})
        kr.cmd_pd_reread(link, self.args(mask=None, wait=1, relook=True), sleep=lambda s: None)
        self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([7]))])      # op 7: Soft_Reset, Rd kept
        for ms, step in ((30, 3), (5, 1), (100000, 255)):                   # op 8: the Rd glitch in 10 ms steps, clamped to 1..255
            link = L({})
            kr.cmd_pd_reread(link, self.args(mask=None, wait=1, rd_glitch=ms), sleep=lambda s: None)
            self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([8, step]))])

    def test_reread_line_no_run_only_sets_the_line(self):
        # `--line N --no-run` (and `--line 0 --no-run`, which clears the forced line) must send op 4 and nothing else: it
        # used to fall through and start a run (op 1) although --no-run was given (hardware 2026-11-11).
        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                return kr.Response(cmd, 0, 0, self.REREAD_DONE)
        for line in (0, 1, 2):
            link = L({})
            out = kr.cmd_pd_reread(link, self.args(mask=None, wait=1, line=line, no_run=True), sleep=lambda s: None)
            self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([4, line]))])
            self.assertEqual(out["state"], "done")
        link = L({})   # without --no-run the run goes on after the line is set, as documented
        kr.cmd_pd_reread(link, self.args(mask=None, wait=1, line=0), sleep=lambda s: None)
        self.assertEqual([c[1][:1] for c in link.calls[:2]], [bytes([4]), bytes([1])])

    def test_reread_refusal_names_the_owner(self):
        # `pd-reread --abort` (and a start) answer Busy while a charger test, PD Stress or twin run owns the link or a far
        # sink is inline: the text says so and that nothing was changed.
        text = str(kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_REREAD))
        self.assertIn("owns the link", text)
        self.assertIn("inline", text)
        self.assertIn("nothing was changed", text)
        self.assertNotIn("owns the link", str(kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_PD_REREAD)))

    def test_reread_decodes_the_attach_flags(self):
        a = kr.decode_reread(bytes([1, 0, 15, 0, 0, 0, 0, 0, 2]))   # waiting for the contract
        self.assertEqual((a["state"], a["attaching"], a["attach_failed"], a["avs"]), ("running", True, False, False))
        self.assertIn("attaching", kr.render("pd-reread", a))
        f = kr.decode_reread(bytes([2, 7, 15, 0, 15, 0, 0, 0, 4]))   # no contract in time, nothing sent
        self.assertEqual((f["state"], f["attaching"], f["attach_failed"]), ("done", False, True))
        self.assertIn("no contract", kr.render("pd-reread", f))
        self.assertNotIn("no contract", kr.render("pd-reread", kr.decode_reread(self.REREAD_DONE)))

    def test_reread_keeps_polling_while_attaching_and_abort_sends_op_2(self):
        attach = bytes([1, 0, 15, 0, 0, 0, 0, 0, 2])
        replies = [attach, attach, self.REREAD_DONE]

        class L(self.Link):
            def call(s, cmd, payload=b""):
                s.calls.append((cmd, bytes(payload)))
                return kr.Response(cmd, 0, 0, replies.pop(0))
        link = L({})
        out = kr.cmd_pd_reread(link, self.args(mask=None, wait=30), sleep=lambda s: None)
        self.assertEqual(out["state"], "done")
        self.assertEqual(len(link.calls), 3)
        self.assertGreaterEqual(kr.REREAD_POLL_S, 12.0)   # attach 8 s + settle 1 s + steps 2.5 s
        link2 = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
        kr.cmd_pd_reread(link2, self.args(mask=None, wait=1, abort=True), sleep=lambda s: None)
        self.assertEqual(link2.calls, [(kr.CMD_PD_REREAD, bytes([2]))])
        self.assertTrue(kr.build_parser().parse_args(["pd-reread", "--abort"]).abort)

    def test_reread_default_mask_and_parser(self):
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
        kr.cmd_pd_reread(link, self.args(mask=None, wait=1), sleep=lambda s: None)
        self.assertEqual(link.calls[0][1], bytes([1, 15]))
        a = kr.build_parser().parse_args(["pd-reread", "--mask", "0x08"])
        self.assertEqual(a.mask, 8)
        a = kr.build_parser().parse_args(["pd-reread"])
        self.assertIsNone(a.mask)
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["pd-reread", "--mask", "32"])

    def test_reread_sets_the_sink_cap_ext_answer_before_the_run(self):
        for name, mode in (("silent", 0), ("skedb", 1), ("not-supported", 2)):
            link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
            kr.cmd_pd_reread(link, self.args(mask=8, wait=1, sink_cap_ext=name), sleep=lambda s: None)
            self.assertEqual(link.calls[0], (kr.CMD_PD_REREAD, bytes([3, mode])))
            self.assertEqual(link.calls[1], (kr.CMD_PD_REREAD, bytes([1, 8])))
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})   # not asked for: no op 3 call
        kr.cmd_pd_reread(link, self.args(mask=8, wait=1), sleep=lambda s: None)
        self.assertEqual(link.calls[0][1], bytes([1, 8]))
        a = kr.build_parser().parse_args(["pd-reread", "--sink-cap-ext", "skedb"])
        self.assertEqual(a.sink_cap_ext, "skedb")
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["pd-reread", "--sink-cap-ext", "bogus"])

    def test_reread_forces_the_cc_line_before_the_run_and_leaves_it_set(self):
        for line in (0, 1, 2):
            link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
            kr.cmd_pd_reread(link, self.args(mask=8, wait=1, line=line), sleep=lambda s: None)
            self.assertEqual(link.calls[0], (kr.CMD_PD_REREAD, bytes([4, line])))
            self.assertEqual(link.calls[1], (kr.CMD_PD_REREAD, bytes([1, 8])))
            self.assertEqual([c[1][0] for c in link.calls[2:]], [])   # stays set: for a charger test START as well
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})   # not asked for: no op 4 call at all
        kr.cmd_pd_reread(link, self.args(mask=8, wait=1), sleep=lambda s: None)
        self.assertEqual([c[1][0] for c in link.calls], [1])
        self.assertEqual(kr.build_parser().parse_args(["pd-reread", "--line", "1"]).line, 1)
        self.assertIsNone(kr.build_parser().parse_args(["pd-reread"]).line)
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["pd-reread", "--line", "3"])

    def test_reread_ra_mode_is_set_before_the_run_and_off_starts_nothing(self):
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
        kr.cmd_pd_reread(link, self.args(mask=8, wait=1, ra="on", line=2), sleep=lambda s: None)
        self.assertEqual(link.calls[0], (kr.CMD_PD_REREAD, bytes([5, 1])))
        self.assertEqual(link.calls[1], (kr.CMD_PD_REREAD, bytes([4, 2])))
        self.assertEqual(link.calls[2], (kr.CMD_PD_REREAD, bytes([1, 8])))
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})
        kr.cmd_pd_reread(link, self.args(mask=8, wait=1, ra="off"), sleep=lambda s: None)
        self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([5, 0]))])
        link = self.Link({kr.CMD_PD_REREAD: self.REREAD_DONE})   # --no-run: the mode only (charger test START follows)
        kr.cmd_pd_reread(link, self.args(mask=8, wait=1, ra="on", no_run=True), sleep=lambda s: None)
        self.assertEqual(link.calls, [(kr.CMD_PD_REREAD, bytes([5, 1]))])
        self.assertTrue(kr.decode_reread(bytes([2, 7, 8, 0, 8, 6, 0, 0, 8]))["ra"])
        self.assertIn(" ra", kr.render("pd-reread", kr.decode_reread(bytes([2, 7, 8, 0, 8, 6, 0, 0, 8]))))
        self.assertEqual(kr.build_parser().parse_args(["pd-reread", "--ra", "on"]).ra, "on")
        self.assertIsNone(kr.build_parser().parse_args(["pd-reread"]).ra)
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["pd-reread", "--ra", "maybe"])

    APPLE_HEAD_RUN = bytes([1, 0, 0, 0, 6])     # armed, why=running
    APPLE_HEAD_DONE = bytes([0, 1, 16, 16, 6])   # done, 16 reads, 16 ok
    APPLE_FIELDS = [b"Apple Inc.", b"30W USB-C Power Adapter", b"01030054", b"1.0", b"0x7003", b"TESTSERIAL0000000"]

    def _apple_link(self, head):
        link = self.Link({})
        def call(cmd, payload=b""):
            link.calls.append((cmd, bytes(payload)))
            if payload[:1] == b"\x01":
                return kr.Response(cmd, 0, 0, head)   # arm replies the header
            part = payload[1] if len(payload) > 1 else 0
            if part == 0:
                return kr.Response(cmd, 0, 0, head)
            return kr.Response(cmd, 0, 0, bytes([part]) + self.APPLE_FIELDS[part - 1] + b"\x00")
        link.call = call
        return link

    def test_apple_read_decodes_header_fields_and_renders(self):
        link = self._apple_link(self.APPLE_HEAD_DONE)
        out = kr.cmd_apple_read(link, self.args(wait=1), sleep=lambda s: None, clock=lambda: 100.0)
        self.assertEqual(link.calls[0], (kr.CMD_APPLE_READ, bytes([1])))          # arm first
        self.assertEqual(link.calls[1], (kr.CMD_APPLE_READ, bytes([0, 0])))        # then the header
        self.assertEqual((out["why"], out["reads"], out["ok"]), ("done", 16, 16))
        self.assertEqual(out["maker"], "Apple Inc.")
        self.assertEqual(out["product"], "30W USB-C Power Adapter")
        self.assertEqual(out["serial"], "TESTSERIAL0000000")                      # a made-up serial in tests only
        text = kr.render("apple-read", out)
        self.assertIn("done reads=16 ok=16", text)
        self.assertIn("product: 30W USB-C Power Adapter", text)
        d = kr.decode_apple_read_head(self.APPLE_HEAD_DONE)
        self.assertEqual((d["armed"], d["why"], d["nfields"]), (False, "done", 6))
        with self.assertRaises(kr.FrameError):
            kr.decode_apple_read_head(self.APPLE_HEAD_DONE[:4])
        with self.assertRaises(kr.FrameError):
            kr.decode_apple_read_field(bytes([3, b"x"[0], 0]), 2)   # wrong part
        self.assertEqual(kr.build_parser().parse_args(["apple-read"]).wait, kr.APPLE_POLL_S)

    def test_apple_read_polls_while_running_then_reads_the_fields(self):
        heads = [self.APPLE_HEAD_RUN, self.APPLE_HEAD_RUN, self.APPLE_HEAD_DONE]
        link = self._apple_link(self.APPLE_HEAD_DONE)
        def call(cmd, payload=b""):
            link.calls.append((cmd, bytes(payload)))
            if payload[:1] == b"\x01":
                return kr.Response(cmd, 0, 0, heads[0])
            if payload == bytes([0, 0]) and len(heads) > 1:
                return kr.Response(cmd, 0, 0, heads.pop(0))
            if payload == bytes([0, 0]):
                return kr.Response(cmd, 0, 0, self.APPLE_HEAD_DONE)
            part = payload[1]
            return kr.Response(cmd, 0, 0, bytes([part]) + self.APPLE_FIELDS[part - 1] + b"\x00")
        link.call = call
        ticks = iter([100.0, 100.1, 100.2, 100.3, 100.4, 100.5, 100.6, 100.7, 100.8, 100.9])
        out = kr.cmd_apple_read(link, self.args(wait=8), sleep=lambda s: None, clock=lambda: next(ticks))
        self.assertEqual(out["why"], "done")
        self.assertGreaterEqual(len([c for c in link.calls if c[1] == bytes([0, 0])]), 2)   # polled while running
        with self.assertRaises(kr.RemoteError) as cm:
            raise kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_APPLE_READ, bytes([1]))
        self.assertIn("inline", str(cm.exception))


class PageMap(unittest.TestCase):
    """The remote's page names and indices follow the firmware enums in include/k2/ui/ui_types.hpp."""

    @staticmethod
    def enum_names(name):
        import re
        src = cxx_names.read(ROOT / "include" / "k2" / "ui" / "ui_types.hpp")
        body = re.search(r"enum class %s\s*:\s*uint8_t\s*\{([^}]*)\}" % name, src).group(1)
        return [n.strip().lower() for n in body.split(",") if n.strip() and n.strip() != "Count"]

    def test_rotation_pages_match_the_firmware_enum(self):
        pages = self.enum_names("Page")
        self.assertEqual(kr.PAGES[:kr.ROTATION_PAGES], pages)
        self.assertEqual(kr.ROTATION_PAGES, len(pages))

    def test_menus_follow_the_rotation_pages(self):
        menus = self.enum_names("Menu")
        self.assertEqual([m for m in kr.PAGES[kr.ROTATION_PAGES:]], menus)

    def test_page_name_and_index_agree(self):
        for i, n in enumerate(self.enum_names("Page")):
            self.assertEqual(kr.page_index(n), i)
            self.assertEqual(kr.page_index(str(i)), i)
            self.assertEqual(kr.page_name(i), n)

    def test_page_rejects_unknown(self):
        for bad in ("match", "8", "-1", "toolz"):
            with self.assertRaises(ValueError):
                kr.page_index(bad)

    def test_page_accepts_the_connection_tab_form(self):
        # "connection sink" is the long form of the Connection tab name "sink"; the short form keeps working.
        self.assertEqual(kr.page_index("connection source"), kr.CONN_ALIAS_BASE)
        self.assertEqual(kr.page_index("connection cable"), kr.CONN_ALIAS_BASE + 1)
        self.assertEqual(kr.page_index("connection sink"), kr.CONN_ALIAS_BASE + 2)
        self.assertEqual(kr.page_index("Connection  Sink"), kr.CONN_ALIAS_BASE + 2)
        self.assertEqual(kr.page_index("connection"), kr.PAGES.index("connection"))
        self.assertEqual(kr.page_index("sink"), kr.CONN_ALIAS_BASE + 2)
        with self.assertRaises(ValueError):
            kr.page_index("connection bogus")


class ChargerSweepCli(unittest.TestCase):
    """`charger-sweep on|off` and `charger-avs-sweep on|off`: turn the PPS / AVS deep sweep of the NEXT charger
    run on or off (the firmware commands 0x0F / 0x54, opt-in, never in a preset)."""

    class Link:
        def __init__(self, replies):
            self.replies, self.sent = list(replies), []

        def call(self, cmd, payload=b""):
            self.sent.append((cmd, bytes(payload)))
            return kr.Response(cmd, len(self.sent), 0, self.replies.pop(0))

    def invoke(self, argv, replies):
        link = self.Link(replies)
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS[a.command](link, a), link

    def test_avs_sweep_on_sends_0x54_with_one(self):
        r, link = self.invoke(["charger-avs-sweep", "on"], [bytes([1])])
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_AVS_SWEEP, b"\x01")])
        self.assertEqual(r, {"avs_sweep": True})

    def test_avs_sweep_off_sends_zero(self):
        r, link = self.invoke(["charger-avs-sweep", "off"], [bytes([0])])
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_AVS_SWEEP, b"\x00")])
        self.assertEqual(r, {"avs_sweep": False})

    def test_scp_sweep_sends_0x5e(self):
        for state, byte in (("on", 1), ("off", 0)):
            r, link = self.invoke(["charger-scp-sweep", state], [bytes([byte])])
            self.assertEqual(link.sent, [(kr.CMD_CHARGER_SCP_SWEEP, bytes([byte]))])
            self.assertEqual(r, {"scp_sweep": bool(byte)})

    def test_pps_sweep_on_sends_0x0f_with_one(self):
        r, link = self.invoke(["charger-sweep", "on"], [bytes([1])])
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_SWEEP, b"\x01")])
        self.assertEqual(r, {"pps_sweep": True})

    def test_bad_state_is_rejected_by_the_parser(self):
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["charger-avs-sweep", "maybe"])

    def test_level_sends_0x5b_with_the_level_index(self):
        for name, code in (("medium", 0), ("light", 1), ("deep", 2)):
            r, link = self.invoke(["charger-level", name], [bytes([code])])
            self.assertEqual(link.sent, [(kr.CMD_CHARGER_LEVEL, bytes([code]))])
            self.assertEqual(r, {"level": name})
        self.assertEqual(kr.CMD_CHARGER_LEVEL, 0x5B)
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["charger-level", "max"])


class ChargerSweepDepthCli(unittest.TestCase):
    """`charger-sweep-depth [200|100|20]`: the deep-sweep step of the NEXT charger run (firmware command 0x5D): no argument
    reads it, a name sets it; the wire index follows ctsweep::Depth (0 100 mV, 1 200 mV, 3 20 mV; 2 phone retired 2026-12-19,
    still named when older firmware reports it)."""

    Link = ChargerSweepCli.Link

    def test_set_sends_the_index_and_names_the_reply(self):
        link = self.Link([bytes([1])])
        self.assertEqual(kr.charger_sweep_depth(link, "200"), "200")
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_SWEEP_DEPTH, bytes([1]))])
        for name, code in (("100", 0), ("200", 1), ("20", 3)):
            link = self.Link([bytes([code])])
            self.assertEqual(kr.charger_sweep_depth(link, name), name)
            self.assertEqual(link.sent, [(kr.CMD_CHARGER_SWEEP_DEPTH, bytes([code]))])
        self.assertEqual(kr.CMD_CHARGER_SWEEP_DEPTH, 0x5D)

    def test_no_argument_reads(self):
        link = self.Link([bytes([2])])
        self.assertEqual(kr.charger_sweep_depth(link), "phone")
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_SWEEP_DEPTH, b"")])

    def test_parser_takes_only_the_names(self):
        a = kr.build_parser().parse_args(["charger-sweep-depth", "20"])
        self.assertEqual(a.depth, "20")
        self.assertIsNone(kr.build_parser().parse_args(["charger-sweep-depth"]).depth)
        for bad in ("50", "phone"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                kr.build_parser().parse_args(["charger-sweep-depth", bad])

    def test_settings_list_no_retired_then_pd_spec_row(self):
        # 17 rows (setwire order, Then PD Spec last), build bits screenshot only: the retired row is left out, quietly
        vals = [1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 1, 2, 0, 100, 60, 300, 1]
        p = bytes([len(vals), 1, 1]) + b"".join(v.to_bytes(2, "little") for v in vals)
        r = kr.decode_settings(p)
        self.assertNotIn("spec_after", [x["key"] for x in r["settings"]])
        self.assertNotIn("Then PD Spec", kr.render_settings(r))
        old = kr.decode_settings(bytes([len(vals), 1 | kr.SETTINGS_BUILD_PDSPEC, 1]) + p[3:])   # an older firmware lists it
        self.assertEqual([x for x in old["settings"] if x["key"] == "spec_after"][0]["text"], "On")

    def test_settings_refuse_the_retired_phone_step(self):
        for t in ("Phone", "2"):
            with self.assertRaises(kr.FrameError):
                kr.parse_setting_value("sweep_resolution", t)
        self.assertEqual(kr.parse_setting_value("sweep_resolution", "20mV")[1], 3)


class ChargerSvoocCapCli(unittest.TestCase):
    """`charger-svooc-cap [off|on|usb-a]`: the SuperVOOC ceiling stage of the NEXT charger run (firmware command 0x59), and
    the latest run's result read back. The reply is [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2), ident]; the word is
    100 mA per count, what the K2 asked for (never a drawn current)."""

    Link = ChargerSweepCli.Link

    def invoke(self, argv, replies):
        link = self.Link(replies)
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS[a.command](link, a), link

    def test_read_sends_no_payload_and_decodes_the_ceiling(self):
        r, link = self.invoke(["charger-svooc-cap"], [bytes([1, 5, 0, 4, 0x6D, 0]) + (11120).to_bytes(2, "little") + bytes(2)])
        self.assertEqual(link.sent, [(kr.CMD_CHARGER_SVOOC_CAP, b"")])
        self.assertEqual(r["mode"], "on")
        self.assertEqual(r["end"], "judged")
        self.assertEqual(r["asks"], 4)
        self.assertEqual(r["ceiling"], {"word": 0x6D, "ma": 10900, "text": "10.9A claimed"})
        self.assertEqual(r["vmax_mv"], 11120)
        self.assertEqual(r["text"], "<=11.1V, 10.9A 121W claimed")
        self.assertIsNone(r["ident"])   # a 10-byte reply (before the ident byte)
        self.assertIn("not a drawn current", r["note"])

    def test_the_ident_byte_is_decoded(self):
        # the 11th byte: the VOOC family's ident command the detection row heard (Light / Medium runs stop there)
        reply = bytes([0, 0, 0, 0, 0, 0]) + bytes(4) + bytes([0xAC])
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual((r["end"], r["ident"], r["text"]), ("not run", 0xAC, "-"))

    def test_the_oppo_test_fields_are_decoded(self):
        # [.., ident, oppo_cable, oppo_auth(2)]: the OnePlus cable the OPPO test wore and the unanswered SOP' challenges (2026-11-29)
        reply = (bytes([1, 7, 0, 4, 0x6D, 0]) + (11020).to_bytes(2, "little") + (3300).to_bytes(2, "little")
                 + bytes([0xAC, 1]) + (3).to_bytes(2, "little"))
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual(r["oppo"], {"cable": True, "auth": 3, "no_pd": False,
                                     "text": "cable presented, auth unanswered (3), stopped at 3.3s, <=11.0V, 10.9A 120W claimed"})
        # a run whose stage did not run keeps the cable and the count alone; an older 11-byte reply has none
        reply = bytes([0, 0, 0, 0, 0, 0]) + bytes(4) + bytes([0xAC, 1, 0, 0])
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual(r["oppo"]["text"], "cable presented, auth unanswered (0)")
        # 2: the run heard no PD (a USB-A port, 2026-12-17): no SOP' challenge could come, the row says why
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([0, 0, 0, 0, 0, 0]) + bytes(4) + bytes([0xA8, 2, 0, 0])])
        self.assertEqual((r["oppo"]["cable"], r["oppo"]["no_pd"]), (True, True))
        self.assertEqual(r["oppo"]["text"], "cable presented, no PD link, auth not asked")
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([0, 0, 0, 0, 0, 0]) + bytes(4) + bytes([0xAC])])
        self.assertIsNone(r["oppo"])

    def test_the_quiet_adapter_reads_stopped_at(self):
        # [mode, end=7 stopped, why, asks, word(2), vmax_mv(2), stop_ms(2)]: the adapter went quiet 3.3 s after the wake
        reply = bytes([1, 7, 0, 2, 0x28, 0]) + (9100).to_bytes(2, "little") + (3300).to_bytes(2, "little")
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual(r["end"], "stopped")
        self.assertIsNone(r["why"])
        self.assertEqual((r["vmax_mv"], r["stop_ms"]), (9100, 3300))
        self.assertEqual(r["text"], "stopped at 3.3s, <=9.1V, 4.0A 36W claimed")

    def test_an_abort_names_its_cause(self):
        # end=3 aborted, why=6 sink appeared: the K2 cut the session (hardware 2026-11-15 read "none claimed" here)
        reply = bytes([1, 3, 6, 0, 0, 0]) + (7983).to_bytes(2, "little") + (1305).to_bytes(2, "little")
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual(r["end"], "aborted")
        self.assertEqual(r["why"], "sink appeared")
        self.assertEqual(r["text"], "aborted: sink, <=8.0V, none claimed")
        reply = bytes([1, 3, 3, 4, 0x6D, 0]) + (11120).to_bytes(2, "little") + bytes(2)
        r, _ = self.invoke(["charger-svooc-cap"], [reply])
        self.assertEqual(r["text"], "aborted: off-script, <=11.1V, 10.9A 121W claimed")

    def test_an_older_six_byte_reply_still_reads(self):
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([1, 5, 0, 4, 0x6D, 0])])
        self.assertEqual(r["end"], "judged")
        self.assertIsNone(r["vmax_mv"])
        self.assertIsNone(r["stop_ms"])
        self.assertIsNone(r["ident"])
        self.assertEqual(r["text"], "10.9A claimed")

    def test_set_sends_the_mode_byte(self):
        for name, byte in (("off", 0), ("on", 1), ("usb-a", 2)):
            r, link = self.invoke(["charger-svooc-cap", name], [bytes([byte, 0, 0, 0, 0, 0])])
            self.assertEqual(link.sent, [(kr.CMD_CHARGER_SVOOC_CAP, bytes([byte]))])
            self.assertEqual(r["mode"], name)
            self.assertEqual(r["end"], "not run")
            self.assertIsNone(r["ceiling"])

    def test_refusal_and_abort_are_named(self):
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([1, 1, 5, 0, 0, 0])])
        self.assertEqual((r["end"], r["why"]), ("refused", "sink on the bottom port"))
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([1, 3, 3, 2, 0x28, 0])])
        self.assertEqual((r["end"], r["why"]), ("aborted", "charger off-script"))
        self.assertEqual(r["ceiling"]["text"], "4.0A claimed")
        r, _ = self.invoke(["charger-svooc-cap"], [bytes([1, 2, 0, 0, 0, 0])])
        self.assertEqual((r["end"], r["ceiling"]), ("no adapter", None))

    def test_a_short_reply_is_a_frame_error(self):
        with self.assertRaises(kr.FrameError):
            self.invoke(["charger-svooc-cap"], [bytes([1, 5])])

    def test_bad_mode_is_rejected_by_the_parser(self):
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["charger-svooc-cap", "maybe"])


class Scripts(unittest.TestCase):
    """Back-to-back presses and long actions (hardware check items 3 and 4)."""

    class Args:
        def __init__(self, **kw):
            self.__dict__.update(button="plus", ms=0, long=True, name="emarker")
            self.__dict__.update(kw)

    class Scripted:
        """Replies to each request from a queue of (status) values; records timeouts asked of read(). A GET_STATE gets the next
        session payload of `sessions` (em_scanning set: True), then an idle one."""
        def __init__(self, statuses, sessions=()):
            self.statuses, self.sent, self.reads = list(statuses), [], []
            self.pending = []
            self.sessions = list(sessions)

        def write(self, frame):
            self.sent.append(frame)
            st = self.statuses.pop(0) if self.statuses else 0
            payload = b""
            if frame[2] == kr.CMD_GET_STATE:
                p = bytearray(kr.SESSION_PC_LEN)
                p[30] = 4 if (self.sessions.pop(0) if self.sessions else False) else 0   # bit 2: em_scanning
                payload = bytes(p)
            self.pending.append(rsp(frame[2], frame[3], st, payload))

        def read(self, timeout_ms):
            self.reads.append(timeout_ms)
            return self.pending.pop(0) if self.pending else b""

    def test_press_retries_while_busy(self):
        t = self.Scripted([kr.STATUS_BUSY, kr.STATUS_BUSY, kr.STATUS_OK])
        link = kr.RemoteLink(t, timeout_s=0.2)
        naps = []
        kr.cmd_press(link, self.Args(), sleep=naps.append)
        self.assertEqual(len(t.sent), 3)
        self.assertEqual(len(naps), 2)

    def ring_press(self, targets, **kw):
        """A press with these ring_target bytes in the state replies after it: (result, commands sent)."""
        t = self.Scripted([])
        link = kr.RemoteLink(t, timeout_s=0.2)
        parts = iter(targets)
        link_call = link.call

        def call(cmd, payload=b"", **k):
            r = link_call(cmd, payload, **k)
            if cmd == kr.CMD_GET_STATE:
                p = bytearray(kr.SESSION_RING_LEN)
                p[32] = next(parts, 0)
                r = kr.Response(cmd, r.seq, 0, bytes(p))
            return r
        link.call = call
        out = kr.cmd_press(link, self.Args(long=False, **kw), sleep=lambda s: None)
        return out, [f[2] for f in t.sent]

    def test_press_waits_until_the_ring_overlay_has_opened_its_page(self):
        out, sent = self.ring_press([4, 4, 0], no_wait=False)
        self.assertEqual(sent, [kr.CMD_BUTTON] + [kr.CMD_GET_STATE] * 3)
        self.assertNotIn("ring_target", out)
        out, sent = self.ring_press([4] * 1000, no_wait=False)       # it stays (a key held down): say so and end
        self.assertEqual(out["ring_target"], "link")

    def test_press_leaves_the_overlay_alone_when_told_or_called_from_a_tool(self):
        for kw in ({"no_wait": True}, {}, {"no_wait": False, "button": "ok"}):
            self.assertEqual(self.ring_press([4], **kw)[1], [kr.CMD_BUTTON])
        a = kr.build_parser().parse_args(["press", "plus"])
        self.assertFalse(a.no_wait)
        self.assertTrue(kr.build_parser().parse_args(["press", "plus", "--no-wait"]).no_wait)

    def test_press_gives_up_after_the_press_time_plus_margin(self):
        t = self.Scripted([kr.STATUS_BUSY] * 1000)
        link = kr.RemoteLink(t, timeout_s=0.2)
        naps = []
        with self.assertRaises(kr.RemoteError):
            kr.cmd_press(link, self.Args(), sleep=naps.append)
        self.assertGreaterEqual(sum(naps), kr.LONG_PRESS_MS / 1000)

    def test_action_waits_longer_than_a_plain_call(self):
        class Slow(self.Scripted):
            pass
        t = Slow([])
        link = kr.RemoteLink(t, timeout_s=1.0)
        kr.cmd_action(link, self.Args())
        self.assertEqual(link.timeout_s, 1.0)         # restored afterwards
        self.assertGreater(kr.ACTION_TIMEOUT_S, 5.0)

    def test_action_emarker_waits_for_the_stepped_read(self):
        """The K2 answers Read cable at once and runs it from its main loop: the action ends when em_scanning drops."""
        t = self.Scripted([], sessions=[True, True, False])
        link = kr.RemoteLink(t, timeout_s=1.0)
        kr.cmd_action(link, self.Args(name="emarker"))
        self.assertEqual([f[2] for f in t.sent], [kr.CMD_ACTION] + [kr.CMD_GET_STATE] * 3)
        naps = []
        t = self.Scripted([], sessions=[True] * 100)
        link = kr.RemoteLink(t, timeout_s=1.0)
        clock = iter(range(0, 1000, 1))
        with self.assertRaises(kr.RemoteTimeout):
            kr._wait_em_scan(link, timeout_s=5, sleep=naps.append, clock=lambda: next(clock))
        t = self.Scripted([])
        link = kr.RemoteLink(t, timeout_s=1.0)
        kr.cmd_action(link, self.Args(name="pd-rescan"))   # other actions do not wait
        self.assertEqual([f[2] for f in t.sent], [kr.CMD_ACTION])

    def test_action_confirm_is_live_for_fc_scan(self):
        """fc-scan raises VBUS and drives D+/D-: the firmware wants the confirm byte, so --confirm must reach the wire."""
        self.assertEqual(kr.ACTIONS["fc-scan"], 4)
        self.assertEqual(kr.ACTIONS["fc-reset"], 5)
        t = self.Scripted([])
        link = kr.RemoteLink(t, timeout_s=1.0)
        kr.cmd_action(link, self.Args(name="fc-scan"))
        self.assertEqual(t.sent[-1][5:7], bytes([4, 0]))       # no --confirm: the K2 answers need-confirm
        kr.cmd_action(link, self.Args(name="fc-scan", confirm=True))
        self.assertEqual(t.sent[-1][5:7], bytes([4, 1]))

    def test_action_need_confirm_is_a_clean_refusal(self):
        t = self.Scripted([kr.STATUS_NEED_CONFIRM])
        link = kr.RemoteLink(t, timeout_s=1.0)
        with self.assertRaises(kr.RemoteError) as cm:
            kr.cmd_action(link, self.Args(name="fc-scan"))
        self.assertEqual(cm.exception.status, kr.STATUS_NEED_CONFIRM)
        self.assertIn("--confirm", str(cm.exception))

    def test_action_help_names_what_needs_confirm(self):
        import contextlib, io
        out = io.StringIO()
        with contextlib.redirect_stdout(out), self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["action", "--help"])
        text = " ".join(out.getvalue().split())
        self.assertIn("fc-scan", text)
        self.assertIn("5 V", text)
        a = kr.build_parser().parse_args(["action", "fc-scan", "--confirm"])
        self.assertTrue(a.confirm)

    def test_action_timeout_on_a_live_device_is_not_a_dfu_hint(self):
        msg = kr.timeout_message(alive=True, command="action")
        self.assertNotIn("DFU", msg)
        self.assertIn("NOT confirmed", msg)
        self.assertIn("NOT confirmed", kr.timeout_message(alive=False, command="action"))


class PdLimitCli(unittest.TestCase):
    """pd-limit <watts>|off|status (CMD_PD_LIMIT 0x4E): payloads, the 48-byte status, the refusal text."""

    @staticmethod
    def status(state=5, why=0, inj=2, req_mw=29900, forged=(0x0001912C, 0x0002D0C8)):
        p = bytes([1 if state else 0, state, why, inj, 0, 0, len(forged), 2]) + (30000).to_bytes(4, "little")
        p += req_mw.to_bytes(4, "little") + (0x20019064).to_bytes(4, "little")
        return p + b"".join(x.to_bytes(4, "little") for x in forged) + bytes(4 * (7 - len(forged)))

    def run_cmd(self, words, reply, sent):
        class Link:
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                return kr.parse_response(rsp(cmd, 1, 0, reply.get(payload[0], b"") if isinstance(reply, dict) else reply))
        a = kr.build_parser().parse_args(["pd-limit", *words])
        return kr.COMMANDS["pd-limit"](Link(), a)

    def test_payloads(self):
        sent = []
        self.assertEqual(kr.CMD_PD_LIMIT, 0x4E)
        self.run_cmd(["30"], self.status(), sent)
        self.run_cmd(["off"], self.status(0, 1), sent)
        self.run_cmd(["status"], self.status(), sent)
        self.run_cmd(["set", "--fixed", "9V/2.5A", "--pps", "11V", "--avs", "off"], self.status(), sent)
        self.assertEqual(sent[0], (0x4E, bytes([1]) + (30000).to_bytes(4, "little")))
        self.assertEqual(sent[1], (0x4E, bytes([2])))
        self.assertEqual(sent[2], (0x4E, bytes([0])))
        want_cfg = (bytes([3, 3])
                    + (9000).to_bytes(2, "little") + (2500).to_bytes(2, "little")
                    + (11000).to_bytes(2, "little") + (0).to_bytes(2, "little")
                    + (0).to_bytes(2, "little") + (0).to_bytes(2, "little")
                    + (0).to_bytes(4, "little"))
        self.assertEqual(sent[3], (0x4E, bytes([4])))   # status of an armed limit reads its config too
        self.assertEqual(sent[4], (0x4E, want_cfg))

    def test_limit_range_and_words_are_checked_before_sending(self):
        for bad in (["4"], ["101"], ["abc"], ["set", "--fixed", "3.3V", "--avs", "15V"],
                    ["set", "--fixed", "2.255A"], ["set", "--fixed", "5.25A"],
                    ["set", "--fixed", "off", "--pps", "off", "--avs", "off"], ["set", "--avs", "12V"]):
            sent = []
            with self.assertRaises(SystemExit):
                self.run_cmd(bad, b"", sent)
            self.assertEqual(sent, [])

    def test_decode_and_render(self):
        r = self.run_cmd(["30"], self.status(), [])["pd_limit"]
        self.assertEqual((r["state"], r["why"], r["injections"], r["limit_mw"], r["req_mw"], r["req_pos"]),
                         ("limited", "none", 2, 30000, 29900, 2))
        self.assertEqual(r["forged"], [0x0001912C, 0x0002D0C8])
        text = kr.render("pd-limit", {"pd_limit": r})
        self.assertIn("pd-limit limited, limit 30 W, 2 lists", text)
        self.assertIn("sink Request pos 2: 29.9 W", text)
        self.assertIn("forged pos 2: PDO 0x0002D0C8", text)
        off = self.run_cmd(["off"], self.status(0, 5), [])["pd_limit"]
        self.assertIn("pd-limit off (the charger resets)", kr.render("pd-limit", {"pd_limit": off}))
        self.assertEqual(off["limit_mw"], 30000)   # the K2 keeps the last arm's limit; off shows none of it
        self.assertIn("pd-limit off (the charger resets), limit none, ", kr.render("pd-limit", {"pd_limit": off}))
        volts = dict(r, limit_mw=0)                # a per-tech limit (Max V) has no watt ceiling
        self.assertIn("pd-limit limited, no watt cap, 2 lists", kr.render("pd-limit", {"pd_limit": volts}))
        nofit = self.run_cmd(["set", "--fixed", "off"], self.status(0, 8, 0, 0, ()), [])["pd_limit"]   # Fixed off, 9 V before the PPS
        self.assertIn("pd-limit off (not on this charger)", kr.render("pd-limit", {"pd_limit": nofit}))

    def test_status_reads_the_config(self):
        cfg = bytes([3]) + b"".join(x.to_bytes(2, "little") for x in (9000, 2500, 0, 3000, 0, 0)) + (0).to_bytes(4, "little")
        sent = []
        r = self.run_cmd(["status"], {0: self.status(), 4: cfg}, sent)["pd_limit"]
        self.assertEqual(sent, [(0x4E, bytes([0])), (0x4E, bytes([4]))])
        text = kr.render("pd-limit", {"pd_limit": r})
        self.assertIn("fixed 9V/2.5A, pps Max V/3A, avs off, cut drop", text)
        r = self.run_cmd(["status"], {0: self.status(), 4: bytes([cfg[0] | 8]) + cfg[1:]}, [])["pd_limit"]
        self.assertIn("cut keep 0.25A", kr.render("pd-limit", {"pd_limit": r}))
        sent = []
        self.run_cmd(["status"], {0: self.status(0)}, sent)   # off: no config read
        self.assertEqual(len(sent), 1)

    def test_keep_cut_low_sets_flag_bit_3(self):
        sent = []
        self.run_cmd(["set", "--fixed", "15V", "--keep-cut-low"], self.status(0), sent)
        self.assertEqual(sent[0][1][:2], bytes([3, 0x0F]))

    def test_not_built_in(self):
        # K2_PDLIMIT=0 (the default build): the K2 answers UnknownCmd; the tool says why instead of a bare status.
        self.assertIn("compiled in only with K2_PDLIMIT=1", str(kr.RemoteError(kr.STATUS_UNKNOWN_CMD, kr.CMD_PD_LIMIT)))

    def test_refusal_text(self):
        e = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_PD_LIMIT, bytes([2]))   # Busy + LimRefusal::Busy
        self.assertIn("another feature is running", str(e))

    def test_names_match_the_firmware_enums(self):
        import re
        hpp = cxx_names.read(Path(__file__).resolve().parent.parent / "include/k2/pd/pd_limiter.hpp")
        for name, table in (("LimState", kr.LIM_STATES), ("LimWhy", kr.LIM_WHYS), ("LimRefusal", kr.LIM_REFUSALS)):
            body = re.search(r"enum class %s\s*:\s*std::uint8_t\s*\{([^}]*)\}" % name, hpp).group(1)
            self.assertEqual(len([x for x in body.split(",") if x.strip()]), len(table), name)


class FactoryWipe(unittest.TestCase):
    """factory-wipe --confirm: erase the file system and legacy stores, then DFU (reply comes first)."""
    OK = bytes([0]) + (152).to_bytes(2, "little") * 3 + bytes(2) + bytes(4) + bytes([0])

    def link(self, sent, info):
        class Link:
            timeout_s = 1.0
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload, self_.timeout_s))
                return kr.parse_response(rsp(cmd, 1, 0, info))
        return Link()

    def run_cmd(self, argv, sent, info=None):
        a = kr.build_parser().parse_args(argv)
        return kr.COMMANDS["factory-wipe"](self.link(sent, self.OK if info is None else info), a)

    def test_id_and_payload(self):
        self.assertEqual(kr.CMD_FACTORY_WIPE, 0x33)
        self.assertEqual(kr.FACTORY_WIPE_MAGIC, b"WIPE")           # u32 0x45504957 little endian
        self.assertEqual(kr.factory_wipe_payload(), b"WIPE")
        self.assertEqual(kr.factory_wipe_payload("iwdg"), b"WIPE\x01")

    def test_confirm_is_required(self):
        with self.assertRaises(SystemExit):
            kr.build_parser().parse_args(["factory-wipe"])

    def test_success_sends_magic_with_a_long_timeout(self):
        sent = []
        r = self.run_cmd(["factory-wipe", "--confirm"], sent)
        self.assertEqual(sent[0][:2], (kr.CMD_FACTORY_WIPE, b"WIPE"))
        self.assertGreaterEqual(sent[0][2], 20.0)                  # the erase blocks the firmware for seconds
        self.assertEqual((r["sectors"], r["erased"], r["verified"], r["failed"]), (152, 152, 152, 0))
        self.assertEqual(r["err"], "ok")
        text = kr.render("factory-wipe", r)
        self.assertIn("152 sectors erased and verified blank", text)
        self.assertIn("DFU", text)
        self.assertIn("k2_flasher.py flash", text)

    def test_iwdg_reset_byte(self):
        sent = []
        self.run_cmd(["factory-wipe", "--confirm", "--reset", "iwdg"], sent)
        self.assertEqual(sent[0][1], b"WIPE\x01")

    def test_timeout_is_restored(self):
        sent = []
        link = self.link(sent, self.OK)
        kr.cmd_factory_wipe(link, kr.build_parser().parse_args(["factory-wipe", "--confirm"]))
        self.assertEqual(link.timeout_s, 1.0)

    def test_erase_failure_raises_with_address_and_status(self):
        info = bytes([1]) + (152).to_bytes(2, "little") + (10).to_bytes(2, "little") + bytes(4) \
            + (0x080B3000 + 10 * 0x800).to_bytes(4, "little") + bytes([6])
        with self.assertRaises(kr.WipeFailed) as cm:
            self.run_cmd(["factory-wipe", "--confirm"], [], info)
        msg = str(cm.exception)
        self.assertIn("erase failed", msg)
        self.assertIn("0x080B8000", msg)
        self.assertIn("10 of 152", msg)
        self.assertIn("NOT in DFU", msg)

    def test_verify_failure_raises_with_count(self):
        info = bytes([2]) + (152).to_bytes(2, "little") * 2 + (150).to_bytes(2, "little") + (2).to_bytes(2, "little") \
            + (0x080FA000).to_bytes(4, "little") + bytes([0])
        with self.assertRaises(kr.WipeFailed) as cm:
            self.run_cmd(["factory-wipe", "--confirm"], [], info)
        self.assertIn("2 sectors do not read blank", str(cm.exception))
        self.assertIn("0x080FA000", str(cm.exception))

    def test_short_reply_is_an_error(self):
        with self.assertRaises(Exception):
            self.run_cmd(["factory-wipe", "--confirm"], [], bytes(5))


class FlashDump(unittest.TestCase):
    """flash-dump DIR: read-only dump of 0x080E0000..0x08100000 through the app (FLASH_DUMP 0x34)."""
    BASE, END = 0x080E0000, 0x08100000

    @staticmethod
    def data(addr, n):
        return bytes(((addr + i) * 7 + 1) & 0xFF for i in range(n))

    def link(self, sent, flip=None):
        data = self.data

        class Link:
            timeout_s = 1.0
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                addr, n = int.from_bytes(payload[:4], "little"), payload[4]
                body = bytearray(data(addr, n))
                if flip and len(sent) in flip:
                    body[0] ^= 0xFF                      # a bit error on this call only
                return kr.parse_response(rsp(cmd, 1, 0, payload[:5] + bytes(body)))
        return Link()

    def run_cmd(self, outdir, sent, flip=None):
        a = kr.build_parser().parse_args(["flash-dump", str(outdir)])
        return kr.COMMANDS["flash-dump"](self.link(sent, flip), a)

    def test_id_and_payload(self):
        self.assertEqual(kr.CMD_FLASH_DUMP, 0x34)
        self.assertEqual(kr.flash_dump_payload(0x080E0000, 48), bytes([0, 0, 0x0E, 0x08, 48]))

    def test_dumps_the_whole_area_twice_and_writes_the_file(self):
        import tempfile
        sent = []
        with tempfile.TemporaryDirectory() as d:
            r = self.run_cmd(Path(d) / "dump", sent)
            blob = (Path(d) / "dump" / "native_nvram.bin").read_bytes()
        self.assertEqual(blob, self.data(self.BASE, self.END - self.BASE))
        self.assertEqual(r["size"], 0x20000)
        self.assertEqual(r["range"], "0x080E0000-0x08100000")
        self.assertTrue(r["two_pass_verified"])
        self.assertTrue(all(c == kr.CMD_FLASH_DUMP and p[4] <= 48 for c, p in sent))
        self.assertEqual(len(sent), 2 * -(-0x20000 // 48))      # two passes, the last chunk shorter
        self.assertEqual(int.from_bytes(sent[-1][1][:4], "little") + sent[-1][1][4], self.END)   # never past the end
        text = kr.render("flash-dump", r)
        self.assertIn("0x080E0000-0x08100000", text)
        self.assertIn(r["sha256"], text)

    def test_a_mismatch_between_the_passes_is_an_error(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(kr.DumpFailed) as cm:
                self.run_cmd(Path(d) / "dump", [], flip={2731 + 5})   # a bit error in the second pass
        self.assertIn("differ", str(cm.exception))

    def test_an_echo_of_the_wrong_address_is_an_error(self):
        class Link:
            timeout_s = 1.0
            def call(self_, cmd, payload=b""):
                return kr.parse_response(rsp(cmd, 1, 0, bytes(5) + bytes(48)))
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(kr.DumpFailed):
                kr.cmd_flash_dump(Link(), kr.build_parser().parse_args(["flash-dump", d]))


class BootInfo(unittest.TestCase):
    """bootinfo: how this boot decided its mode (BOOT_INFO 0x35): the K2B1 text in 48-byte chunks, then 9-byte power samples."""
    TEXT = ("K2B1 fw=1.0 g=a1b2c3d-dirty p=1 t=4321 vb=5012 c1=3290 c2=0 pl=1 m=plus k=8 pa=D rf=24000000 w=0 pin=2,1,1,0 "
            "mk=- mv=650:2>1:0:3300:150 sw=2@50,2@600,1@3001 n=3s2,4c3,652s1,+4")

    def samples(self, n=7):
        return [(5000 + i, 3300 + i, i, 9000 + i, i == 3) for i in range(n)]

    def link(self, text, samples, sent):
        class Link:
            timeout_s = 1.0
            def call(self_, cmd, payload=b""):
                sent.append((cmd, payload))
                part, off = payload[0], int.from_bytes(payload[1:3], "little")
                if part == 0:
                    raw = text.encode()
                    body = raw[off:off + 48]
                    head = bytes([0]) + payload[1:3] + len(raw).to_bytes(2, "little") + bytes([len(body)])
                    return kr.parse_response(rsp(cmd, 1, 0, head + body))
                chunk = samples[off:off + 5]
                body = b"".join(b"".join(x.to_bytes(2, "little") for x in s[:4]) + bytes([1 if s[4] else 0]) for s in chunk)
                head = bytes([1]) + payload[1:3] + len(samples).to_bytes(2, "little") + bytes([len(chunk)])
                return kr.parse_response(rsp(cmd, 1, 0, head + body))
        return Link()

    def test_id_and_payload(self):
        self.assertEqual(kr.CMD_BOOT_INFO, 0x35)
        self.assertEqual(kr.boot_info_payload(0, 0), bytes([0, 0, 0]))
        self.assertEqual(kr.boot_info_payload(1, 0x0105), bytes([1, 5, 1]))

    def test_parse_the_text_line(self):
        f = kr.parse_bootinfo_text(self.TEXT)
        self.assertEqual((f["t_ms"], f["vbus_mv"], f["cc1_mv"], f["cc2_mv"], f["plus_held"]), (4321, 5012, 3290, 0, True))
        self.assertEqual((f["fw"], f["git"], f["proto"]), ("1.0", "a1b2c3d-dirty", 1))
        self.assertEqual((f["mode"], f["keys"], f["pa"], f["reset_flags"], f["warm"]), ("plus", 8, 0xD, 0x24000000, False))
        self.assertEqual(f["keys_pressed"], ["PLUS"])
        self.assertEqual(f["pins_low"], ["PLUS"])
        self.assertEqual(f["pin"], {"initial": 2, "now": 1, "boot": 1, "inherited": False})
        self.assertIsNone(f["mark"])
        self.assertEqual(f["move"], {"ms": 650, "from": 2, "to": 1, "vbus_mv": 0, "cc1_mv": 3300, "cc2_mv": 150})
        self.assertEqual(f["readbacks"], [{"ms": 50, "sw0": 2}, {"ms": 600, "sw0": 2}, {"ms": 3001, "sw0": 1}])
        self.assertEqual(f["notes"], [{"ms": 3, "kind": "sw0", "val": 2}, {"ms": 4, "kind": "cc", "val": 3},
                                      {"ms": 652, "kind": "sw0", "val": 1}])
        self.assertEqual(f["notes_not_shown"], 4)

    def test_parse_no_move_no_readbacks_and_a_pin_mark(self):
        f = kr.parse_bootinfo_text("K2B1 fw=dev g=0000000 p=1 t=9 vb=20000 c1=0 c2=0 pl=0 m=plain k=0 pa=F rf=8000000 w=1 pin=2,2,2,1 mk=B502 mv=- sw=- n=-")
        self.assertEqual((f["mode"], f["warm"], f["mark"], f["move"], f["readbacks"], f["notes"], f["pins_low"]),
                         ("plain", True, 0xB502, None, [], [], []))
        self.assertEqual(f["notes_not_shown"], 0)
        self.assertNotIn("rd_marker", f)   # a line from before 1.0.0-521
        self.assertNotIn("clock_src", f)   # and from before the ck field
        g = kr.parse_bootinfo_text("K2B1 fw=dev g=0 p=1 t=9 vb=0 c1=0 c2=0 pl=0 m=plain k=0 pa=F rf=C000000 w=0 pin=0,0,0,0 mk=- ck=i12288 mv=- sw=- n=-")
        self.assertEqual((g["clock_src"], g["hext_wait"]), ("hick", 12288))

    def test_parse_the_rd_marker_sram_probe_and_session(self):
        base = "K2B1 fw=dev g=0 p=1 t=9 vb=0 c1=0 c2=0 pl=0 m=plain k=0 pa=F rf=C000000 w=0 pin=0,0,0,0 mk=- ra=0:plain "
        f = kr.parse_bootinfo_text(base + "ri=s2nn sr=3 bp=5:1 mv=- sw=- n=-")
        self.assertEqual(f["rd_marker"], {"read": True, "record": "session", "pin": 2, "canary": False, "host": False})
        self.assertEqual((f["sram_probe_words"], f["session"]), (3, {"boots": 5, "previous": True}))
        self.assertEqual(kr.parse_bootinfo_text(base + "ri=0 sr=32 bp=1:0 mv=- sw=- n=-")["rd_marker"], {"read": True, "record": None})
        self.assertEqual(kr.parse_bootinfo_text(base + "ri=- sr=32 bp=1:0 mv=- sw=- n=-")["rd_marker"], {"read": False})

    def test_not_a_k2b1_line_is_an_error(self):
        with self.assertRaises(ValueError):
            kr.parse_bootinfo_text("hello")

    def test_reads_every_chunk_and_every_sample_page(self):
        sent = []
        a = kr.build_parser().parse_args(["bootinfo"])
        r = kr.COMMANDS["bootinfo"](self.link(self.TEXT, self.samples(), sent), a)
        self.assertEqual(r["qr_text"], self.TEXT)
        self.assertEqual(r["bootinfo"]["mode"], "plus")
        self.assertEqual(len(r["samples"]), 7)
        self.assertEqual(r["samples"][3], {"ms": 150, "vbus_mv": 5003, "cc1_mv": 3303, "cc2_mv": 3, "aux_mv": 9003, "plus": True})
        offs = [(p[0], int.from_bytes(p[1:3], "little")) for c, p in sent]
        n = len(self.TEXT.encode())
        self.assertEqual(offs, [(0, o) for o in range(0, n, 48)] + [(1, 0), (1, 5)])
        self.assertTrue(all(c == kr.CMD_BOOT_INFO for c, p in sent))

    def test_render_has_the_decision_and_the_json_flag_is_global(self):
        sent = []
        a = kr.build_parser().parse_args(["--json", "bootinfo"])
        self.assertTrue(a.json)
        r = kr.COMMANDS["bootinfo"](self.link(self.TEXT, self.samples(2), sent), a)
        text = kr.render("bootinfo", r)
        self.assertIn("mode plus", text)
        self.assertIn("firmware 1.0 build a1b2c3d-dirty (proto 1)", text)
        self.assertIn("Rd moved CC2 -> CC1 at 650 ms", text)
        self.assertIn("SWITCHES0 read back", text)
        self.assertIn(self.TEXT, text)

    def test_a_reply_for_another_window_is_an_error(self):
        class Link:
            timeout_s = 1.0
            def call(self_, cmd, payload=b""):
                return kr.parse_response(rsp(cmd, 1, 0, bytes([0, 9, 0, 5, 0, 1]) + b"x"))
        with self.assertRaises(Exception):
            kr.COMMANDS["bootinfo"](Link(), kr.build_parser().parse_args(["bootinfo"]))


class Match(unittest.TestCase):
    PAYLOAD =bytes([1, 1, 0, 2, 3, 2, 2, 0xE0, 0x2E, 0xB8, 0x0B, 0xB8, 0x0B, 0x84, 0x03, 0x98, 0x3A, 0x64, 0x00, 3, 1])

    def test_decode(self):
        r = kr.decode_match(self.PAYLOAD)
        self.assertEqual((r["verdict"], r["flags"], r["want_pos"]), ("wants-higher-v", ["wants-higher-v"], 2))
        self.assertEqual((r["want_mv"], r["want_ma"], r["have_ma"], r["src_max_mv"], r["src_max_w"]),
                         (12000, 3000, 900, 15000, 100))
        self.assertEqual(r["rows"], ["ok", "selected"])
        self.assertTrue(r["caps_seen"] and r["request_seen"] and not r["sink_ok"])

    def test_short_frames_raise(self):
        with self.assertRaises(Exception):
            kr.decode_match(self.PAYLOAD[:10])
        with self.assertRaises(Exception):
            kr.decode_match(self.PAYLOAD[:-1])

    def test_command_and_render(self):
        link = ActivePd.Link({kr.CMD_PD_MATCH: self.PAYLOAD})
        r = kr.cmd_match(link, None)
        self.assertEqual(link.calls, [(kr.CMD_PD_MATCH, b"")])
        self.assertIn("charger max 15 V 100 W", kr.render("match", r))


class StopCommand(unittest.TestCase):
    """`stop` (0x4B): no payload, no confirm; the reply is [active mask, vbus_mv i32 LE, fc_release_busy]."""

    PAYLOAD = bytes([0x0B]) + (9123).to_bytes(4, "little", signed=True) + bytes([1])

    def test_id(self):
        self.assertEqual(kr.CMD_STOP, 0x4B)

    def test_decode(self):
        r = kr.decode_stop(self.PAYLOAD)
        self.assertEqual(r["active"], ["test", "fc", "spoof"])
        self.assertEqual(r["active_mask"], 0x0B)
        self.assertEqual(r["vbus_mv"], 9123)
        self.assertIs(r["fc_release_busy"], True)
        idle = kr.decode_stop(bytes([0]) + (-1).to_bytes(4, "little", signed=True) + bytes([0]))
        self.assertEqual(idle["active"], [])
        self.assertEqual(idle["vbus_mv"], -1)
        with self.assertRaises(Exception):
            kr.decode_stop(self.PAYLOAD[:5])

    def test_command_sends_no_payload_and_needs_no_confirm(self):
        link = ActivePd.Link({kr.CMD_STOP: self.PAYLOAD})
        r = kr.cmd_stop(link, None)
        self.assertEqual(link.calls, [(kr.CMD_STOP, b"")])
        self.assertEqual(r["vbus_mv"], 9123)
        p = kr.build_parser()
        a = p.parse_args(["stop"])
        self.assertEqual(a.command, "stop")
        self.assertFalse(hasattr(a, "confirm"))
        self.assertIs(kr.COMMANDS["stop"], kr.cmd_stop)

    def test_render(self):
        text = kr.render("stop", kr.decode_stop(self.PAYLOAD))
        self.assertIn("stopped: test, fc, spoof", text)
        self.assertIn("9.12 V", text)
        self.assertIn("fc release running", text)
        idle = kr.render("stop", kr.decode_stop(bytes([0]) + (5004).to_bytes(4, "little") + bytes([0])))
        self.assertIn("nothing was active", idle)
        self.assertIn("5.00 V", idle)
        self.assertNotIn("fc release", idle)
        # the monitor not ready: no number is invented
        self.assertIn("VBUS n/a", kr.render("stop", kr.decode_stop(bytes([0]) + (-1).to_bytes(4, "little", signed=True) + bytes([0]))))


class LeaseCommand(unittest.TestCase):
    """The host dead-man lease (0x4C): `[0]` status, `[1, seconds u16 LE]` set; the reply is
    [armed, left_s u16 LE, length_s u16 LE, ended]. `--lease N` / `--hold` ride on the commands that can arm it."""

    ARMED = bytes([1]) + (17).to_bytes(2, "little") + (30).to_bytes(2, "little") + bytes([0])
    IDLE = bytes([0, 0, 0]) + (30).to_bytes(2, "little") + bytes([1])   # ended: expired

    class Link:
        """Replays a list of lease replies (the last one repeats); other commands answer empty or from `replies`."""
        def __init__(self, lease_replies, replies=None, on_status=None):
            self.lease_replies, self.replies, self.calls, self.on_status = list(lease_replies), replies or {}, [], on_status

        def call(self, cmd, payload=b""):
            self.calls.append((cmd, bytes(payload)))
            if cmd == kr.CMD_LEASE:
                if payload[:1] == b"\x00" and self.on_status:
                    self.on_status()
                r = self.lease_replies[0] if len(self.lease_replies) == 1 else self.lease_replies.pop(0)
                if isinstance(r, Exception):
                    raise r
                return kr.Response(cmd, 0, 0, r)
            r = self.replies.get(cmd, ActivePd.TRIG if cmd == kr.CMD_PD_ATTACH else b"")   # attach answers a trigger snapshot
            return kr.Response(cmd, 0, 0, r)

    def test_id(self):
        self.assertEqual(kr.CMD_LEASE, 0x4C)

    def test_decode(self):
        r = kr.decode_lease(self.ARMED)
        self.assertEqual(r, {"armed": True, "left_s": 17, "length_s": 30, "ended": "none"})
        r = kr.decode_lease(self.IDLE)
        self.assertEqual((r["armed"], r["left_s"], r["ended"]), (False, 0, "expired"))
        self.assertEqual([kr.decode_lease(bytes([0, 0, 0, 30, 0, e]))["ended"] for e in range(2, 6)],
                         ["host gone", "released", "settled", "test running"])
        with self.assertRaises(Exception):
            kr.decode_lease(self.ARMED[:5])

    def test_lease_command_reads_and_sets(self):
        link = self.Link([self.ARMED])
        p = kr.build_parser()
        self.assertEqual(kr.cmd_lease(link, p.parse_args(["lease"]))["left_s"], 17)
        self.assertEqual(link.calls[-1], (kr.CMD_LEASE, b"\x00"))
        kr.cmd_lease(link, p.parse_args(["lease", "45"]))
        self.assertEqual(link.calls[-1], (kr.CMD_LEASE, bytes([1, 45, 0])))
        kr.cmd_lease(link, p.parse_args(["lease", "600"]))
        self.assertEqual(link.calls[-1], (kr.CMD_LEASE, bytes([1, 0x58, 0x02])))
        kr.cmd_lease(link, p.parse_args(["lease", "0"]))                # 0 = the firmware default
        self.assertEqual(link.calls[-1], (kr.CMD_LEASE, bytes([1, 0, 0])))
        self.assertIs(kr.COMMANDS["lease"], kr.cmd_lease)

    def test_seconds_above_600_never_leave_the_tool(self):
        p = kr.build_parser()
        for argv in (["lease", "601"], ["lease", "-1"], ["pd", "attach", "9000", "--confirm", "--lease", "601"],
                     ["fc", "scan", "--confirm", "--lease", "9999"]):
            with self.assertRaises(SystemExit):
                with contextlib.redirect_stderr(io.StringIO()):
                    p.parse_args(argv)

    def test_the_arming_commands_take_lease_and_hold(self):
        p = kr.build_parser()
        for argv in (["pd", "request", "2", "--confirm"], ["pd", "attach", "9000", "--confirm"],
                     ["fc", "scan", "--confirm"], ["fc", "trigger", "qc3", "--volts", "9", "--confirm"],
                     ["action", "fc-scan", "--confirm"]):
            a = p.parse_args(argv)
            self.assertIsNone(a.lease, argv)
            self.assertFalse(a.hold, argv)
            a = p.parse_args(argv + ["--lease", "12", "--hold"])
            self.assertEqual(a.lease, 12, argv)
            self.assertTrue(a.hold, argv)
        for argv in (["pd", "release"], ["pd", "status"], ["fc", "status"], ["fc", "reset"], ["stop"], ["ping"]):
            self.assertFalse(hasattr(p.parse_args(argv), "hold"), argv)

    def run_cmd(self, argv, link, **kw):
        a = kr.build_parser().parse_args(argv)
        out = []
        r = kr.run_command(link, a, out=out.append, **kw)
        return a, r, out

    def test_lease_is_set_before_the_command_and_read_after(self):
        link = self.Link([bytes(6), self.ARMED], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "9000", "--confirm", "--lease", "7"], link)
        self.assertEqual([c for c, _ in link.calls],
                         [kr.CMD_LEASE, kr.CMD_PD_ATTACH, kr.CMD_LEASE])
        self.assertEqual(link.calls[0][1], bytes([1, 7, 0]))             # the set, 7 s
        self.assertEqual(link.calls[2][1], b"\x00")                       # then the status read
        self.assertEqual(r["lease"]["armed"], True)
        self.assertEqual(r["lease"]["length_s"], 30)
        self.assertEqual(len(out), 1)                                    # exactly one line, and it says what the K2 will do
        self.assertIn("lease armed", out[0])
        self.assertIn("30 s", out[0])
        self.assertIn("stop", out[0])

    def test_no_lease_option_sends_no_set_and_still_reports(self):
        link = self.Link([self.ARMED], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "9000", "--confirm"], link)
        self.assertEqual([c for c, _ in link.calls], [kr.CMD_PD_ATTACH, kr.CMD_LEASE])
        self.assertEqual(len(out), 1)

    def test_a_command_that_did_not_arm_prints_nothing(self):
        link = self.Link([self.IDLE], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "5000"], link)
        self.assertEqual(out, [])
        self.assertNotIn("lease", r)

    def test_non_arming_commands_never_touch_the_lease(self):
        link = self.Link([self.ARMED], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG, kr.CMD_PING: bytes(20)})
        a, r, out = self.run_cmd(["pd", "status"], link)
        self.assertEqual([c for c, _ in link.calls], [kr.CMD_PD_TRIGGER_STATUS])

    def test_an_older_firmware_without_the_lease_command_still_works(self):
        link = self.Link([kr.RemoteError(kr.STATUS_BAD_ARG, kr.CMD_LEASE)], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "9000", "--confirm"], link)
        self.assertEqual(out, [])
        self.assertEqual(r["state"], "ready")
        # but an explicit --lease on such a firmware is an error the user must see
        with self.assertRaises(kr.RemoteError):
            self.run_cmd(["pd", "attach", "9000", "--confirm", "--lease", "10"], link)

    def test_hold_pings_until_ctrl_c_then_stops(self):
        stop = bytes([0x04]) + (5000).to_bytes(4, "little") + bytes([0])
        link = self.Link([self.ARMED], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG, kr.CMD_STOP: stop})
        sleeps = []

        def sleep(s):
            sleeps.append(s)
            if len(sleeps) == 4:
                raise KeyboardInterrupt

        a, r, out = self.run_cmd(["pd", "attach", "9000", "--confirm", "--hold"], link, sleep=sleep)
        self.assertEqual(sleeps, [10.0] * 4)                             # length 30 s: a third of it, at most 10 s
        pings = [c for c, p in link.calls if c == kr.CMD_LEASE]
        self.assertEqual(len(pings), 1 + 3)                              # the arm read, then one ping per completed sleep
        self.assertEqual(link.calls[-1], (kr.CMD_STOP, b""))             # Ctrl-C sends exactly one stop, last
        self.assertEqual(sum(1 for c, _ in link.calls if c == kr.CMD_STOP), 1)
        self.assertTrue(any("holding" in line for line in out))
        self.assertTrue(any("stop:" in line for line in out))

    def test_hold_interval_follows_a_short_lease(self):
        short = bytes([1]) + (6).to_bytes(2, "little") + (6).to_bytes(2, "little") + bytes([0])
        link = self.Link([short], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG, kr.CMD_STOP: bytes(6)})
        sleeps = []

        def sleep(s):
            sleeps.append(s)
            raise KeyboardInterrupt

        self.run_cmd(["pd", "attach", "9000", "--confirm", "--lease", "6", "--hold"], link, sleep=sleep)
        self.assertEqual(sleeps, [2.0])
        tiny = bytes([1]) + (2).to_bytes(2, "little") + (2).to_bytes(2, "little") + bytes([0])
        link = self.Link([tiny], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG, kr.CMD_STOP: bytes(6)})
        sleeps.clear()
        self.run_cmd(["pd", "attach", "9000", "--confirm", "--lease", "2", "--hold"], link, sleep=sleep)
        self.assertEqual(sleeps, [1.0])                                  # never faster than once a second

    def test_hold_ends_without_a_stop_when_the_lease_ended_by_itself(self):
        # the lease ended because a charger test took the ports: a stop now would cancel that test
        ended = bytes([0, 0, 0]) + (30).to_bytes(2, "little") + bytes([5])
        link = self.Link([self.ARMED, ended], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "9000", "--confirm", "--hold"], link, sleep=lambda s: None)
        self.assertNotIn(kr.CMD_STOP, [c for c, _ in link.calls])
        self.assertTrue(any("lease ended: test running" in line for line in out))

    def test_hold_on_a_command_that_armed_nothing_says_so(self):
        link = self.Link([self.IDLE], {kr.CMD_PD_TRIGGER_STATUS: ActivePd.TRIG})
        a, r, out = self.run_cmd(["pd", "attach", "5000", "--hold"], link, sleep=lambda s: self.fail("must not wait"))
        self.assertTrue(any("nothing to hold" in line for line in out))
        self.assertNotIn(kr.CMD_STOP, [c for c, _ in link.calls])

    def test_render(self):
        self.assertIn("armed", kr.render("lease", kr.decode_lease(self.ARMED)))
        self.assertIn("17 s left of 30 s", kr.render("lease", kr.decode_lease(self.ARMED)))
        idle = kr.render("lease", kr.decode_lease(self.IDLE))
        self.assertIn("not armed", idle)
        self.assertIn("expired", idle)


class SettingsCommand(unittest.TestCase):
    """CMD_SETTINGS (0x38): every K2 Settings row read and written by its fixed id (k2/ui/settings_wire.hpp)."""

    @staticmethod
    def reply(values, usb_now=1, build=7):
        p = bytes([len(values), build, usb_now])
        for v in values:
            p += v.to_bytes(2, "little")
        return p

    VALUES = [9, 0, 1, 1, 2, 0, 2, 0, 3, 4, 1, 2, 0, 80, 60, 300]

    def test_old_long_back_stops_are_aliases(self):
        # Lines and Ripple left the ring (views of Numbers and Graphs): their names still set the merged stop.
        self.assertEqual(kr.parse_setting_value("long_back", "Ripple")[1], 2)
        self.assertEqual(kr.parse_setting_value("long_back", "lines")[1], 1)
        self.assertEqual(kr.parse_setting_value("long_back", "Graphs")[1], 2)
        self.assertNotIn("Ripple", kr.parse_setting_value("long_back", "K2")[0]["choices"])

    def link(self, sent, status=0):
        outer = self

        class Link:
            def call(self, cmd, payload=b""):
                sent.append((cmd, bytes(payload)))
                vals = list(outer.VALUES)
                if payload and payload[0] == 1:
                    vals[payload[1]] = int.from_bytes(payload[2:4], "little")
                if status:
                    raise kr.RemoteError(status, cmd)
                return kr.parse_response(rsp(cmd, 1, 0, outer.reply(vals)))
        return Link()

    def test_read_all_names_every_row_in_the_k2_words(self):
        sent = []
        a = kr.build_parser().parse_args(["settings"])
        r = kr.COMMANDS["settings"](self.link(sent), a)
        self.assertEqual(sent, [(kr.CMD_SETTINGS, b"")])
        t = {x["key"]: x["text"] for x in r["settings"]}
        self.assertEqual(t["usb_link"], "HID+WebUSB")
        self.assertEqual(t["test_level"], "Deep")
        self.assertEqual(t["sweep_resolution"], "20mV")
        self.assertEqual(t["long_back"], "Tools")
        self.assertEqual(t["home_box_1"], "PD Req")
        self.assertEqual(t["brightness"], "80%")
        self.assertEqual(t["dim_after"], "60 s")
        self.assertEqual(t["screen_off"], "5 min")
        self.assertEqual(r["usb_now"], "HID")
        out = kr.render("settings", r)
        self.assertIn("Sweep step", out)
        self.assertIn("replug to apply", out)

    def test_the_retired_screenshot_row_is_gone(self):
        # Screenshots are always allowed since 2026-12-05: the K2 keeps the wire id (the ids after it stand) and drops the row
        a = kr.build_parser().parse_args(["settings"])
        link = self.link([])
        r = kr.COMMANDS["settings"](link, a)   # build byte 7: an older firmware that still has the row lists it
        self.assertIn("screenshot", [x["key"] for x in r["settings"]])
        now = kr.decode_settings(self.reply(self.VALUES, build=6))
        self.assertNotIn("screenshot", [x["key"] for x in now["settings"]])
        self.assertEqual({x["key"]: x["text"] for x in now["settings"]}["smoothing"], "Medium")
        out = kr.render("settings", now)
        self.assertNotIn("Screenshot", out)
        self.assertNotIn("not in this build", out)

    def test_a_retired_row_is_refused_by_name(self):
        class Link:
            def call(self, cmd, payload=b""):
                if payload:
                    raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
                return kr.parse_response(rsp(cmd, 1, 0, SettingsCommand.reply(SettingsCommand.VALUES, build=6)))
        for words in (["get", "screenshot"], ["set", "screenshot", "on"], ["get", "spec_after"], ["set", "spec_after", "on"]):
            with self.assertRaisesRegex(kr.FrameError, "was retired on 2026-12-"):
                kr.COMMANDS["settings"](Link(), kr.build_parser().parse_args(["settings", *words]))

    def test_cards_steps_names_the_dropped_rows(self):
        # a card whose plan passed the step table (steps blob format 4): the plain render warns with the count
        r = {"cards": "steps", "no": 3, "steps": [], "dropped": 9}
        self.assertIn("dropped 9 rows", kr.render("cards", r))
        self.assertNotIn("dropped", kr.render("cards", {"cards": "steps", "no": 3, "steps": []}))

    def test_set_by_word_or_number(self):
        sent = []
        a = kr.build_parser().parse_args(["settings", "set", "test_level", "light"])
        r = kr.COMMANDS["settings"](self.link(sent), a)
        self.assertEqual(sent[0], (kr.CMD_SETTINGS, bytes([1, 6, 1, 0, 0])))
        self.assertEqual(r["set"]["text"], "Light")
        a = kr.build_parser().parse_args(["settings", "set", "usb_link", "HID+WebUSB", "--confirm"])
        kr.COMMANDS["settings"](self.link(sent), a)
        self.assertEqual(sent[1], (kr.CMD_SETTINGS, bytes([1, 0, 9, 0, 1])))
        a = kr.build_parser().parse_args(["settings", "set", "screen_off", "1800"])
        kr.COMMANDS["settings"](self.link(sent), a)
        self.assertEqual(sent[2], (kr.CMD_SETTINGS, bytes([1, 15]) + (1800).to_bytes(2, "little") + b"\x00"))
        with self.assertRaises(kr.FrameError):
            kr.COMMANDS["settings"](self.link(sent), kr.build_parser().parse_args(["settings", "set", "smoothing", "fast"]))
        with self.assertRaises(kr.FrameError):   # the drive was removed in 1.4
            kr.COMMANDS["settings"](self.link(sent), kr.build_parser().parse_args(["settings", "set", "usb_link", "Drive"]))

    def test_get_one_row(self):
        a = kr.build_parser().parse_args(["settings", "get", "wake_port"])
        r = kr.COMMANDS["settings"](self.link([]), a)
        self.assertEqual((r["key"], r["text"]), ("wake_port", "Off"))

    def test_usb_guard_refusal_says_to_confirm(self):
        a = kr.build_parser().parse_args(["settings", "set", "usb_link", "WebUSB"])
        with self.assertRaises(kr.RemoteError) as e:
            kr.COMMANDS["settings"](self.link([], status=kr.STATUS_NEED_CONFIRM), a)
        self.assertIn("--confirm", str(e.exception))
        self.assertIn("drops the function", str(e.exception))

    def test_link_reset_action_reports_the_result(self):
        class Link:
            timeout_s = 1.0
            def call(self, cmd, payload=b""):
                return kr.parse_response(rsp(cmd, 1, 0, bytes([1])))
        a = kr.build_parser().parse_args(["action", "link-reset", "--confirm"])
        self.assertEqual(kr.COMMANDS["action"](Link(), a), {"action": "link-reset", "result": "resetting link (Hard Reset)"})


if __name__ == "__main__":
    unittest.main()


class Loud(unittest.TestCase):
    """Nothing is ignored silently: a K2 in the bootloader, an unanswered command, a reset that does not happen, a failed
    scrub each end in a message and a non-zero exit (2026-12-07: a factory-wipe sent to a K2 in DFU went unnoticed)."""
    BOOT = [{"product_string": k2_flasher.BOOT_PRODUCT, "serial_number": ""}]
    APP = [{"product_string": k2_flasher.APP_PRODUCT, "serial_number": "x"}]
    WIPE_OK = bytes([0]) + (152).to_bytes(2, "little") * 3 + bytes(2) + bytes(4) + bytes([0])

    class Transport:
        """Answers each request from `replies` (cmd -> (status, payload)), echoing its seq; None = silent."""
        def __init__(self, replies):
            self.replies, self.queue, self.closed = replies, [], 0

        def write(self, frame):
            cmd, seq = frame[2], frame[3]
            r = self.replies.get(cmd)
            if r is not None:
                self.queue.append(rsp(cmd, seq, r[0], r[1]))

        def read(self, timeout_ms):
            return self.queue.pop(0) if self.queue else b""

        def close(self):
            self.closed += 1

    def run_main(self, argv, transport=None, enum=None, opener=None):
        a = kr.build_parser().parse_args(["--timeout", "0.05"] + argv)
        seq = list(enum or [])
        def enumerate_fn():
            return seq.pop(0) if len(seq) > 1 else (seq[0] if seq else [])
        err = io.StringIO()
        with contextlib.ExitStack() as st:
            st.enter_context(mock.patch.object(kr, "open_transport", opener or (lambda path=None: transport)))
            st.enter_context(mock.patch.object(kr, "ENUMERATE", enumerate_fn))
            st.enter_context(mock.patch.object(kr, "PING_RETRY_S", 0.05))
            st.enter_context(mock.patch.object(kr, "WIPE_TIMEOUT_S", 0.05))
            st.enter_context(mock.patch.dict(kr.RESETS, {k: (v[0], 0.3) for k, v in kr.RESETS.items()}))
            st.enter_context(contextlib.redirect_stderr(err))
            st.enter_context(contextlib.redirect_stdout(io.StringIO()))
            code = kr._main(a)
        return code, err.getvalue()

    def test_a_bootloader_at_open_names_the_command_not_run(self):
        def opener(path=None):
            raise kr.BootloaderDetected("x")
        code, err = self.run_main(["factory-wipe", "--confirm"], opener=opener)
        self.assertEqual(code, 3)
        self.assertIn("bootloader (DFU): `factory-wipe` not run", err)

    def test_a_silent_bootloader_behind_app_strings_is_named(self):
        code, err = self.run_main(["factory-wipe", "--confirm"], self.Transport({}), enum=[self.BOOT])
        self.assertEqual(code, 3)
        self.assertIn("`factory-wipe` not run", err)

    def test_an_unanswered_command_is_not_confirmed(self):
        code, err = self.run_main(["reboot"], self.Transport({kr.CMD_PING: (0, b"")}), enum=[self.APP])
        self.assertEqual(code, 4)
        self.assertIn("`reboot`", err)
        self.assertIn("NOT confirmed", err)

    def test_a_wipe_is_confirmed_by_the_bootloader_enumerating(self):
        t = self.Transport({kr.CMD_FACTORY_WIPE: (0, self.WIPE_OK)})
        code, err = self.run_main(["factory-wipe", "--confirm"], t, enum=[self.APP, [], self.BOOT])
        self.assertEqual(code, 0)
        self.assertIn("confirmed: the K2 is the bootloader", err)

    def test_a_wipe_the_k2_never_acts_on_fails(self):
        t = self.Transport({kr.CMD_FACTORY_WIPE: (0, self.WIPE_OK)})
        code, err = self.run_main(["factory-wipe", "--confirm"], t, enum=[self.APP])
        self.assertEqual(code, 7)
        self.assertIn("never left the app", err)

    def test_a_refused_wipe_is_an_error_and_no_wait(self):
        t = self.Transport({kr.CMD_FACTORY_WIPE: (0, bytes([2]) + self.WIPE_OK[1:])})
        code, err = self.run_main(["factory-wipe", "--confirm"], t, enum=[self.APP])
        self.assertEqual(code, 6)
        self.assertIn("NOT in DFU", err)

    def test_dfu_and_reboot_are_confirmed(self):
        code, _ = self.run_main(["dfu", "--confirm"], self.Transport({kr.CMD_DFU_ENTER: (0, b"")}), enum=[self.APP, self.BOOT])
        self.assertEqual(code, 0)
        code, _ = self.run_main(["reboot"], self.Transport({kr.CMD_REBOOT: (0, b"")}), enum=[self.APP, [], self.APP])
        self.assertEqual(code, 0)
        code, err = self.run_main(["reboot"], self.Transport({kr.CMD_REBOOT: (0, b"")}), enum=[self.APP, [], self.BOOT])
        self.assertEqual(code, 7)
        self.assertIn("does not enumerate as the app", err)

    def test_a_failed_scrub_is_an_error(self):
        t = self.Transport({kr.CMD_STORE: (0, bytes(10))})
        code, err = self.run_main(["fs", "scrub"], t, enum=[self.APP])
        self.assertEqual(code, 6)
        self.assertIn("repack failed", err)

    def test_a_forced_vendor_pipe_refuses_a_k2_in_dfu(self):
        with mock.patch.object(kr.k2_usb, "vendor_wanted", lambda path=None: True), \
             mock.patch.object(kr, "ENUMERATE", lambda: self.BOOT):
            with self.assertRaises(kr.BootloaderDetected):
                kr.open_transport()
