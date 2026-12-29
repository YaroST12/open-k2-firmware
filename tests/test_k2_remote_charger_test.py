# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Exact suite wire/output vectors shared with test_remote_proto.cpp; no device."""
import contextlib
import io
import json
import struct
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import cxx_names  # noqa: E402
import k2_remote as kr
import step_label  # noqa: E402

HEADER = bytes([1, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0])
HEADER2 = bytes([2, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0,
                 0xFF, 0xFF, 7, 0, 0x10, 0, 4, 0, 0x12, 0x32, 0xFF,
                 0xA0, 0x8C, 0x50, 0xC3, 0x88, 0x13, 0x17, 0x44, 0x33, 0x22, 0x11, 0x81, 0x71, 0x97,
                 5, 35])   # item G: ps_rdy_timing (out of band + late), ps_rdy_max in 20 ms units
LEGACY = {"selection": None, "stage": None, "evidence": None, "resumed": 0}
ROW0 = bytes([2, 0, 1, 0x20, 0x4E, 0, 0, 0x58, 0x4D, 2, 0, 0, 0, 0, 0, 0])
ROW1 = bytes([0, 6, 1, 0x28, 0x23, 0xE8, 3, 0, 0, 1, 0, 0, 0x40, 0x32, 0xDC, 0xC0])
ROW2 = bytes([4, 0, 0, 0xE0, 0x2E, 0, 0, 0, 0, 3, 11, 7, 0, 0, 0, 0])
EXPECTED_ROWS = [
    {"index": 0, "group": "qc3", "protocol": "qc3", "pos": 0, "target_mv": 20000, "request_ma": 0,
     "measured_mv": 19800, "result": "pass", "reason": "none", "detail": 0, "detail_reason": "none",
     "raw_pdo": 0, "continuous": True, "avs": False, "sweep": False},
    {"index": 1, "group": "pd", "protocol": "pd-pps", "pos": 6, "target_mv": 9000, "request_ma": 1000,
     "measured_mv": 0, "result": "running", "reason": "none", "detail": 0, "detail_reason": "none",
     "raw_pdo": 0xC0DC3240, "continuous": True, "avs": False, "sweep": False},
    {"index": 2, "group": "afc", "protocol": "afc", "pos": 0, "target_mv": 12000, "request_ma": 0,
     "measured_mv": 0, "result": "fail", "reason": "request failed", "detail": 7, "detail_reason": "no response",
     "raw_pdo": 0, "continuous": False, "avs": False, "sweep": False},
]


# 0x0B req [10] (the now): interlude, what, pos, mv(2), then the name; the vectors of test_remote_proto.cpp test_charger_test_now_wire.
NOW_ROW = bytes(5)
NOW_SPEC = bytes([3, 2, 2, 0x54, 0x1F]) + b"PPS 8.02V"   # the PD spec stage at PPS pos 2, 8020 mV
NOW_CEILING = bytes([2, 0, 0, 0, 0]) + b"SVOOC ceiling"
NOW_SWEEP = bytes([0, 0, 53, 0xE8, 0x1C])   # a sweep row: 53 % of its range, 7400 mV out


class Link:
    def __init__(self, payloads):
        self.payloads = list(payloads)
        self.sent = []

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, payload))
        assert cmd == 0x0B, "only read-only command allowed"
        p = self.payloads.pop(0)
        if isinstance(p, Exception):
            raise p
        return kr.Response(cmd, len(self.sent), 0, p)


def page(meta, start, rows):
    return meta[:13] + bytes([start, len(rows)]) + meta[15:] + b"".join(rows)


class ChargerTest(unittest.TestCase):
    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])

    def test_exact_request(self):
        frame = kr.pack_request(kr.CMD_CHARGER_TEST, 9, bytes([0, 4, 3, 2, 1, 8, 7, 6, 5]))
        self.assertEqual(frame, bytes([0xA5, 0x4B, 0x0B, 9, 9, 0, 4, 3, 2, 1, 8, 7, 6, 5]) + bytes(50))

    def test_exact_status_and_wire(self):
        link = Link([HEADER, NOW_ROW])
        expected = {"schema": 1, "run_id": 0x01020304, "revision": 0x05060708, "state": "holding",
                    "reason": "none", "total": 3, "current": 1, "steps": [], **LEGACY,
                    "now": {"interlude": "row", "name": None, "spec_point": None, "sweep": None}}
        self.assertEqual(kr.cmd_charger_test(link, self.args("status")), expected)
        self.assertEqual(link.sent, [(0x0B, b"\x02"), (0x0B, b"\x0a")])
        expected.pop("now")
        wire = bytes([0xA6, 0x4B, 0x0B, 9, 0, 47]) + page(HEADER, 0, [ROW0, ROW1]) + bytes(11)
        self.assertEqual(len(wire), 64)
        decoded = kr.decode_charger_test(kr.parse_response(wire).payload)
        self.assertEqual(decoded, dict(expected, start=0, count=2, steps=EXPECTED_ROWS[:2]))

    def test_exact_results_and_export_in_all_states(self):
        for state in range(8):
            with self.subTest(state=state):
                meta = bytearray(HEADER)
                meta[9] = state
                meta[10] = 17 if state == 7 else 16 if state == 6 else 0
                meta = bytes(meta)
                link = Link([meta, page(meta, 0, [ROW0, ROW1]), page(meta, 2, [ROW2]), meta])
                with patch.object(Path, "write_text") as write:
                    result = kr.cmd_charger_test(link, self.args("results", "--out", "host-build/evidence.json"))
                    expected = {"schema": 1, "run_id": 0x01020304, "revision": 0x05060708,
                                "state": kr.TEST_STATES[state], "reason": kr.TEST_REASONS[meta[10]],
                                "total": 3, "current": 1, **LEGACY, "steps": EXPECTED_ROWS}
                    self.assertEqual(result, expected)
                    write.assert_called_once_with(json.dumps(expected, indent=2) + "\n")
                self.assertEqual(link.sent, [(0x0B, b"\x02"), (0x0B, bytes([0, 4, 3, 2, 1, 8, 7, 6, 5])),
                                            (0x0B, bytes([2, 4, 3, 2, 1, 8, 7, 6, 5])), (0x0B, b"")])
        self.assertEqual(kr.render("charger-test", expected),
                         "run 16909060 rev 84281096: unsafe (5V release failed); step 1/3\n"
                         "  PASS = negotiation / voltage hold, not power or PD revision checks\n"
                         "  legacy schema: selection / source evidence unavailable; some entries omitted\n"
                         "  0: qc3 20000 mV -> 19800 mV pass (none; none)\n"
                         "  1: pd-pps 9000 mV -> 0 mV running (none; none)\n"
                         "  2: afc 12000 mV -> 0 mV fail (request failed; no response)")

    def test_export_names_the_qc3_maximum(self):
        """QC3 5/9/12 V pass and QC3 Class B's 20 V climb ending at 13561 mV (a Class A charger): the export says so."""
        ok, ca = kr.TEST_RESULTS.index("pass"), kr.TEST_REASONS.index("Class A only (no 20 V)")
        def row(alg, mv, measured, result=ok, why=0):
            return struct.pack("<BBBHHHBBBI", kr.TEST_ALGORITHMS.index(alg), 0, 1, mv, 0, measured, result, why, 0, 0)
        rows = [row("qc3", 5000, 5005), row("qc3", 9000, 8798), row("qc3", 12000, 11794),
                row("qc3b", 20000, 13561, kr.TEST_RESULTS.index("skip"), ca)]
        meta = bytearray(HEADER2)
        meta[11], meta[12] = len(rows), len(rows)
        meta[15:19] = struct.pack("<I", kr.TEST_ALL)   # the rows run
        meta = bytes(meta)
        link = Link([meta, *[page(meta, n, [r]) for n, r in enumerate(rows)], meta])
        self.assertEqual(kr.cmd_charger_test(link, self.args("results"))["qc3_max_mv"], 13561)
        failed = [rows[0], row("qc3", 9000, 6100, kr.TEST_RESULTS.index("fail"), kr.TEST_REASONS.index("timeout")), *rows[2:]]
        link = Link([meta, *[page(meta, n, [r]) for n, r in enumerate(failed)], meta])
        self.assertNotIn("qc3_max_mv", kr.cmd_charger_test(link, self.args("results")))

    def test_empty_and_maximum_bounded_results(self):
        empty = bytes([1]) + bytes(14)
        link = Link([empty, empty])
        self.assertEqual(kr.cmd_charger_test(link, self.args("results"))["steps"], [])
        self.assertEqual(link.sent, [(0x0B, b"\x02"), (0x0B, b"")])
        meta = HEADER[:11] + bytes([95, 95, 0, 0])
        pages = [page(meta, n, [ROW0] * min(2, 95 - n)) for n in range(0, 95, 2)]
        link = Link([meta, *pages, meta])
        result = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual([r["index"] for r in result["steps"]], list(range(95)))
        self.assertEqual(len(link.sent), 50)

    def test_no_partial_export_on_mutation_or_errors(self):
        changed = bytearray(HEADER); changed[5] += 1
        for bad, reads in ((bytes(changed), kr.RESULTS_ATTEMPTS), (page(HEADER, 0, []), kr.RESULTS_ATTEMPTS),
                           (page(HEADER, 1, [ROW0]), kr.RESULTS_ATTEMPTS),
                           (kr.RemoteError(kr.STATUS_BUSY, kr.CMD_CHARGER_TEST), kr.RESULTS_ATTEMPTS),
                           (kr.RemoteError(kr.STATUS_UNKNOWN_CMD, kr.CMD_CHARGER_TEST), 1), (kr.RemoteTimeout("timeout"), 1)):
            with self.subTest(bad=bad), patch.object(Path, "write_text") as write:
                link = Link([HEADER, bad] * reads)   # a moving table is read again, a bounded number of times; other errors end at once
                with self.assertRaises((kr.FrameError, kr.RemoteError, kr.RemoteTimeout)):
                    kr.cmd_charger_test(link, self.args("results", "--out", "host-build/evidence.json"), sleep=lambda s: None)
                write.assert_not_called()
                self.assertEqual(len(link.sent), 2 * reads)
        link = Link([HEADER, page(HEADER, 0, [ROW0, ROW1]), page(HEADER, 2, [ROW2]), bytes(changed)] * kr.RESULTS_ATTEMPTS)
        with patch.object(Path, "write_text") as write, self.assertRaises(kr.FrameError):
            kr.cmd_charger_test(link, self.args("results", "--out", "host-build/evidence.json"), sleep=lambda s: None)
        write.assert_not_called()
        self.assertIn("retry charger-test results", str(kr.RemoteError(4, 0x0B)))

    def test_results_changed_under_the_read_is_read_again(self):
        """ct_start, 2026-11-11: the summary fetch ended a 14 min run with `busy (RAM results changed)`; a revision that moves under
        the read (Busy on a page, or a page that no longer matches) is read again, bounded, with a pause."""
        changed = bytearray(HEADER); changed[5] += 1
        good = [HEADER, page(HEADER, 0, [ROW0, ROW1]), page(HEADER, 2, [ROW2]), HEADER]
        busy = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_CHARGER_TEST)
        for name, bad_tail in (("busy on a page", [HEADER, busy]), ("page of another revision", [HEADER, page(bytes(changed), 0, [ROW0, ROW1])]),
                               ("table moved by the closing read", [HEADER, page(HEADER, 0, [ROW0, ROW1]), page(HEADER, 2, [ROW2]), bytes(changed)])):
            for failures in range(kr.RESULTS_ATTEMPTS):   # 0..N-1 unsettled reads, then a settled one
                with self.subTest(case=name, failures=failures):
                    sleeps, link = [], Link(bad_tail * failures + good)
                    for a in (self.args("results"), self.args("summary")):
                        sleeps.clear(); link.payloads = list(bad_tail * failures + good)
                        result = kr.cmd_charger_test(link, a, sleep=sleeps.append)
                        self.assertEqual(result["steps"], EXPECTED_ROWS)
                        self.assertEqual(sleeps, [kr.RESULTS_RETRY_S] * failures)

    def test_results_that_never_settle_fail_clearly(self):
        busy = kr.RemoteError(kr.STATUS_BUSY, kr.CMD_CHARGER_TEST)
        link, sleeps = Link([HEADER, busy] * kr.RESULTS_ATTEMPTS), []
        with self.assertRaises(kr.FrameError) as ctx:
            kr.cmd_charger_test(link, self.args("summary"), sleep=sleeps.append)
        self.assertIn(f"kept changing in {kr.RESULTS_ATTEMPTS} reads", str(ctx.exception))
        self.assertEqual(len(link.sent), 2 * kr.RESULTS_ATTEMPTS)
        self.assertEqual(len(sleeps), kr.RESULTS_ATTEMPTS - 1)   # no pause after the last read
        # a Busy that is not this table's (another command) is not retried
        link = Link([HEADER, kr.RemoteError(kr.STATUS_BUSY, kr.CMD_BUTTON)])
        with self.assertRaises(kr.RemoteError):
            kr.cmd_charger_test(link, self.args("results"), sleep=sleeps.append)
        self.assertEqual(len(link.sent), 2)

    def test_bad_wire_shape_and_enums(self):
        good = page(HEADER, 0, [ROW0, ROW1])
        for p in (b"", HEADER[:14], HEADER + b"\0", good[:-1], good + b"\0"):
            with self.assertRaises(kr.FrameError):
                kr.decode_charger_test(p)
        for offset, value in ((0, 2), (9, 12), (10, 20),   # state 11 = the PD spec stage, 12 is past the enum (11, 96), (12, 4), (13, 4), (14, 3),
                              (15, 10), (17, 0x80), (24, 5), (25, 20)):
            bad = bytearray(good); bad[offset] = value
            with self.subTest(offset=offset), self.assertRaises(kr.FrameError):
                kr.decode_charger_test(bad)
        with self.assertRaises(kr.FrameError):
            kr.cmd_charger_test(Link([good]), self.args("status"))

    def test_protocol_and_driver_detail(self):
        for pdo, flags, expected in ((0x00019064, 0, "pd-fixed"), (0xD0000000, 2, "pd-avs"),
                                      (0x80000000, 0, "pd-other")):
            row = struct.pack("<BBBHHHBBBI", 0, 1, flags, 5000, 1000, 0, 3, 11, 128 + 6, pdo)
            step = kr.decode_charger_test(page(HEADER, 0, [row]))["steps"][0]
            self.assertEqual(step["protocol"], expected)
            self.assertEqual(step["detail_reason"], kr.PD_ERRS[6])

    def test_no_mutating_cli_operations(self):
        # start / cancel are the device's own START and stop (ChargerTestStartTest); nothing else changes the suite
        for command in ("stop", "clear", "reset"):
            with patch("sys.stderr"), self.assertRaises(SystemExit):
                self.args(command)
        for args in (("status", "--out", "file.json"), ("results", "--confirm"), ("results", "--allow-inline")):
            with patch("sys.stderr"), self.assertRaises(SystemExit):
                self.args(*args)

    def test_schema2_exact_origin_selection_and_pages(self):
        modern_rows = [bytes([6]) + ROW0[1:], bytes([4]) + ROW1[1:], bytes([8]) + ROW2[1:]]
        link = Link([HEADER2, *[page(HEADER2, i, [r]) for i, r in enumerate(modern_rows)], HEADER2])
        with patch.object(Path, "write_text") as write:
            r = kr.cmd_charger_test(link, self.args("results", "--out", "host-build/evidence.json"))
        write.assert_called_once_with(json.dumps(r, indent=2) + "\n")
        self.assertEqual(r["selection"]["run_mask"], 0x7ffff)
        self.assertEqual(len(r["selection"]["run"]), 19)
        self.assertEqual(r["selection"]["configured"], ["pps", "pd3.2-revision"])
        self.assertEqual(r["stage"], "review")
        self.assertNotIn("cursor", r)   # a UI detail: status only, never in the evidence export
        self.assertEqual(kr.decode_charger_test(HEADER2)["cursor"], 9)
        self.assertEqual(r["evidence"], {
            "origin": "run-start", "source_session": 0x11223344, "raw_header": 0x7181, "pdo_count": 7,
            "wire_revision_code": 2, "wire_revision": "PD3.x",
            "source_rmdo": {"revision": "3.2", "version": "1.7", "provenance": "source self-report"},
            "advertised": {"pps": True, "epr_table": True, "spr_avs": True, "epr_capable": True, "partial_epr": True},
            "monitor_mv": 36000, "physical_cable": {"observed": True, "max_mv": 50000, "max_ma": 5000},
            "spoof_on": True, "independent_revision_tested": False,
            "ps_rdy": {"out_of_band": True, "inferred": False, "late": True, "worst_ms": 700}, "cut_retries": 0, "dpdm": "unknown",
            "pass_scope": "negotiation and measured voltage only; not rated-current/power or PD revision checks"})
        self.assertEqual([s["algorithm"] for s in r["steps"]], ["qc3", "pps", "afc"])
        self.assertEqual([s["group"] for s in r["steps"]], ["qc3", "pd", "afc"])
        self.assertEqual([s["protocol"] for s in r["steps"]], ["qc3", "pps", "afc"])
        self.assertEqual(link.sent, [(0x0B, b"\x02"),
            *[(0x0B, bytes([2, i, 4, 3, 2, 1, 8, 7, 6, 5])) for i in range(3)], (0x0B, b"\x02")])
        self.assertIn("RMDO 3.2 self-report", kr.render("charger-test", r))
        self.assertIn("not power or PD revision checks", kr.render("charger-test", r))
        self.assertIn("PS_RDY quirks: out of band, late (worst 700 ms)", kr.render("charger-test", r))

    def test_schema2_ps_rdy_timing_decode(self):
        # item G: the two header bytes after the PDO-count byte; no flag, no note
        quiet = bytearray(HEADER2); quiet[40:42] = bytes([0, 0])
        e = kr.decode_charger_test(bytes(quiet))["evidence"]["ps_rdy"]
        self.assertEqual(e, {"out_of_band": False, "inferred": False, "late": False, "worst_ms": 0})
        self.assertNotIn("PS_RDY quirks", kr.render("charger-test", kr.decode_charger_test(bytes(quiet))))
        inferred = bytearray(HEADER2); inferred[40:42] = bytes([2, 255])
        e = kr.decode_charger_test(bytes(inferred))["evidence"]["ps_rdy"]
        self.assertEqual(e, {"out_of_band": False, "inferred": True, "late": False, "worst_ms": 5100})
        self.assertIn("PS_RDY quirks: inferred (worst 5100 ms)", kr.render("charger-test", kr.decode_charger_test(bytes(inferred))))
        # bits 3..7 of the same byte are the run's port-cut retries (steps asked again after a legacy port's own 5 V cut)
        cut = bytearray(HEADER2); cut[40:42] = bytes([4 | (3 << 3), 35])
        r = kr.decode_charger_test(bytes(cut))["evidence"]
        self.assertEqual(r["cut_retries"], 3)
        self.assertEqual(r["ps_rdy"], {"out_of_band": False, "inferred": False, "late": True, "worst_ms": 700})
        cut[40] = 31 << 3   # saturated, no timing flag; older firmware sends this, and the D+/D- check stays "unknown"
        r = kr.decode_charger_test(bytes(cut))["evidence"]
        self.assertEqual((r["cut_retries"], r["ps_rdy"]["late"], r["dpdm"]), (31, False, "unknown"))
        # run-selected bits 30..31: the D+/D- check of this attach; the level and the selection read as before
        for bits, word in ((0, "unknown"), (1, "open"), (2, "short")):
            d = bytearray(HEADER2); d[15:19] = ((bits << 30) | (2 << 28) | 1).to_bytes(4, "little")
            r = kr.decode_charger_test(bytes(d))
            self.assertEqual((r["evidence"]["dpdm"], r["selection"]["run_level"], r["selection"]["run_mask"]), (word, "deep", 1))
        self.assertEqual(kr.decode_charger_test(HEADER2[:40])["evidence"]["dpdm"], "unknown")
        self.assertEqual(kr.decode_charger_test(bytes(quiet))["evidence"]["cut_retries"], 0)

    def test_schema2_run_bit_27_is_the_dark_charger(self):
        quiet = bytearray(HEADER2)
        self.assertFalse(kr.decode_charger_test(bytes(quiet))["selection"]["dark"])
        mask = int.from_bytes(quiet[15:19], "little")
        quiet[15:19] = (mask | 1 << 27).to_bytes(4, "little")
        r = kr.decode_charger_test(bytes(quiet))
        self.assertTrue(r["selection"]["dark"])
        self.assertEqual(r["selection"]["run_mask"], 0x7ffff)

    def test_schema2_old_40_byte_header_still_decodes(self):
        # firmware up to v1.0-400 sends a 40-byte schema-2 header: no ps_rdy timing bytes. ct_start.py died on it.
        old = HEADER2[:40]
        r = kr.decode_charger_test(old)
        self.assertEqual((r["schema"], r["stage"], r["count"], r["cursor"]), (2, "review", 0, 9))
        self.assertEqual(r["evidence"]["pdo_count"], 7)
        self.assertEqual(r["evidence"]["monitor_mv"], 36000)
        self.assertIsNone(r["evidence"]["ps_rdy"])   # not reported by this firmware, which is not "no quirks"
        self.assertEqual(r["evidence"]["cut_retries"], 0)
        paged = kr.decode_charger_test(page(old, 0, [ROW0]))
        self.assertNotIn("PS_RDY quirks", kr.render("charger-test", r))
        # the two shapes are told apart by length alone: 40/56 old, 42/58 new; the row decodes the same under both
        new = kr.decode_charger_test(page(HEADER2, 0, [ROW0]))
        self.assertEqual(new["evidence"]["ps_rdy"]["worst_ms"], 700)
        self.assertEqual(paged["count"], 1)
        self.assertEqual(paged["steps"], new["steps"])
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(HEADER2[:41])
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(old + bytes(3))

    def test_schema2_draft_bit31_is_the_pps_sweep_flag(self):
        # remote_proto.hpp: draft_selected bit 31 = the PPS deep sweep on (an Options flag, not a test);
        # with the sweep on, status must still decode (hardware 7a1a5ed: "invalid charger-test selection")
        h = bytearray(HEADER2)
        draft = struct.unpack_from("<I", h, 19)[0]
        struct.pack_into("<I", h, 19, draft | (1 << 31))
        r = kr.decode_charger_test(bytes(h))
        self.assertTrue(r["selection"]["pps_sweep"])
        self.assertEqual(r["selection"]["configured_mask"], draft)
        self.assertEqual(r["selection"]["configured"], ["pps", "pd3.2-revision"])
        self.assertFalse(kr.decode_charger_test(HEADER2)["selection"]["pps_sweep"])
        struct.pack_into("<I", h, 19, draft | (1 << 26))   # an unknown bit below the flags and the level still fails
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(bytes(h))

    def test_schema2_draft_bits_28_29_are_the_level(self):
        # remote_proto.hpp: draft_selected bits 28..29 = the level of the next run (charger_test::Level: 0 Medium, 1 Light,
        # 2 Deep); 3 is no level and fails like any unknown bit
        h = bytearray(HEADER2)
        draft = struct.unpack_from("<I", h, 19)[0]
        self.assertEqual(kr.decode_charger_test(HEADER2)["selection"]["level"], "medium")
        for code, name in ((1, "light"), (2, "deep")):
            struct.pack_into("<I", h, 19, draft | (code << 28))
            r = kr.decode_charger_test(bytes(h))
            self.assertEqual(r["selection"]["level"], name)
            self.assertEqual(r["selection"]["configured_mask"], draft)
        struct.pack_into("<I", h, 19, draft | (3 << 28))
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(bytes(h))

    def test_schema2_run_bits_28_29_are_the_run_level(self):
        # remote_proto.hpp: run_selected bits 28..29 = the level the run in hand ran at (selection.run_level), apart from the
        # draft's level; 3 is no level and fails
        h = bytearray(HEADER2)
        run = struct.unpack_from("<I", h, 15)[0]
        self.assertEqual(kr.decode_charger_test(HEADER2)["selection"]["run_level"], "medium")
        for code, name in ((1, "light"), (2, "deep")):
            struct.pack_into("<I", h, 15, run | (code << 28))
            r = kr.decode_charger_test(bytes(h))
            self.assertEqual(r["selection"]["run_level"], name)
            self.assertEqual(r["selection"]["level"], "medium")
            self.assertEqual(r["selection"]["run_mask"], run)
        struct.pack_into("<I", h, 15, run | (3 << 28))
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(bytes(h))

    def test_schema2_draft_bit30_is_the_avs_sweep_flag(self):
        # remote_proto.hpp: draft_selected bit 30 = the AVS deep sweep on (an Options flag, like bit 31)
        h = bytearray(HEADER2)
        draft = struct.unpack_from("<I", h, 19)[0]
        struct.pack_into("<I", h, 19, draft | (1 << 30) | (1 << 31))
        r = kr.decode_charger_test(bytes(h))
        self.assertTrue(r["selection"]["avs_sweep"])
        self.assertTrue(r["selection"]["pps_sweep"])
        self.assertEqual(r["selection"]["configured_mask"], draft)
        self.assertEqual(r["selection"]["configured"], ["pps", "pd3.2-revision"])
        self.assertFalse(kr.decode_charger_test(HEADER2)["selection"]["avs_sweep"])

    def test_schema2_draft_bit27_is_the_scp_sweep_flag(self):
        # remote_proto.hpp: draft_selected bit 27 = the SCP deep sweep on (an Options flag above the algorithm bits)
        h = bytearray(HEADER2)
        draft = struct.unpack_from("<I", h, 19)[0]
        struct.pack_into("<I", h, 19, draft | (1 << 27))
        r = kr.decode_charger_test(bytes(h))
        self.assertTrue(r["selection"]["scp_sweep"])
        self.assertEqual(r["selection"]["configured_mask"], draft)
        self.assertFalse(kr.decode_charger_test(HEADER2)["selection"]["scp_sweep"])

    def test_sweep_row_wire_bit5_detail_is_the_point_count(self):
        # remote_proto.hpp: a deep-sweep row sets flags bit 5 and carries the recorded point count in the
        # detail byte (the in-RAM kDetailSweep marker 161 was the old wording); 61 points must read as 61.
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0x20, 5000, 5000, 20978, 2, 0, 61, 0xC0DC3240)
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertTrue(step["sweep"])
        self.assertEqual(step["detail"], 61)
        self.assertEqual(step["detail_reason"], "deep sweep (61 points)")
        # the full flag byte is legal: bits 0-4 plus the sweep bit
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0x3F, 5000, 5000, 20978, 2, 0, 61, 0xC0DC3240)
        self.assertTrue(kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]["sweep"])
        # bit 7 is still rejected (bit 6 is the Xiaomi flag)
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0x80, 5000, 5000, 20978, 2, 0, 61, 0xC0DC3240)
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [row]))
        # the SCP sweep row (group 6) sets bit 5 too: the detail is its point count, not an engine failure code
        row = struct.pack("<BBBHHHBBBI", 10, 0, 0x20, 4500, 3000, 11000, 2, 0, 71, 11000 << 16 | 4500)
        scp = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((scp["sweep"], scp["detail_reason"]), (True, "deep sweep (71 points)"))
        self.assertEqual(kr.step_label.label(scp), "SCP 4.5-11V")
        # a QC3 sweep row (algorithm 6) keeps no cells, so no point count on the wire: no "(0 points)" (Blade H1 bank, 2026-12-16)
        row = struct.pack("<BBBHHHBBBI", 6, 0, 0x20, 13800, 0, 13564, 3, 11, 0, 20000 << 16 | 3600)
        qc3 = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((qc3["sweep"], qc3["detail_reason"]), (True, "deep sweep"))
        # older firmware: no bit 5, the kDetailSweep marker in the detail byte
        row = struct.pack("<BBBHHHBBBI", 0, 6, 0, 5000, 5000, 20978, 2, 0, 161, 0xC0DC3240)
        step = kr.decode_charger_test(page(HEADER, 0, [row]))["steps"][0]
        self.assertFalse(step["sweep"])
        self.assertEqual(step["detail_reason"], "deep sweep")

    def test_schema2_skip_variants_never_become_pass(self):
        meta = bytearray(HEADER2); meta[11] = meta[12] = 5; meta[9] = 5
        selected = [16, 17, 18, 14, 15]
        rows = [struct.pack("<BBBHHHBBBI", a, 0, 0, 0, 0, 0, 4, 20 if a >= 16 else 4, 0, 0) for a in selected]
        r = kr.cmd_charger_test(Link([meta, *[page(meta, i, [row]) for i, row in enumerate(rows)], meta]), self.args("results"))
        self.assertEqual([s["result"] for s in r["steps"]], ["skip"] * 5)
        self.assertEqual([s["explanation"] for s in r["steps"]], [
            "No independent PD3.0 test", "No independent PD3.1 test", "No independent PD3.2 test",
            "not implemented", "not implemented"])
        for a in selected[:3]:  # UFCS/VIVO (14, 15) now run and may pass
            row = struct.pack("<BBBHHHBBBI", a, 0, 0, 0, 0, 0, 2, 0, 0, 0)
            with self.assertRaises(kr.FrameError):
                kr.decode_charger_test(page(meta, 0, [row]))
        bad = bytes([0]) + ROW0[1:]
        self.assertEqual(len(kr.decode_charger_test(page(HEADER2, 0, [bad]))["warnings"]), 1)   # pd2-fixed passed on a PD3 wire: a warning

    def test_unrun_pd_rows_do_not_trip_the_wire_revision_check(self):
        # A stopped run (power lost on a USB-A port) still lists its PD rows as pending; the wire says PD2 (code 1) while the
        # pd3x-fixed row never ran. Reading the results must work; a row that ran and contradicts the wire still fails.
        def meta_with(wire, state=6):   # state 6 = stopped
            m = bytearray(HEADER2); m[23] = (m[23] & ~3) | wire; m[9] = state
            return m
        def row(code, result, why=0):
            return struct.pack("<BBBHHHBBBI", code, 0, 0, 5000, 0, 0, result, why, 0, 0)
        for wire, code, result, why in ((1, 1, 0, 0), (1, 1, 1, 0), (1, 1, 4, 2), (2, 0, 0, 0), (2, 0, 1, 0)):
            with self.subTest(wire=wire, code=code, result=result):
                d = kr.decode_charger_test(page(meta_with(wire), 0, [row(code, result, why)]))
                self.assertEqual(d["steps"][0]["algorithm"], kr.TEST_ALGORITHMS[code])
        # The whole read over the wire: two pending PD rows, the wire says PD2.
        m = meta_with(1); m[11] = 2
        r = kr.cmd_charger_test(Link([bytes(m), page(m, 0, [row(1, 0)]), page(m, 1, [row(0, 0)]), bytes(m)]), self.args("results"))
        self.assertEqual([s["result"] for s in r["steps"]], ["pending", "pending"])
        # A row that ran and contradicts the wire (pd2-fixed on a PD3 wire, pd3x on a PD2 one, any PD row on an unknown wire) decodes
        # with a warning: the results of the other rows must stay readable.
        for wire, code in ((2, 0), (1, 1), (0, 0), (0, 1)):
            for result in (2, 3):
                with self.subTest(wire=wire, code=code, ran=result):
                    d = kr.decode_charger_test(page(meta_with(wire), 0, [row(code, result)]))
                    self.assertEqual(d["steps"][0]["algorithm"], kr.TEST_ALGORITHMS[code])
                    self.assertEqual(len(d["warnings"]), 1)
        self.assertNotIn("warnings", kr.decode_charger_test(page(meta_with(2), 0, [row(1, 2)])))
        m = meta_with(0); m[11] = 2   # the whole read keeps the rows and carries the warnings (A port: no source caps, wire unknown)
        r = kr.cmd_charger_test(Link([bytes(m), page(m, 0, [row(0, 2)]), page(m, 1, [row(1, 3)]), bytes(m)]), self.args("results"))
        self.assertEqual([s["result"] for s in r["steps"]], ["pass", "fail"])
        self.assertEqual(len(r["warnings"]), 2)

    def test_a_pending_row_is_not_decoded_as_a_sink_answer(self):
        # A Pending step-walk row's detail byte is not a sink ReqAnswer: it must print "not run", not "ok".
        def meta():
            m = bytearray(HEADER2); m[23] = (m[23] & ~3) | 2; m[9] = 6   # wire PD3, state stopped
            return m
        def row(result, detail):
            return struct.pack("<BBBHHHBBBI", 4, 0, 0, 9000, 0, 0, result, 0, detail, 0)   # pps, group pd
        d = kr.decode_charger_test(page(meta(), 0, [row(0, 1)]))   # pending, detail 1
        self.assertEqual(d["steps"][0]["result"], "pending")
        self.assertEqual(d["steps"][0]["detail_reason"], "not run")
        d = kr.decode_charger_test(page(meta(), 0, [row(2, 1)]))   # a row that ran: detail 1 = the sink's "ok"
        self.assertEqual(d["steps"][0]["result"], "pass")
        self.assertEqual(d["steps"][0]["detail_reason"], "ok")

    def test_reason_54_lines_open_decodes(self):
        # D+/D- read open on a non-PD source: every D+/D- unit skips with this one reason (a one-sided C plug or a charge-only cable)
        self.assertEqual(kr.TEST_REASONS[54], "D+/D- open: flip or data cable")
        row = struct.pack("<BBBHHHBBBI", 2, 4, 0, 5000, 0, 0, 4, 54, 0, 0)   # a QC2-ish 5 V row, skip, why 54
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"], step["explanation"]), ("skip", "D+/D- open: flip or data cable", "lines open"))

    def test_reason_42_withdrawn_by_source_decodes(self):
        # Hardware-run item 8 (2026-11-09): the re-plan row's new Reason::Withdrawn (#42)
        # must decode, not raise FrameError("invalid charger-test row") - ct_start.py crashed at the summary with it.
        self.assertEqual(len(kr.TEST_REASONS), 63)   # + MaxRefused (#62) + NotBbk (#55) + NoVbusOppo (#56) + Dips (#57) + CutNoReply (#58) + NoQc2Level (#59) + QcFloor (#60) + ScpFloor (#61); 43 reasons + WrongVoltage (#43) + NeedsLoad (#44) + Floored (#45) + StepResolution (#46) + Loop (#47) + Advertised (#48) + LightLevel (#49) + PortCuts (#50) + Folded (#51) + MiChain (#52) + ProgCheck (#53) + LinesOpen (#54)
        self.assertEqual(kr.TEST_REASONS[42], "withdrawn by source")
        row = struct.pack("<BBBHHHBBBI", 2, 4, 0, 20000, 0, 0, 4, 42, 0, 0)   # a pd3-fixed 20 V row, skip, why 42
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("skip", "withdrawn by source"))
        self.assertEqual(step["explanation"], "withdrawn by source")
        bad = bytearray(row); bad[10] = 63   # the why byte, one past the last reason, still fails the row check
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [bytes(bad)]))

    def test_reason_43_wrong_voltage_on_5v_contract_decodes(self):
        # ROADMAP 2026-11-09: a 5 V contract (PS_RDY at PDO 1) held at the
        # wrong voltage (pattern shared-bus-split) fails the unit as Reason::WrongVoltage (#43), not "no PD
        # after re-attach" - the row must decode with the measured (highest) VBUS, not raise FrameError.
        self.assertEqual(kr.TEST_REASONS[43], "wrong voltage on 5V contract")
        row = struct.pack("<BBBHHHBBBI", 2, 1, 0, 5000, 0, 7600, 3, 43, 0, 0)   # a PD-row 5 V, fail, why 43, measured 7.6 V
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("fail", "wrong voltage on 5V contract"))
        self.assertEqual(step["explanation"], "wrong voltage on 5V contract")
        self.assertEqual(step["measured_mv"], 7600)
        bad = bytearray(row); bad[10] = 63   # the why byte, one past the last reason, still fails the row check
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [bytes(bad)]))

    def test_reason_44_needs_load_decodes(self):
        # pattern pps-off-at-no-load (splitter run 2026-11-10): a PPS level the source accepted and then dropped at ~0 mA
        # is Reason::NeedsLoad (#44), a Skip - the row must decode with the measured collapse voltage, not raise FrameError.
        self.assertEqual(kr.TEST_REASONS[44], "needs load")
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0, 11000, 3200, 1800, 4, 44, 0, 0)   # a PPS 11 V row, skip, why 44, measured 1.8 V
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("skip", "needs load"))
        self.assertEqual(step["explanation"], "needs load")
        self.assertEqual(step["measured_mv"], 1800)
        bad = bytearray(row); bad[10] = 63   # one past the last reason
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [bytes(bad)]))

    def test_reasons_45_46_decode(self):
        # ROADMAP "PPS coverage": 45 = a low edge the source cannot reach (fail, measured = the floor),
        # 46 = a PPS step-walk whose +20 mV step was not followed (fail, detail = the measured move in mV)
        self.assertEqual(kr.TEST_REASONS[45], "floored above target")
        self.assertEqual(kr.TEST_REASONS[46], "step resolution")
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0, 3300, 1000, 5000, 3, 45, 0, 0)   # a PPS 3.3 V row, fail, why 45, measured 5 V
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("fail", "floored above target"))
        self.assertEqual(step["measured_mv"], 5000)
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0, 8000, 1000, 8100, 3, 46, 100, 0)   # the step walk, fail, why 46, detail 100 mV
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"], step["detail"]), ("fail", "step resolution", 100))
        self.assertEqual(step["explanation"], "step resolution 100mV")
        bad = bytearray(row); bad[10] = 63   # one past the last reason
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [bytes(bad)]))

    def test_reasons_48_49_light_level_decode(self):
        # Light runs (user decision 2026-11-15): 48 = an offer the source lists, recorded and never requested (a skip),
        # 49 = a legacy level a Light run does not ask (a skip)
        self.assertEqual(kr.TEST_REASONS[48], "advertised")
        self.assertEqual(kr.TEST_REASONS[49], "light run: not asked")
        row = struct.pack("<BBBHHHBBBI", 2, 4, 0, 20000, 3000, 0, 4, 48, 0, 0)   # a pd3-fixed 20 V row, skip, why 48
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("skip", "advertised"))
        row = struct.pack("<BBBHHHBBBI", 5, 1, 0, 9000, 0, 0, 4, 49, 0, 0)   # a QC2 9 V row, skip, why 49
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("skip", "light run: not asked"))

    def test_reason_50_port_cuts_decodes(self):
        # a legacy port that cuts its own 5 V rail with no load (usb-a-no-load-auto-off): the step lost VBUS twice, a skip
        self.assertEqual(kr.TEST_REASONS[50], "port cuts without load")
        row = struct.pack("<BBBHHHBBBI", 5, 0, 0, 5000, 0, 1970, 4, 50, 0, 0)   # a QC2 5 V row, skip, why 50
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("skip", "port cuts without load"))
        past = struct.pack("<BBBHHHBBBI", 5, 0, 0, 5000, 0, 0, 4, 63, 0, 0)    # one past the last reason
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test(page(HEADER2, 0, [past]))

    def test_reason_51_folded_decodes_as_a_pass(self):
        # a sweep or fixed row that passed on the folded side of a fold: a pass with the reason, shown as a caution
        self.assertEqual(kr.TEST_REASONS[51], "output folds back")
        row = struct.pack("<BBBHHHBBBI", 5, 0, 0, 20000, 0, 19428, 2, 51, 0, 0)   # a pass, why 51
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("pass", "output folds back"))
        self.assertEqual(kr.TEST_REASONS[57], "output dips")   # Reason::Dips decodes the same way
        row = struct.pack("<BBBHHHBBBI", 5, 0, 0, 20000, 0, 19428, 2, 57, 0, 0)
        step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
        self.assertEqual((step["result"], step["reason"]), ("pass", "output dips"))
        self.assertEqual(kr.TEST_REASONS[58], "VBUS lost, no handshake")   # Reason::CutNoReply: a cut row whose retry got no reply

    def test_reason_52_xiaomi_chain_and_the_mi_flag_decode(self):
        # the Xiaomi unit: its chain row (no level; the detail byte is how the 0x2717 chain ended) and a mode the chain unlocked,
        # both with flags bit 6; the labels are the firmware's ("Xiaomi", "Mi 55W": a mode by its watts)
        self.assertEqual(kr.TEST_REASONS[52], "Xiaomi chain")
        chain = struct.pack("<BBBHHHBBBI", 1, 0, 0x40, 0, 0, 0, 2, 52, 20, 0)   # pd3x-fixed, pass, why 52, chain verified
        pps = kr.TEST_ALGORITHMS.index("pps")
        mode = struct.pack("<BBBHHHBBBI", pps, 6, 0x40, 11000, 5000, 11020, 2, 0, 0, 0xC0DC3264)
        plain = struct.pack("<BBBHHHBBBI", pps, 6, 0, 11000, 5000, 11020, 2, 0, 0, 0xC0DC3264)   # the full-current row
        steps = kr.decode_charger_test(page(HEADER2, 0, [chain]))["steps"]
        steps += kr.decode_charger_test(page(HEADER2, 1, [mode]))["steps"]
        steps += kr.decode_charger_test(page(HEADER2, 2, [plain]))["steps"]
        self.assertEqual((steps[0]["reason"], steps[0]["detail_reason"], steps[0]["mi"]), ("Xiaomi chain", "done, verified", True))
        self.assertEqual([step_label.label(s) for s in steps], ["Xiaomi", "Mi 55W", "PPS 11V 5A"])
        # an over-5 A cable: the plain full-current row asks 6 A; once a row of the run carries the flag, the flag decides
        over = struct.pack("<BBBHHHBBBI", pps, 6, 0, 11000, 6000, 11020, 2, 0, 0, 0xC0DC3278)
        lone = kr.decode_charger_test(page(HEADER2, 0, [over]))["steps"]
        self.assertEqual(step_label.label(lone[0]), "Mi 66W")             # alone (an older firmware): the > 5 A inference
        joined = kr.mark_mi_flags(steps[:1] + lone)
        self.assertEqual([step_label.label(s) for s in joined], ["Xiaomi", "PPS 11V 6A"])
        self.assertEqual(step_label.mi_chain_text(1), "no 0x2717 SVID")
        self.assertEqual(step_label.mi_chain_text(4 + 4), "failed at step 5")
        self.assertEqual(step_label.mi_chain_text(0), "no PD")   # the chain never ran (legacy-only port)

    def test_reason_53_transition_check_decodes_its_flag_bits(self):
        # a passing PPS level whose capture broke a limit: the detail byte is the progcheck flag bits (overshoot 1, slow rise 2,
        # transient 4, level off 8), never a sink code
        self.assertEqual(kr.TEST_REASONS[53], "transition check")
        pps = kr.TEST_ALGORITHMS.index("pps")
        for detail, words, first in ((1, "overshoot", "overshoot"), (2 | 8, "slow rise, level off", "slow rise"), (15, "overshoot, slow rise, transient, level off", "overshoot")):
            row = struct.pack("<BBBHHHBBBI", pps, 6, 0, 11000, 3000, 11040, 2, 53, detail, 0xC0DC3264)
            step = kr.decode_charger_test(page(HEADER2, 0, [row]))["steps"][0]
            self.assertEqual((step["result"], step["reason"], step["detail_reason"]), ("pass", "transition check", words))
            self.assertEqual(step["explanation"], first)
        self.assertEqual(step_label.prog_check_text(0), "")

    def test_schema2_epr_avs_is_a_programmable_test(self):
        meta = bytearray(HEADER2)
        struct.pack_into("<I", meta, 15, 1 << 19)
        pdo = 0xD0000000 | (280 << 17) | (150 << 8) | 100
        row = struct.pack("<BBBHHHBBBI", 19, 8, 2, 28000, 1000, 28000, 2, 0, 0, pdo)
        step = kr.decode_charger_test(page(meta, 0, [row]))["steps"][0]
        self.assertEqual((step["algorithm"], step["group"], step["protocol"], step["result"]),
                         ("epr-avs", "pd", "epr-avs", "pass"))
        self.assertEqual(step["explanation"], "none")

    def test_schema2_every_epr_skip_names_its_reason(self):
        # (algorithm, pos, reason id, detail) -> wording; mirrors ct::explanation() in src/chargertest/charger_test.cpp
        cases = [
            (2, 8, 22, 0, "EPR: cable not 50V 5A"),
            (2, 9, 3, 144, "EPR: above K2's 36V monitor"),
            (2, 9, 3, 145, "EPR: above K2's 48V monitor"),
            (19, 10, 3, 144, "EPR: above K2's 36V monitor"),
            (2, 0, 27, 139, "no EPR bit in RDO"),
            (2, 0, 27, 137, "cable not EPR capable"),
            (19, 0, 27, 0, "EPR: entry refused"),
            (2, 0, 28, 0, "EPR: no PD contract"),
            (2, 0, 2, 0, "EPR: not offered"),
        ]
        meta = bytearray(HEADER2)
        struct.pack_into("<I", meta, 15, (1 << 2) | (1 << 19))
        for code, pos, why, detail, text in cases:
            row = struct.pack("<BBBHHHBBBI", code, pos, 0, 36000, 0, 0, 4, why, detail, 0)
            step = kr.decode_charger_test(page(meta, 0, [row]))["steps"][0]
            self.assertEqual(step["explanation"], text, (code, pos, why, detail))
            if detail >= 136:   # never mislabelled as a pd::Err or a sink result
                self.assertEqual(step["detail_reason"], text)

    def test_schema2_shape_and_origin_races_leave_output_untouched(self):
        row = bytes([6]) + ROW0[1:]
        good = page(HEADER2, 0, [row])
        for offset, value in ((0, 3), (11, 113), (39, 12), (18, 0xC0), (22, 0x30),
                              (42, 20), (43, 12), (44, 0x80), (51, 5), (52, len(kr.TEST_REASONS))):   # (22, 0x30) = draft bits 28..29 = level 3: no such level
            bad = bytearray(good); bad[offset] = value
            with self.subTest(offset=offset), self.assertRaises(kr.FrameError):
                kr.decode_charger_test(bad)
        for offset in (15, 19, 23, 24, 25, 26, 28, 30, 32, 33, 37, 39):
            changed = bytearray(good); changed[offset] ^= 1
            with self.subTest(offset=offset), patch.object(Path, "write_text") as write:
                with self.assertRaises(kr.FrameError):
                    kr.cmd_charger_test(Link([HEADER2, changed] * kr.RESULTS_ATTEMPTS), self.args("results", "--out", "host-build/evidence.json"),
                                        sleep=lambda s: None)
                write.assert_not_called()
        for bad in (HEADER2[:41], HEADER2 + b"\0", good + ROW0, good[:-1]):
            with self.assertRaises(kr.FrameError):
                kr.decode_charger_test(bad)

    def test_schema2_empty_and_bounded_maximum(self):
        empty = bytearray(HEADER2); empty[1:23] = bytes(22)
        r = kr.cmd_charger_test(Link([empty, empty]), self.args("results"))
        self.assertEqual(r["selection"]["run"], []); self.assertEqual(r["steps"], [])
        meta = bytearray(HEADER2); meta[11] = meta[12] = 112
        row = bytes([6]) + ROW0[1:]
        link = Link([meta, *[page(meta, i, [row]) for i in range(112)], meta])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual([s["index"] for s in r["steps"]], list(range(112)))
        self.assertEqual(len(link.sent), 114)

    def test_legacy_fallback_only_on_rejected_version(self):
        for status in (kr.STATUS_BAD_LENGTH, kr.STATUS_BAD_ARG):
            link = Link([kr.RemoteError(status, kr.CMD_CHARGER_TEST), HEADER, NOW_ROW])
            r = kr.cmd_charger_test(link, self.args("status"))
            self.assertEqual(r["schema"], 1); self.assertIsNone(r["evidence"])
            self.assertEqual(link.sent, [(0x0B, b"\x02"), (0x0B, b""), (0x0B, b"\x0a")])
        for error in (kr.RemoteError(kr.STATUS_BUSY, kr.CMD_CHARGER_TEST), kr.RemoteTimeout(), b"bad"):
            link = Link([error])
            with self.assertRaises((kr.RemoteError, kr.RemoteTimeout, kr.FrameError)):
                kr.cmd_charger_test(link, self.args("status"))
            self.assertEqual(len(link.sent), 1)


class ChargerUnits(unittest.TestCase):
    """The unit list of the next run: names -> charger_test::Unit values, one CMD 0x0C frame [n, unit...]."""

    def test_names_follow_the_firmware_enum(self):
        import re
        hdr = cxx_names.read(Path(__file__).resolve().parent.parent / "include" / "k2" / "chargertest" / "charger_test.hpp")
        body = re.search(r"enum class Unit : uint8_t \{(.*?)\}", hdr, re.S).group(1)
        names = [n.strip() for n in body.split(",") if n.strip() and n.strip() != "Count"]
        self.assertEqual(len(names), len(kr.TEST_UNITS))
        self.assertEqual(names[0], "Pd")
        self.assertEqual(names[-1], "PdLow")

    def test_parse(self):
        self.assertEqual(kr.parse_units("qc2,qc3"), [1, 2])
        self.assertEqual(kr.parse_units(" Qc3+ , pd , pd-low "), [3, 0, 12])
        self.assertEqual(kr.parse_units(""), [])
        self.assertEqual(kr.parse_units("default"), [])
        with self.assertRaises(kr.FrameError):
            kr.parse_units("qc2,nope")
        with self.assertRaises(kr.FrameError):
            kr.parse_units("qc2,qc3,qc2")

    def test_wire_frame(self):
        class UnitLink:
            def __init__(self):
                self.sent = []

            def call(self, cmd, payload=b""):
                self.sent.append((cmd, payload))
                return kr.Response(cmd, 1, 0, payload[:1])
        link = UnitLink()
        r = kr.charger_units(link, kr.parse_units("qc2,qc3"))
        self.assertEqual(link.sent, [(0x0C, bytes([2, 1, 2]))])
        self.assertEqual(r, {"units": ["qc2", "qc3"], "count": 2})
        link.sent.clear()
        self.assertEqual(kr.charger_units(link, [])["units"], ["default"])
        self.assertEqual(link.sent, [(0x0C, bytes([0]))])


class ChargerCable(unittest.TestCase):
    """CMD 0x0D: set or read the cable identity of the START dialog; the 30-byte reply names the identity of the run."""

    @staticmethod
    def reply(choice, seq, run, run_seq, name):
        return (bytes([choice]) + seq.to_bytes(2, "little") + bytes([run]) + run_seq.to_bytes(2, "little")
                + name.encode().ljust(24, b"\0"))

    class CableLink:
        def __init__(self, payload):
            self.sent, self.payload = [], payload

        def call(self, cmd, payload=b""):
            self.sent.append((cmd, payload))
            return kr.Response(cmd, 1, 0, self.payload)

    def test_set_sends_kind_and_id_and_decodes_the_reply(self):
        link = self.CableLink(self.reply(1, 0, 1, 0, "EPR 50V 5A"))
        r = kr.charger_cable(link, kr.parse_cable("builtin"))
        self.assertEqual(link.sent, [(0x0D, bytes([1, 1, 0]))])      # kind Builtin, seq = the built-in id (1 = EPR 50V 5A)
        self.assertEqual(r, {"choice": "builtin", "choice_seq": 0, "run": "builtin", "run_seq": 0, "run_name": "EPR 50V 5A"})
        link = self.CableLink(self.reply(1, 4, 1, 4, "OnePlus 100W"))
        r = kr.charger_cable(link, kr.parse_cable("builtin:oneplus-mag"))     # the retired spelling is sent as id 4
        self.assertEqual(link.sent, [(0x0D, bytes([1, 4, 0]))])
        self.assertEqual((r["choice"], r["choice_seq"], r["run_seq"], r["run_name"]), ("builtin", 4, 4, "OnePlus 100W"))

    def test_read_sends_no_payload_and_names_a_saved_clone(self):
        link = self.CableLink(self.reply(2, 3, 2, 3, "My clone"))
        r = kr.charger_cable(link)
        self.assertEqual(link.sent, [(0x0D, b"")])
        self.assertEqual((r["run"], r["run_seq"], r["run_name"]), ("saved", 3, "My clone"))
        self.assertEqual(kr.charger_cable(self.CableLink(self.reply(0, 0, 0, 0, "")))["run"], "off")

    def test_short_or_bad_reply_is_a_frame_error(self):
        with self.assertRaises(kr.FrameError):
            kr.charger_cable(self.CableLink(b"\0" * 29))
        with self.assertRaises(kr.FrameError):
            kr.charger_cable(self.CableLink(self.reply(3, 0, 0, 0, "")))

    def test_stage_names_include_the_dialog(self):
        self.assertEqual(kr.TEST_STAGES[10:], ["changes", "ask", "refuse", "waiting", "custom", "listwarn"])


class ChargerHunt(unittest.TestCase):
    """CMD 0x0E: the evidence of a refused 6 A hunt row (charger_test::HuntEvidence, field for field)."""

    @staticmethod
    def slot(step=3, cause=9, answer=2, last_step=10, caps=7, pos=6, ptype=4, flags=0x7F, apdo_ma=5000,
             req_mv=20000, req_ma=6000, cable_ma=5000, authed_ms=420, answer_ms=33, apdo=0xC0DC3240, rdo=0x1234ABCD):
        return struct.pack("<7B7H2I", step, cause, answer, last_step, caps, pos, ptype, flags, apdo_ma, req_mv, req_ma,
                           cable_ma, authed_ms, answer_ms, apdo, rdo)

    @staticmethod
    def reply(run_id, count, slot=b""):
        return struct.pack("<IB", run_id, count) + slot

    class HuntLink:
        def __init__(self, payloads):
            self.payloads, self.sent = list(payloads), []

        def call(self, cmd, payload=b""):
            self.sent.append((cmd, payload))
            p = self.payloads.pop(0)
            if isinstance(p, Exception):
                raise p
            return kr.Response(cmd, len(self.sent), 0, p)

    def test_exact_request_and_decode(self):
        link = self.HuntLink([self.reply(0x01020304, 2, self.slot())])
        e = kr.charger_hunt(link, 0)
        self.assertEqual(link.sent, [(0x0E, b"\x00")])
        self.assertEqual(e["run_id"], 0x01020304)
        self.assertEqual(e["count"], 2)
        self.assertEqual((e["step"], e["cause"], e["answer"], e["last_step"], e["caps"], e["pos"], e["type"]),
                         (3, "refused-offer", "reject", 10, 7, 6, "pps"))
        self.assertEqual((e["flags"], e["apdo_ma"], e["req_mv"], e["req_ma"], e["cable_ma"], e["authed_ms"], e["answer_ms"]),
                         (0x7F, 5000, 20000, 6000, 5000, 420, 33))
        self.assertEqual((e["apdo"], e["rdo"]), (0xC0DC3240, 0x1234ABCD))
        self.assertEqual(e["explanation"], "refused an offered 6 A")
        self.assertEqual(e["flag_names"], ["svid", "opener", "authed", "reannounced", "in-chain", "held", "sent"])

    def test_hard_reset_flag_decodes(self):
        # HfHardReset (1024): a hunt row answered by a source Hard Reset (Xiaomi 20K, hardware 2026-11-07); bit 11 is still unknown
        e = kr.charger_hunt(self.HuntLink([self.reply(1, 1, self.slot(flags=0x401))]), 0)
        self.assertEqual(e["flag_names"], ["svid", "hard-reset"])
        with self.assertRaises(kr.FrameError):
            kr.charger_hunt(self.HuntLink([self.reply(1, 1, self.slot(flags=0x800))]), 0)

    def test_flag_names_follow_the_firmware_enum(self):
        import re
        hpp = cxx_names.read(Path(__file__).resolve().parents[1] / "include/k2/chargertest/charger_test.hpp")
        bits = [int(v) for v in re.findall(r"\bHf[A-Za-z]+ = (\d+)", hpp)]
        self.assertEqual(bits, [1 << i for i in range(len(bits))])
        self.assertEqual(len(kr.HUNT_FLAGS), len(bits))

    def test_slot_past_the_count_is_header_only(self):
        e = kr.charger_hunt(self.HuntLink([self.reply(7, 1)]), 1)
        self.assertEqual((e["run_id"], e["count"], e["slot"]), (7, 1, None))

    def test_bad_replies_are_frame_errors(self):
        for bad in (b"", self.reply(1, 1, self.slot())[:-1], self.reply(1, 1, self.slot()) + b"\0",
                    self.reply(1, 1, self.slot(cause=11)), self.reply(1, 1, self.slot(answer=4)),
                    self.reply(1, 1, self.slot(ptype=6)), self.reply(1, 5), self.reply(1, 0, self.slot())):
            with self.subTest(bad=bad), self.assertRaises(kr.FrameError):
                kr.charger_hunt(self.HuntLink([bad]), 0)

    def test_cause_names_follow_the_firmware_enum(self):
        import re
        hdr = cxx_names.read(Path(__file__).resolve().parent.parent / "include" / "k2" / "chargertest" / "charger_test.hpp")
        body = re.search(r"enum class HuntCause : uint8_t \{(.*?)\n\};", hdr, re.S).group(1)
        enum = [re.match(r"\s*(\w+)", ln).group(1) for ln in body.splitlines() if re.match(r"\s*[A-Z]\w+,", ln)]
        self.assertEqual(len(enum), len(kr.HUNT_CAUSES))
        src = re.sub(r'K2_P\(\s*("(?:[^"\\]|\\.)*")\s*\)', r"\1", cxx_names.read(Path(__file__).resolve().parent.parent / "src" / "chargertest" / "charger_test.cpp"))   # K2_P-packed names
        for c, word in zip(enum, kr.HUNT_CAUSES):
            self.assertIn(f"case HuntCause::{c}: return \"{word}\";", src)

    def test_evidence_is_attached_to_the_matching_hunt_row_only(self):
        rows = [dict(r, index=i) for i, r in enumerate(EXPECTED_ROWS)]
        rows[2] = dict(rows[2], protocol="pps", request_ma=6000, result="fail")
        link = self.HuntLink([self.reply(0x01020304, 1, self.slot(step=2))])
        kr.attach_hunt_evidence(link, 0x01020304, rows)
        self.assertEqual(link.sent, [(0x0E, b"\x00")])
        self.assertNotIn("hunt", rows[0])
        self.assertEqual(rows[2]["hunt"]["cause"], "refused-offer")
        self.assertNotIn("run_id", rows[2]["hunt"])

    def test_a_failed_full_current_pps_row_is_not_a_hunt(self):
        # The wire has no hunt flag: the host separates the 6 A probe from the full-current PPS row (5 A at most) by the request.
        row = dict(EXPECTED_ROWS[2], index=2, protocol="pps", request_ma=5000, result="fail")
        link = self.HuntLink([])
        rows = [row]
        kr.attach_hunt_evidence(link, 1, rows)
        self.assertEqual(link.sent, [])      # no evidence call: nothing to classify
        self.assertNotIn("hunt", rows[0])

    def test_the_hunt_threshold_follows_the_firmware_plan(self):
        # Drift guard for tools/step_label.py: the wire flags a Xiaomi row (flags bit 6, the "mi" key); a row without the flag (an
        # older firmware) is a hunt row when it asks more than the cable ceiling, the most a plan row can ask.
        import re
        root = Path(__file__).resolve().parent.parent
        src = re.sub(r'K2_P\(\s*("(?:[^"\\]|\\.)*")\s*\)', r"\1", cxx_names.read(root / "src" / "chargertest" / "charger_test.cpp"))   # K2_P-packed names
        hdr = cxx_names.read(root / "include" / "k2" / "chargertest" / "charger_test.hpp")
        self.assertIn("(step.hunt ? 0x40 : 0)", cxx_names.read(root / "src" / "core" / "remote_proto.cpp"))
        self.assertTrue(step_label.is_hunt({"protocol": "pps", "request_ma": 6000}))                 # older firmware: inferred
        self.assertFalse(step_label.is_hunt({"protocol": "pps", "request_ma": 5000}))
        self.assertTrue(step_label.is_hunt({"protocol": "pps", "request_ma": 5000, "mi": True}))     # the flag decides
        cable = re.search(r"uint16_t cable_ma\((?:const Input& |Input )in\) \{.*?: std::min<unsigned>\(in\.cable_ma, in\.cable_observed \? (\d+) : (\d+)\)", src)
        self.assertEqual(int(cable.group(1)), step_label.HUNT_MA)   # the most a plan row can ask: the 5 A cable
        self.assertEqual(int(re.search(r"kFallbackRowMa = (\d+);", hdr).group(1)), step_label.FALLBACK_MA)

    def test_a_not_unlocked_skip_is_a_refusal_too(self):
        rows = [dict(EXPECTED_ROWS[2], index=2, protocol="pps", request_ma=6000, result="skip", reason="not unlocked")]
        link = self.HuntLink([self.reply(5, 1, self.slot(step=2, cause=1, flags=0))])
        kr.attach_hunt_evidence(link, 5, rows)
        self.assertEqual(rows[0]["hunt"]["cause"], "no-chain")

    def test_no_hunt_fail_row_means_no_call(self):
        link = self.HuntLink([])
        kr.attach_hunt_evidence(link, 1, [dict(EXPECTED_ROWS[2], protocol="pps", request_ma=6000, result="pass")])
        kr.attach_hunt_evidence(link, 1, [dict(EXPECTED_ROWS[2], protocol="afc", request_ma=0)])
        self.assertEqual(link.sent, [])

    def test_older_firmware_or_other_run_attaches_nothing(self):
        row = dict(EXPECTED_ROWS[2], protocol="pps", request_ma=6000, result="fail")
        for p in (kr.RemoteError(kr.STATUS_UNKNOWN_CMD, 0x0E), self.reply(99, 1, self.slot(step=2))):
            rows = [dict(row, index=2)]
            kr.attach_hunt_evidence(self.HuntLink([p]), 1, rows)
            self.assertNotIn("hunt", rows[0])

    def test_a_vooc_family_export_carries_the_svooc_readout(self):
        meta = bytearray(HEADER2); meta[11] = 1; meta[12] = 0
        meta = bytes(meta)
        vooc = kr.TEST_ALGORITHMS.index("svooc")
        row = struct.pack("<BBBHHHBBBI", vooc, 0, 0, 5000, 0, 5000, 2, 0, 0, 0)
        # [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2), ident]: a Medium run, no stage, ident 0xAC
        sv = bytes([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xAC])
        link = self.HuntLink([meta, page(meta, 0, [row]), meta, sv])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual(r["steps"][0]["group"], "svooc")
        self.assertEqual([c for c, _ in link.sent], [0x0B, 0x0B, 0x0B, 0x59])
        self.assertEqual((r["svooc"]["ident"], r["svooc"]["end"]), (0xAC, "not run"))
        self.assertIn("VOOC family ident 0xAC", kr._render("charger-test", dict(r, _summary=True)))
        # firmware without the command: the export stands without it
        link = self.HuntLink([meta, page(meta, 0, [row]), meta, kr.RemoteError(kr.STATUS_UNKNOWN_CMD, 0x59)])
        self.assertNotIn("svooc", kr.cmd_charger_test(link, self.args("results")))

    def test_results_export_and_summary_carry_the_cause(self):
        meta = bytearray(HEADER2); meta[11] = 1; meta[12] = 0
        meta = bytes(meta)
        # code 4 = the PPS row, pos 6, 20 V, 6 A asked, failed with "request failed" (a Mi 6 A probe)
        row = struct.pack("<BBBHHHBBBI", 4, 6, 0, 20000, 6000, 0, 3, 11, 7, 0xC0DC3240)
        link = self.HuntLink([meta, page(meta, 0, [row]), meta, self.reply(0x01020304, 1, self.slot(step=0))])
        # Calls: status probe, the page, the end-of-export check, then the hunt slot (read after the export is stable).
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual(r["steps"][0]["hunt"]["cause"], "refused-offer")
        self.assertEqual([c for c, _ in link.sent], [0x0B, 0x0B, 0x0B, 0x0E])
        self.assertIn("refused-offer", kr._render("charger-test", r))

    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])


# 0x0B req [3] (ChargerTestView): the fixed 30 bytes from remote_proto.cpp encode_charger_test_view, then the footer's words.
VIEW = bytes([4, 2, 1,               # stage review, cursor 2, rows 1
              0x03, 0x30,            # flags: on_screen, confirming, armed_is_pick, rmdo_valid
              0xDC, 0x05,            # confirm_left_ms 1500
              0, 0, 0, 0, 0, 0,      # wait elapsed / total, run_elapsed_s
              0, 0,                  # card_no
              0, 0, 0,               # delta_n, delta_runs
              9, 2, 0, 0, 0,         # preview runnable 9, skipped 2, refusal none, refusal_mv 0
              7, 0, 3, 0,            # pps 7 points, avs 3 points
              3, 0x84, 0x32]) + b"Press again to start"


class ChargerTestViewTest(unittest.TestCase):
    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])

    def test_decode_review_with_the_confirmation_open(self):
        v = kr.decode_charger_test_view(VIEW)
        self.assertEqual((v["stage"], v["cursor"], v["rows"], v["on_screen"]), ("review", 2, 1, True))
        self.assertTrue(v["confirming"])
        self.assertEqual(v["confirm_left_ms"], 1500)
        self.assertEqual(v["message"], "Press again to start")
        self.assertEqual(v["preview"], {"runnable": 9, "skipped": 2, "refusal": "none", "refusal_mv": 0})
        self.assertEqual(v["sweep_points"], {"pps": 7, "avs": 3})
        self.assertEqual(v["guard"], {"topology": "direct", "run_guard": 0x84})
        self.assertEqual(v["wait"], {"elapsed_ms": 0, "total_ms": 0, "retry": False, "paused": False})
        self.assertTrue(v["armed_is_pick"])
        self.assertFalse(v["cable_armed"])
        self.assertFalse(v["legacy_units"])   # the Huawei/Samsung switch: off (hidden) is the fresh K2's default
        self.assertTrue(kr.decode_charger_test_view(VIEW[:4] + b"\x80" + VIEW[5:])["legacy_units"])   # flags bit 15: shown
        self.assertEqual(v["rmdo"], "3.2")
        self.assertEqual(v["resume"], {"pending": False, "auto": False, "gate_ready": False, "held": False,
                                       "behind_cable": False, "rd": False})
        self.assertEqual((v["card_no"], v["delta_n"], v["delta_runs"], v["run_elapsed_s"]), (0, 0, 0, 0))
        self.assertFalse(v["confirm_reattach"])
        self.assertFalse(v["self_supplied"])

    def test_decode_the_wait_and_a_refusal(self):
        b = bytearray(VIEW[:30])
        b[0] = 13   # waiting
        struct.pack_into("<H", b, 3, 0x0001 | 0x0400 | 0x0800 | 0x0008)   # on_screen, paused, retry, self_supplied
        struct.pack_into("<HH", b, 7, 4200, 15000)
        b[20] = 8   # refusal: load attached
        struct.pack_into("<H", b, 21, 8470)
        v = kr.decode_charger_test_view(bytes(b))
        self.assertEqual(v["stage"], "waiting")
        self.assertEqual(v["wait"], {"elapsed_ms": 4200, "total_ms": 15000, "retry": True, "paused": True})
        self.assertEqual(v["preview"]["refusal"], "load attached")
        self.assertEqual(v["preview"]["refusal_mv"], 8470)
        self.assertTrue(v["self_supplied"])
        self.assertEqual(v["message"], "")   # the empty footer: nothing painted, or nothing said

    def test_no_page_means_no_rows_and_no_words(self):
        b = bytearray(VIEW[:30]); b[2] = 0; struct.pack_into("<H", b, 3, 0)
        v = kr.decode_charger_test_view(bytes(b))
        self.assertFalse(v["on_screen"])
        self.assertEqual((v["rows"], v["message"]), (0, ""))

    def test_bad_shapes_are_frame_errors(self):
        for bad in (VIEW[:29], VIEW + bytes(8)):   # a 27-character message is the most the footer can hold
            with self.assertRaises(kr.FrameError):
                kr.decode_charger_test_view(bad)
        b = bytearray(VIEW); b[0] = 99   # a stage this tool does not know
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test_view(bytes(b))
        b = bytearray(VIEW); b[-1] = 0xFF   # not text
        with self.assertRaises(kr.FrameError):
            kr.decode_charger_test_view(bytes(b))

    def test_command_sends_the_view_request_and_nothing_else(self):
        link = Link([VIEW, NOW_ROW])
        r = kr.cmd_charger_test(link, self.args("view"))
        self.assertEqual(link.sent, [(0x0B, b"\x03"), (0x0B, b"\x0a")])
        self.assertEqual(r["stage"], "review")
        self.assertIn("Press again to start", kr._render("charger-test", r))
        self.assertIn("review", kr._render("charger-test", r))

    def test_a_view_without_a_refusal_says_none(self):
        # past Review the firmware sends refusal 0 (none): the text must not read "START refused: none"
        b = bytearray(VIEW); b[20] = 0; b[21] = b[22] = 0
        self.assertNotIn("START refused", kr._render("charger-test", kr.decode_charger_test_view(bytes(b))))
        b[20] = kr.TEST_REASONS.index("confirm no load")
        self.assertIn("START refused: confirm no load", kr._render("charger-test", kr.decode_charger_test_view(bytes(b))))

    def test_old_firmware_says_so(self):
        # firmware without the view form answers BadArg: the host reports it instead of a bare status
        for status in (kr.STATUS_BAD_ARG, kr.STATUS_BAD_LENGTH):
            link = Link([kr.RemoteError(status, 0x0B)])
            with self.assertRaises(kr.FrameError) as cm:
                kr.cmd_charger_test(link, self.args("view"))
            self.assertIn("older than", str(cm.exception))
        link = Link([kr.RemoteError(kr.STATUS_BUSY, 0x0B)])
        with self.assertRaises(kr.RemoteError):
            kr.cmd_charger_test(link, self.args("view"))


class ChargerTestNowTest(unittest.TestCase):
    """0x0B req [10]: the name the Running screen shows in an interlude, which `current` (the next unit's row) does not give."""
    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])

    def test_decode_the_spec_stage_point_and_words(self):
        self.assertEqual(kr.decode_charger_test_now(NOW_SPEC),
                         {"interlude": "spec", "name": "PPS 8.02V", "spec_point": {"what": "pps", "pos": 2, "mv": 8020}, "sweep": None})
        self.assertEqual(kr.decode_charger_test_now(bytes([3, 4, 0, 0, 0]) + b"Hard Reset")["spec_point"],
                         {"what": "hard-reset", "pos": 0, "mv": 0})
        self.assertEqual(kr.decode_charger_test_now(NOW_CEILING),
                         {"interlude": "ceiling", "name": "SVOOC ceiling", "spec_point": None, "sweep": None})
        self.assertEqual(kr.decode_charger_test_now(bytes([1, 0, 0, 0, 0]) + b"Charger ID")["interlude"], "probe")

    def test_a_sweep_row_carries_its_percent_and_setpoint(self):
        # the vectors of test_remote_proto.cpp: 53 % at 7400 mV, 0 % at the low end (mv > 0), and an old firmware's zeros
        self.assertEqual(kr.decode_charger_test_now(NOW_SWEEP),
                         {"interlude": "row", "name": None, "spec_point": None, "sweep": {"pct": 53, "set_mv": 7400}})
        self.assertEqual(kr.decode_charger_test_now(bytes([0, 0, 0, 0xE4, 0x0C]))["sweep"], {"pct": 0, "set_mv": 3300})
        self.assertIsNone(kr.decode_charger_test_now(NOW_ROW)["sweep"])
        s = kr.cmd_charger_test(Link([HEADER, NOW_SWEEP]), self.args("status"))
        self.assertEqual(s["now"]["sweep"], {"pct": 53, "set_mv": 7400})
        self.assertIn("(Sweep 53%, req 7.40 V)", kr._render("charger-test", s))
        v = kr.cmd_charger_test(Link([VIEW, NOW_SWEEP]), self.args("view"))
        self.assertIn("now: Sweep 53%, req 7.40 V", kr._render("charger-test", v))
        self.assertNotIn("Sweep", kr._render("charger-test", kr.cmd_charger_test(Link([HEADER, NOW_ROW]), self.args("status"))))

    def test_bad_shapes_are_frame_errors(self):
        for bad in (NOW_ROW[:4], NOW_CEILING + b"x", bytes([4, 0, 0, 0, 0]), bytes([3, 5, 0, 0, 0]), NOW_CEILING[:-1] + b"\xff"):
            with self.assertRaises(kr.FrameError):
                kr.decode_charger_test_now(bad)

    def test_status_and_view_carry_the_screens_words(self):
        link = Link([HEADER, NOW_SPEC])
        s = kr.cmd_charger_test(link, self.args("status"))
        self.assertEqual(s["current"], 1)   # the index is unchanged: the new key is the screen's own point
        self.assertEqual(s["now"]["spec_point"], {"what": "pps", "pos": 2, "mv": 8020})
        self.assertIn("spec stage: PPS 8.02V", kr._render("charger-test", s))
        link = Link([VIEW, NOW_CEILING])
        v = kr.cmd_charger_test(link, self.args("view"))
        self.assertEqual(v["now"]["name"], "SVOOC ceiling")
        self.assertIn("now: ceiling stage, SVOOC ceiling", kr._render("charger-test", v))

    def test_old_firmware_keeps_the_index_and_no_now(self):
        for status in (kr.STATUS_BAD_ARG, kr.STATUS_BAD_LENGTH):
            s = kr.cmd_charger_test(Link([HEADER, kr.RemoteError(status, 0x0B)]), self.args("status"))
            self.assertNotIn("now", s)
            self.assertEqual(s["current"], 1)
            v = kr.cmd_charger_test(Link([VIEW, kr.RemoteError(status, 0x0B)]), self.args("view"))
            self.assertNotIn("now", v)
        with self.assertRaises(kr.RemoteError):   # any other refusal is real
            kr.cmd_charger_test(Link([HEADER, kr.RemoteError(kr.STATUS_BUSY, 0x0B)]), self.args("status"))


def meta2(run_id):
    """A schema-2 metadata reply (HEADER2) for another run id."""
    return HEADER2[:1] + struct.pack("<I", run_id) + HEADER2[5:]


def view(stage, confirming=False, message=b""):
    b = bytearray(VIEW[:30])
    b[0] = kr.TEST_STAGES.index(stage)
    struct.pack_into("<H", b, 3, 0x0001 | (0x0002 if confirming else 0))
    return bytes(b) + message


class ScriptLink:
    """Answers each command from its own queue; records every request."""
    def __init__(self, **queues):
        self.queues = {k: list(v) for k, v in queues.items()}
        self.sent = []

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, bytes(payload)))
        key = {0x0C: "units", 0x0D: "cable"}.get(cmd)
        if key is None:
            key = {b"\x02": "status", b"\x03": "view"}.get(bytes(payload), "op")
        p = self.queues[key].pop(0)
        if isinstance(p, Exception):
            raise p
        return kr.Response(cmd, len(self.sent), 0, p)


class ChargerTestStartTest(unittest.TestCase):
    """charger-test start / cancel: 0x0B req [4, flags] / [5] (remote_proto.hpp), the vectors of test_remote_proto.cpp."""
    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])

    def run_start(self, link, *args):
        return kr.cmd_charger_test(link, self.args("start", *args), sleep=lambda s: None)

    def test_wire_vectors(self):
        link = ScriptLink(op=[bytes([0, 0, 0, 0]), bytes([1, 8, 0x16, 0x21]), bytes([2])])
        self.assertEqual(kr.charger_test_start(link), {"accepted": True, "refusal": None, "refusal_mv": 0})
        self.assertEqual(kr.charger_test_start(link, all_tests=False),
                         {"accepted": False, "refusal": "load attached", "refusal_mv": 8470})
        self.assertEqual(kr.charger_test_cancel(link), {"stopped": "wait"})
        self.assertEqual([p for _, p in link.sent], [bytes([4, 3]), bytes([4, 1]), bytes([5])])
        for bad in (bytes([0, 0, 0]), bytes([2, 0, 0, 0]), bytes([1, 200, 0, 0])):
            with self.assertRaises(kr.FrameError):
                kr.charger_test_start(ScriptLink(op=[bad]))
        with self.assertRaises(kr.FrameError):
            kr.charger_test_cancel(ScriptLink(op=[bytes([9])]))

    def test_start_follows_the_device_until_the_run_id_goes_up(self):
        link = ScriptLink(units=[bytes([1])], cable=[bytes(30)], op=[bytes(4)],
                          status=[meta2(7), meta2(7), meta2(8)], view=[view("review", confirming=True)])
        r = self.run_start(link, "--units", "pd", "--cable", "off")
        self.assertEqual(r, {"started": True, "run_id": 8, "previous_run_id": 7})
        cmds = [(c, p) for c, p in link.sent if p not in (b"\x02", b"\x03")]
        self.assertEqual(cmds, [(0x0C, bytes([1, 0])), (0x0D, bytes([0, 0, 0])), (0x0B, bytes([4, 3]))])

    def test_keep_selection_leaves_the_draft(self):
        link = ScriptLink(op=[bytes(4)], status=[meta2(7), meta2(8)])
        self.run_start(link, "--keep-selection")
        self.assertIn((0x0B, bytes([4, 1])), link.sent)

    def test_list_warning_is_printed_and_a_second_start_goes_past_it(self):
        link = ScriptLink(op=[bytes(4), bytes(4)], status=[meta2(7), meta2(7), meta2(8)], view=[view("listwarn")])
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            r = self.run_start(link)
        self.assertEqual(r, {"started": True, "run_id": 8, "previous_run_id": 7})
        self.assertIn("other PDOs", err.getvalue())
        starts = [p for c, p in link.sent if c == 0x0B and p[:1] == b"\x04"]
        self.assertEqual(starts, [bytes([4, 3]), bytes([4, 3])])   # confirm + all tests both times, never the retired bit 2
        self.assertNotIn((0x0B, bytes([5])), link.sent)             # nothing is cancelled
        self.assertFalse(hasattr(kr, "CT_START_ANY_LIST"))

    def test_immediate_refusal_says_why(self):
        link = ScriptLink(op=[bytes([1, 8, 0x16, 0x21])], status=[meta2(7)])
        with self.assertRaises(kr.FcRefused) as cm:
            self.run_start(link)
        self.assertIn("load attached", str(cm.exception)); self.assertIn("8470 mV", str(cm.exception))

    def test_guard_refusal_is_cancelled_and_named(self):
        link = ScriptLink(cable=[bytes(30)], op=[bytes(4), bytes([4])], status=[meta2(7), meta2(7)], view=[view("refuse")])
        with self.assertRaises(kr.FcRefused) as cm:
            self.run_start(link, "--cable", "builtin")
        self.assertIn("directly", str(cm.exception))
        self.assertEqual(link.sent[-1], (0x0B, bytes([5])))   # the Refuse stage is closed: the K2 is back on Review

    def test_final_preflight_refusal_reads_the_reason_and_the_footer(self):
        refused = bytearray(meta2(7)); refused[10] = 3   # reason: over voltage cap
        link = ScriptLink(op=[bytes(4)], status=[meta2(7), meta2(7), meta2(7), bytes(refused)],
                          view=[view("waiting"), view("review", message=b"No charger: VBUS 0.2V")])
        with self.assertRaises(kr.FcRefused) as cm:
            self.run_start(link)
        self.assertIn("No charger: VBUS 0.2V", str(cm.exception))
        self.assertIn("over voltage cap", str(cm.exception))

    def test_busy_and_old_firmware(self):
        link = ScriptLink(op=[kr.RemoteError(kr.STATUS_BUSY, 0x0B)], status=[meta2(7)])
        with self.assertRaises(kr.FcRefused) as cm:   # not the results table's "RAM results changed" Busy
            self.run_start(link)
        self.assertIn("already", str(cm.exception))
        self.assertNotIn("RAM results", str(cm.exception))
        for status in (kr.STATUS_BAD_LENGTH, kr.STATUS_BAD_ARG):
            with self.assertRaises(kr.FrameError) as cm:
                kr.charger_test_start(ScriptLink(op=[kr.RemoteError(status, 0x0B)]))
            self.assertIn("older", str(cm.exception))

    def test_cancel_command(self):
        link = ScriptLink(op=[bytes([1])])
        self.assertEqual(kr.cmd_charger_test(link, self.args("cancel")), {"stopped": "run"})
        self.assertEqual(link.sent, [(0x0B, bytes([5]))])


    def test_cancel_and_start_replies_render_as_text(self):
        # the plain (non-JSON) output used to index run_id in the cancel reply: KeyError 'run_id'
        for stopped in kr.CT_STOPPED:
            text = kr.render("charger-test", {"stopped": stopped})
            self.assertEqual(text, "nothing to stop" if stopped == "nothing" else f"stopped the {stopped}")
        self.assertEqual(kr.render("charger-test", {"started": True, "run_id": 8, "previous_run_id": 7}),
                         "run 8 started (previous run 7)")


class LegacyTune(unittest.TestCase):
    class Lab:
        def __init__(self, knobs):
            self.knobs, self.sent = knobs, []

        def call(self, cmd, payload=b""):
            self.sent.append(payload)
            if payload[1] >= self.knobs:   # the firmware's own knob count
                raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
            return kr.Response(cmd, len(self.sent), 0, bytes([payload[1]]) + (2500 + payload[1]).to_bytes(4, "little"))

    def test_read_all_stops_at_the_firmware_last_knob(self):
        a = kr.build_parser().parse_args(["charger-legacy-tune"])
        out = kr.cmd_charger_legacy_tune(self.Lab(5), a)    # a firmware from before chain_level
        self.assertEqual(list(out), kr.LEGACY_KNOBS[:5])
        out = kr.cmd_charger_legacy_tune(self.Lab(6), a)    # a firmware from before accp_exit
        self.assertEqual(list(out), kr.LEGACY_KNOBS[:6])
        out = kr.cmd_charger_legacy_tune(self.Lab(7), a)    # a firmware from before sweep_early
        self.assertEqual(list(out), kr.LEGACY_KNOBS[:7])
        out = kr.cmd_charger_legacy_tune(self.Lab(8), a)
        self.assertEqual(list(out), kr.LEGACY_KNOBS)
        self.assertEqual(out["sweep_early"], 2507)
        self.assertEqual(out["chain_level"], 2505)
        self.assertEqual(out["accp_exit"], 2506)

    def test_named_unknown_knob_still_refused(self):
        a = kr.build_parser().parse_args(["charger-legacy-tune", "chain_level"])
        with self.assertRaises(kr.RemoteError):
            kr.cmd_charger_legacy_tune(self.Lab(5), a)


if __name__ == "__main__":
    unittest.main()
