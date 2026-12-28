# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host reader of the live debug stream (tools/k2_stream.py): every frame kind, the logdb decode by firmware hash,
loss accounting, the session folder and the view filters."""
import io
import json
import struct
import sys
import tempfile
import unittest
from unittest import mock
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import k2_stream as ks  # noqa: E402
import pd_trace as pt  # noqa: E402


def frame(kind, payload):
    body = bytes([kind, len(payload)]) + payload
    return bytes([0xA6]) + body + struct.pack("<H", pt.crc16(body))


def varint(v):
    out = bytearray()
    while v >= 0x80:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def zigzag(v):
    return varint(((v << 1) ^ (v >> 31)) & 0xFFFFFFFF)


def entry(dt, mid, *args):
    """One BinLog entry; args are ('d', n), ('u', n) or ('s', text)."""
    body = varint(dt) + varint(mid)
    for k, v in args:
        body += zigzag(v) if k == "d" else varint(v) if k == "u" else bytes([len(v)]) + v.encode()
    return bytes([len(body)]) + body


def hello(ms=1000, mask=15, hz=20, history=False, fw="e32bcda"):
    return frame(4, struct.pack("<BBHIB", 1, mask, hz, ms, 1 if history else 0) + fw.encode())


def bootf(boots, flags):
    return frame(11, struct.pack("<HI", boots, flags))


PIN, POR, SW, IWDG = 1 << 26, 1 << 27, 1 << 28, 1 << 29


def text(ms, line, tag=1):
    return frame(5, struct.pack("<IB", ms, tag) + line.encode())


def log(base, seq, *entries):
    return frame(6, struct.pack("<II", base, seq) + b"".join(entries))


def power(ms, n=1, valid=1, vbus=5000, ibus=-120, cc1=0xFFFF, cc2=1650, dp=0xFFFF, dm=0xFFFF, window=None):
    p = struct.pack("<IHBHhHHHH", ms, n, valid, vbus, ibus, cc1, cc2, dp, dm)
    if window:
        p += struct.pack("<HHHhh", *window)
    return frame(7, p)


def run(ms, code, a=0, b=0, c=0, d=0):
    return frame(8, struct.pack("<IBBHHH", ms, code, a, b, c, d))


def gap(src, count, nbytes=0):
    return frame(9, struct.pack("<BIIB", src, count, nbytes, 0))


def beat(ms, ctr=(0,) * 9, stack=4000, msp=900, page=1, flags=0, dropped=0):
    return frame(10, struct.pack("<IHHBBI", ms, stack, msp, page, flags, dropped) + struct.pack("<9I", *ctr))


def trace_rec(rtype, ts, payload=b""):
    return bytes([6 + len(payload), rtype]) + struct.pack("<I", ts) + payload


DB = {7: "vbus=%d name=%s flags=%x", 9: "ping"}


def new_session(tmp=None, db=DB, echo=None):
    return ks.Session(tmp, db_for=lambda fw: (dict(db), f"test:{fw}", None), names=ks.Names(), wall=lambda: 5000.0, echo=echo)


def rows(path, stem):
    p = Path(path) / f"{stem}.jsonl"
    return [json.loads(x) for x in p.read_text().splitlines()] if p.exists() else []


class TestKinds(unittest.TestCase):
    def test_hello_loads_logdb_by_hash_and_maps_the_clock(self):
        seen = []
        s = ks.Session(None, db_for=lambda fw: (seen.append(fw) or {1: "x"}, "git:abc", None), names=ks.Names(), wall=lambda: 5000.0)
        s.feed(hello(ms=2000, fw="abc1234-dirty"))
        self.assertEqual(seen, ["abc1234-dirty"])
        self.assertEqual(s.hello["firmware"], "abc1234-dirty")
        self.assertEqual(s.hello["power_hz"], 20)
        self.assertAlmostEqual(s.wall0, 4998.0)

    def test_hello_warning_about_the_db_source_is_kept(self):
        s = ks.Session(None, db_for=lambda fw: ({}, "working-tree", "the build was dirty"), names=ks.Names(), wall=lambda: 1.0)
        out = []
        s.echo = lambda k, line: out.append(line)
        s.feed(hello())
        self.assertIn("the build was dirty", out[0])

    def test_log_entries_decode_with_the_hash_map(self):
        s = new_session()
        s.feed(hello())
        s.feed(log(1000, 0, entry(5, 7, ("d", -3), ("s", "ab"), ("u", 255)), entry(10, 9)))
        self.assertEqual(s.counts["log"], 2)
        out = io.StringIO()
        s2 = new_session(echo=lambda k, line: out.write(line + "\n"))
        s2.feed(hello())
        s2.feed(log(1000, 0, entry(5, 7, ("d", -3), ("s", "ab"), ("u", 255)), entry(10, 9)))
        self.assertIn("vbus=-3 name=ab flags=FF", out.getvalue())
        self.assertIn("1015.000 ms  LOG   ping", out.getvalue())

    def test_unknown_log_id_reads_as_a_placeholder(self):
        out = []
        s = new_session(db={}, echo=lambda k, line: out.append(line))
        s.feed(hello())
        s.feed(log(0, 0, entry(1, 99)))
        self.assertTrue(any("msg#99" in x for x in out))

    def test_power_short_and_windowed(self):
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            s.feed(hello())
            s.feed(power(1100))
            s.feed(power(1200, n=7, vbus=9000, ibus=1500, window=(300, 8800, 9100, 1400, 1650)))
            s.close()
            p = rows(t, "power")
            self.assertEqual(p[0]["vbus_mv"], 5000)
            self.assertEqual(p[0]["ibus_ma"], -120)
            self.assertIsNone(p[0]["cc1_mv"])
            self.assertEqual(p[0]["cc2_mv"], 1650)
            self.assertNotIn("vbus_min", p[0])
            self.assertEqual((p[1]["n"], p[1]["span_ms"], p[1]["vbus_min"], p[1]["vbus_max"], p[1]["ibus_max"]), (7, 300, 8800, 9100, 1650))
            self.assertIn("7 samples over 300 ms", p[1]["text"])

    def test_run_events_get_names_from_the_headers(self):
        names = ks.Names()
        self.assertIn("Pass", names.tab["verdict"])
        self.assertIn("Running", names.tab["stage"])
        self.assertIn("Done", names.tab["state"])
        self.assertEqual(names.get("verdict", names.tab["verdict"].index("Fail")), "Fail")
        self.assertEqual(names.get("verdict", 200), "#200")
        pass_ = names.tab["verdict"].index("Pass")
        self.assertEqual(ks.run_text(names, 4, 3, pass_, 0, 5100), f"row 3 end Pass reason={names.get('reason', 0)} measured=5100 mV")
        self.assertIn("rows_finished=4", ks.run_text(names, 12, names.tab["state"].index("Done"), 4, 0, 0))
        self.assertIn("event 77", ks.run_text(names, 77, 1, 2, 3, 4))

    def test_skipped_rows_burst_reads_as_one_range(self):
        names = ks.Names()
        inline = names.tab["reason"].index("Inline")
        self.assertEqual(ks.run_text(names, 14, 3, 12, inline, 10), "rows 3..12 end Skip reason=Inline (10 rows)")
        self.assertEqual(ks.run_text(names, 14, 7, 7, inline, 1), "row 7 end Skip reason=Inline")
        # the first row is b - d + 1, so a first row past 255 (a clamps there) still reads right
        self.assertEqual(ks.run_text(names, 14, 255, 300, inline, 50), "rows 251..300 end Skip reason=Inline (50 rows)")
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            s.feed(hello())
            s.feed(run(1500, 14, 43, 58, inline, 16) + run(1600, 12, 4, 60, inline))
            s.close()
            r = rows(t, "run")
            self.assertEqual([x["code"] for x in r], [14, 12])
            self.assertIn("rows 43..58 end Skip", r[0]["text"])

    def test_run_frames_land_in_run_jsonl(self):
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            s.feed(hello())
            s.feed(run(1500, 1, 2, 9) + run(1600, 3, 0, 1, 2, 0) + run(1700, 12, 4, 9))
            s.close()
            r = rows(t, "run")
            self.assertEqual([x["code"] for x in r], [1, 3, 12])
            self.assertEqual(s.counts["run_end"], 1)
            self.assertIn("run start units=2 rows=9", r[0]["text"])

    def test_beat_and_boot_text(self):
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            s.feed(hello())
            s.feed(text(1000, "[BOOT] reset=pin\nfw ") + text(1000, "e32bcda\n"))
            s.feed(beat(2000, ctr=(1, 2, 3, 4, 5, 6, 7, 8, 9), stack=3900))
            s.close()
            b = rows(t, "boot")
            self.assertEqual([x["text"] for x in b if x["kind"] == "boot"], ["[BOOT] reset=pin", "fw e32bcda"])
            h = rows(t, "beat")[0]
            self.assertEqual((h["stack_free"], h["counters"]["trace_lost"], h["counters"]["stalls"]), (3900, 2, 9))

    def test_trace_kinds_are_delegated_to_pd_trace(self):
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            s.feed(hello())
            s.feed(frame(1, bytes([0]) + struct.pack("<III", 0, 0, 0)))
            s.feed(frame(2, struct.pack("<I", 0) + trace_rec(1, 1_500_000) + trace_rec(1, 1_600_000)))
            s.feed(frame(3, struct.pack("<IIB", 4, 40, 0)))
            s.close()
            tr = rows(t, "trace")
            self.assertEqual(len([x for x in tr if x["kind"] == "trace" and "type" in x]), 2)
            self.assertEqual(s.trace.records, 2)
            self.assertEqual(s.trace.lost_records, 4)
            self.assertTrue((Path(t) / "trace.raw").stat().st_size > 0)
            g = rows(t, "gaps")
            self.assertTrue(any("device lost 4 records" in x["text"] for x in g))

    def test_trace_stamps_follow_the_clock_of_a_k2_up_for_hours(self):
        # the ring stamps in 32-bit us: at 7,342,452 ms (2 h) a stream that starts there reads 3,047,485 ms
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            us = lambda ms: ms * 1000 % (1 << 32)
            s.feed(hello(ms=7_342_000))
            s.feed(frame(1, bytes([0]) + struct.pack("<III", 0, 0, 0)))
            s.feed(frame(2, struct.pack("<I", 0) + trace_rec(1, us(7_342_452)) + trace_rec(1, us(7_343_000))))
            s.feed(beat(10_000_000))   # a quiet port over the next wrap
            s.feed(frame(2, struct.pack("<I", 2) + trace_rec(1, us(10_000_900))))
            s.close()
            got = [x["t_ms"] for x in rows(t, "trace") if "type" in x]
            for g, want in zip(got, (7_342_452, 7_343_000, 10_000_900), strict=True):
                self.assertAlmostEqual(g, want, delta=1)

    def test_a_link_loss_after_hours_drops_no_trace_record(self):
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t)
            us = lambda ms: ms * 1000 % (1 << 32)
            sync = frame(1, bytes([0]) + struct.pack("<III", 0, 0, 0))
            s.feed(hello(ms=4_200_000) + bootf(4, POR) + sync)
            s.feed(frame(2, struct.pack("<I", 0) + trace_rec(1, us(4_200_100))) + beat(4_300_000))
            s.feed(frame(2, struct.pack("<I", 1) + trace_rec(1, us(4_300_100))))   # past the wrap
            s.link_lost("gone")
            s.reconnected("/dev/ttyACM0", 3.0)
            s.feed(hello(ms=4_303_500) + bootf(4, POR) + sync)
            s.feed(frame(2, struct.pack("<I", 0) + trace_rec(1, us(4_303_600))))
            s.close()
            self.assertEqual(len([x for x in rows(t, "trace") if "type" in x]), 3)
            self.assertEqual(s.dups["trace"], 0)

    def test_frames_split_across_reads_and_noise_between_them(self):
        s = new_session()
        blob = b"\r\nnoise" + hello() + b"junk" + run(1, 1, 1, 1) + beat(5)
        for i in range(0, len(blob), 3):
            s.feed(blob[i:i + 3])
        self.assertEqual((s.hello is not None, s.counts["run"], s.counts["beat"]), (True, 1, 1))

    def test_bad_crc_is_reported_not_swallowed(self):
        s = new_session()
        bad = bytearray(run(1, 1, 1, 1))
        bad[-1] ^= 0xFF
        s.feed(hello() + bytes(bad) + run(2, 1, 1, 1))
        self.assertEqual(s.counts["run"], 1)
        self.assertEqual(s.bad, 1)

    def test_a_short_frame_is_reported_not_fatal(self):
        s = new_session()
        s.feed(hello())
        s.feed(frame(7, b"\x00\x01"))
        s.feed(run(5, 1, 1, 1))
        self.assertEqual(s.counts["run"], 1)


class TestBootBoundary(unittest.TestCase):
    def test_boot_frame_names_the_boot_and_the_reset_cause(self):
        out = []
        s = new_session(echo=lambda k, line: out.append(line))
        s.feed(hello() + bootf(12, POR | PIN))
        self.assertEqual((s.boot_id, s.reset_flags), (12, POR | PIN))
        self.assertTrue(any("boot #12" in x and "PIN POR" in x for x in out))

    def test_a_restart_with_a_smaller_clock_is_a_boot_boundary(self):
        out = []
        with tempfile.TemporaryDirectory() as t:
            s = new_session(t, echo=lambda k, line: out.append(line))
            s.feed(hello(ms=1000) + bootf(12, POR | PIN) + run(40000, 1, 1, 1) + beat(40000))
            s.feed(hello(ms=900) + bootf(13, SW | PIN) + run(1500, 1, 1, 1) + beat(1500))
            s.close()
            self.assertEqual(s.boot_index, 2)
            self.assertTrue(any("BOOT BOUNDARY" in x for x in out))
            self.assertTrue(any("boot #13" in x and "PIN SW" in x for x in out))
            ms = [r["t_ms"] for r in rows(t, "run")]
            self.assertEqual(ms, sorted(ms))                      # the second boot's clock continues after the first one
            self.assertEqual([r["boot_index"] for r in rows(t, "run")], [1, 2])
            self.assertEqual(s.counts["run"], 1)                  # counters are per boot (the device's are)
            self.assertIn("boot #13", (Path(t) / "timeline.txt").read_text())

    def test_a_boundary_is_found_without_a_boot_frame_too(self):
        s = new_session()
        s.feed(hello(ms=5000) + run(9000, 1, 1, 1))
        s.feed(hello(ms=100) + run(300, 1, 1, 1))                 # firmware from before the Boot frame
        self.assertEqual(s.boot_index, 2)
        self.assertIsNone(s.boot_id)

    def test_a_stream_restart_on_the_same_boot_is_not_a_boundary(self):
        s = new_session()
        s.feed(hello(ms=5000) + bootf(12, POR) + run(9000, 1, 1, 1))
        s.feed(hello(ms=9500) + bootf(12, POR))                   # `stream off` / `stream on`, clock kept running
        self.assertEqual(s.boot_index, 1)

    def test_the_summary_keeps_the_verdict_of_each_boot(self):
        s = new_session()
        s.feed(hello(ms=1000) + bootf(1, POR) + run(2000, 1, 1, 1))
        s.feed(hello(ms=100) + bootf(2, SW) + run(300, 1, 1, 1))
        ok, lines = s.summary()
        self.assertTrue(any(x.startswith("boot 1") for x in lines))
        self.assertTrue(any(x.startswith("boot 2") and "(#2)" in x for x in lines))


class TestLoss(unittest.TestCase):
    def test_device_gap_frames_are_counted_and_keep_the_log_sequence(self):
        s = new_session()
        s.feed(hello())
        s.feed(log(0, 0, entry(1, 9), entry(1, 9)))
        s.feed(gap(2, 5, 70))                         # the device dropped 5 entries
        s.feed(log(0, 7, entry(1, 9)))                # seq continues after the 5 lost
        self.assertEqual(s.counts["gap_log"], 5)
        self.assertEqual(s.counts["wire_log"], 0)
        s.feed(gap(3, 3, 36))
        self.assertEqual(s.counts["gap_run"], 3)

    def test_a_seq_jump_without_a_gap_frame_is_a_wire_loss(self):
        out = []
        s = new_session(echo=lambda k, line: out.append(line))
        s.feed(hello())
        s.feed(log(0, 0, entry(1, 9)))
        s.feed(log(0, 4, entry(1, 9)))                # entries 1..3 never arrived
        self.assertEqual(s.counts["wire_log"], 3)
        self.assertTrue(any("3 log entries missing" in x for x in out))
        ok, lines = s.summary()
        self.assertFalse(ok)

    def test_stats_line_parse(self):
        st = ks.parse_stats_line(b"junk\r\nstream stats frames=10 trace=5/1 log=4/2 run=3/0 power=7 folded=6 same=5 stalls=0\r\n> ")
        self.assertEqual((st["trace"], st["trace_lost"], st["log"], st["log_lost"], st["run"], st["power"], st["power_folded"]),
                         (5, 1, 4, 2, 3, 7, 6))
        self.assertIsNone(ks.parse_stats_line(b"no stats here"))

    def _session_with(self, n_run):
        s = new_session()
        s.feed(hello())
        for i in range(n_run):
            s.feed(run(100 + i, 7, 1))
        return s

    def test_summary_complete_when_counters_match(self):
        s = self._session_with(3)
        s.feed(b"stream stats frames=4 trace=0/0 log=0/0 run=3/0 power=0 folded=0 same=0 stalls=0\r\n")
        ok, lines = s.summary()
        self.assertTrue(ok, lines)

    def test_summary_flags_frames_lost_on_the_wire(self):
        s = self._session_with(2)
        s.feed(b"stream stats frames=4 trace=0/0 log=0/0 run=3/0 power=0 folded=0 same=0 stalls=0\r\n")
        ok, lines = s.summary()
        self.assertFalse(ok)
        self.assertTrue(any("1 missing" in x for x in lines), lines)

    def test_summary_without_stats_uses_the_last_heartbeat(self):
        s = self._session_with(2)
        s.feed(beat(5000, ctr=(0, 0, 0, 0, 2, 0, 0, 0, 0)))
        ok, lines = s.summary()
        self.assertTrue(ok, lines)
        self.assertIn("heartbeat", lines[0])

    def test_summary_without_any_counters_is_not_complete(self):
        s = self._session_with(1)
        ok, lines = s.summary()
        self.assertFalse(ok)

    def test_device_reported_loss_is_listed(self):
        s = self._session_with(1)
        s.feed(gap(3, 4, 48))
        s.feed(b"stream stats frames=3 trace=0/0 log=0/0 run=1/4 power=0 folded=0 same=0 stalls=0\r\n")
        ok, lines = s.summary()
        self.assertTrue(ok, lines)
        self.assertTrue(any("device reported 4 lost" in x for x in lines), lines)


class TestSessionFolder(unittest.TestCase):
    def _record(self, tmp):
        s = new_session(tmp)
        s.feed(hello(ms=1000))
        s.feed(text(1000, "[BOOT] ok\n"))
        s.feed(log(1000, 0, entry(10, 9)))
        s.feed(run(1020, 1, 1, 2))
        s.feed(power(1005, vbus=5100))
        s.feed(frame(2, struct.pack("<I", 0) + trace_rec(1, 1_030_000)))
        s.feed(gap(3, 2, 24))
        s.feed(run(1500, 12, 4, 2))
        s.feed(b"stream stats frames=7 trace=1/0 log=1/0 run=2/2 power=1 folded=0 same=0 stalls=0\r\n")
        return s.close()

    def test_files_meta_and_timeline(self):
        with tempfile.TemporaryDirectory() as t:
            ok, lines = self._record(t)
            self.assertTrue(ok, lines)
            names = {p.name for p in Path(t).iterdir()}
            self.assertTrue({"log.jsonl", "run.jsonl", "power.jsonl", "trace.jsonl", "boot.jsonl", "gaps.jsonl", "meta.json",
                             "timeline.txt", "trace.raw"} <= names, names)
            meta = json.loads((Path(t) / "meta.json").read_text())
            self.assertEqual(meta["hello"]["firmware"], "e32bcda")
            self.assertTrue(meta["complete"])
            tl = (Path(t) / "timeline.txt").read_text().splitlines()
            self.assertIn("e32bcda", tl[0])
            times = [float(x.split(" ms")[0]) for x in tl if " ms " in x[:20]]
            self.assertEqual(times, sorted(times))
            joined = "\n".join(tl)
            for needle in (" START ", " BOOT ", " LOG ", " RUN ", " POWER ", " GAP ", "ping"):
                self.assertIn(needle, joined)

    def test_every_row_has_a_wall_time_and_absolute_ms(self):
        with tempfile.TemporaryDirectory() as t:
            self._record(t)
            for stem in ("log", "run", "power", "trace"):
                for r in rows(t, stem):
                    self.assertIn("wall", r)
                    self.assertIn("t_ms", r)

    def test_view_filters(self):
        with tempfile.TemporaryDirectory() as t:
            self._record(t)
            self.assertEqual(ks.timeline_text(t, kinds={"run"}).count(" RUN "), 2)
            self.assertNotIn(" LOG ", ks.timeline_text(t, kinds={"run"}))
            self.assertIn("run end", ks.timeline_text(t, grep="run end"))
            self.assertNotIn("run start", ks.timeline_text(t, grep="run end"))
            late = ks.timeline_text(t, t0=1100)
            self.assertIn("run end", late)
            self.assertNotIn("run start", late)
            self.assertIn("GAP", ks.timeline_text(t, kinds={"gap"}))
            self.assertIn(" START ", ks.timeline_text(t, kinds={"start"}))

    def test_view_cli_summary_and_missing_dir(self):
        with tempfile.TemporaryDirectory() as t:
            self._record(t)
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(ks.main(["view", t, "--summary"]), 0)
            self.assertIn("run", out.getvalue())
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(ks.main(["view", t, "--kind", "run", "--wall"]), 0)
            self.assertIn(" RUN ", out.getvalue())
            self.assertEqual(ks.main(["view", t + "/nope"]), 2)

    def test_unwrap32(self):
        u = ks.Unwrap32()
        self.assertEqual(u(0xFFFFFFF0), 0xFFFFFFF0)
        self.assertEqual(u(5), (1 << 32) + 5)


class TestRecordOverAPty(unittest.TestCase):
    """`record` against a pseudo terminal that answers like the K2's shell."""

    def test_record_until_run_end_sends_stream_off_and_reads_the_stats(self):
        import os
        import pty
        import threading
        import k2_remote
        master, slave = pty.openpty()
        sent = []
        state = {"on": False}

        def control(op, **kw):   # the HID side (Cmd::CdcStream); the stream and the stats lines flow on the CDC pty
            sent.append((op, kw))
            if op == k2_remote.CDC_START:
                state["on"] = True
                os.write(master, hello() + run(1500, 1, 1, 2) + run(1600, 12, 4, 2))
            elif op == k2_remote.CDC_STOP and state["on"]:   # the pre-start stop finds nothing running
                os.write(master, b"stream stats frames=3 trace=0/0 log=0/0 run=2/0 power=0 folded=0 same=0 stalls=0\r\n")
            return {"err": "", "mask": 0, "log_on": False, "session": True}

        def drain():
            while True:
                try:
                    os.read(master, 256)
                except OSError:
                    return

        th = threading.Thread(target=drain, daemon=True)
        th.start()
        old_control, ks.CONTROL = ks.CONTROL, control
        self.addCleanup(setattr, ks, "CONTROL", old_control)
        with tempfile.TemporaryDirectory() as t, mock.patch.dict(os.environ, {"K2_LOCK_FILE": t + "/lock"}):   # not the real lock a flash may hold
            out = io.StringIO()
            with redirect_stdout(out):
                code = ks.main(["record", "--out", t + "/s", "--port", os.ttyname(slave), "--kinds", "run,power=50", "--old",
                                "--until-run-end", "--settle", "0.2", "--seconds", "10"])
            self.assertEqual(code, 0, out.getvalue())
            self.assertEqual(sent, [(k2_remote.CDC_STOP, {}), (k2_remote.CDC_START, {"mask": 12, "hz": 50, "history": True}),
                                    (k2_remote.CDC_STOP, {})])
            self.assertIn("COMPLETE", out.getvalue())
            self.assertIn("run end", (Path(t) / "s" / "timeline.txt").read_text())
        os.close(slave)
        os.close(master)


class TestLinkLoss(unittest.TestCase):
    """The K2 goes away mid-recording (a flash, a reboot, a replug) and comes back, maybe on another port."""

    def _wall(self):
        t = {"now": 5000.0}
        return t, (lambda: t["now"])

    def _session(self, wall):
        return ks.Session(None, db_for=lambda fw: (dict(DB), f"test:{fw}", None), names=ks.Names(), wall=wall)

    def test_a_reboot_behind_the_link_gap_is_a_new_boot_with_its_reset_cause(self):
        out = []
        t, wall = self._wall()
        s = self._session(wall)
        s.echo = lambda k, line: out.append(line)
        s.feed(hello(ms=1000) + bootf(4, POR) + run(9000, 1, 1, 1))
        s.link_lost("gone")
        t["now"] += 60                                            # a slow flash: the new boot is already 20 s up
        s.reconnected("/dev/ttyACM1", 60.0)
        s.feed(hello(ms=20000) + bootf(4, SW | PIN))              # a boot id that repeats (lost backup domain) too
        self.assertEqual(s.boot_index, 2)
        back = [x for x in out if "LINK BACK" in x]
        self.assertEqual(len(back), 1)
        self.assertIn("boot 2 of this recording, boot #4, reset=PIN SW", back[0])

    def test_a_link_gap_on_the_same_boot_is_not_a_new_boot(self):
        out = []
        t, wall = self._wall()
        s = self._session(wall)
        s.echo = lambda k, line: out.append(line)
        s.feed(hello(ms=1000) + bootf(4, POR) + run(9000, 1, 1, 1) + beat(9000, ctr=(0, 0, 0, 0, 1, 0, 0, 0, 0)))
        s.link_lost("gone")
        t["now"] += 5
        s.reconnected("/dev/ttyACM0", 5.0)
        s.feed(hello(ms=14000) + bootf(4, POR) + run(14500, 1, 1, 1))
        self.assertEqual(s.boot_index, 1)
        self.assertTrue(any("LINK BACK" in x and "same boot 1" in x for x in out), out)
        self.assertEqual(s.counts["run"], 1)                      # the device's counters restart with the stream
        ok, lines = s.summary()
        self.assertTrue(any(x.startswith("boot 1 (#4) until the link loss: complete") for x in lines), lines)

    def test_firmware_without_a_boot_frame_gets_the_marker_with_an_unknown_cause(self):
        out = []
        t, wall = self._wall()
        s = self._session(wall)
        s.echo = lambda k, line: out.append(line)
        s.feed(hello(ms=9000) + run(9000, 1, 1, 1))
        s.link_lost("gone")
        s.reconnected("/dev/ttyACM0", 1.0)
        s.feed(hello(ms=100) + run(300, 1, 1, 1))
        self.assertTrue(any("LINK BACK" in x and "boot 2" in x and "unknown" in x for x in out), out)

    def test_a_reconnect_with_no_frame_before_the_end_still_gets_its_marker(self):
        out = []
        t, wall = self._wall()
        s = self._session(wall)
        s.echo = lambda k, line: out.append(line)
        s.feed(hello(ms=1000) + bootf(4, POR))
        s.link_lost("gone")
        s.reconnected("/dev/ttyACM1", 2.0)
        s.close()
        self.assertTrue(any("LINK BACK on /dev/ttyACM1" in x and "no frame arrived" in x for x in out), out)

    def test_rows_after_the_last_beat_of_a_cut_segment_are_not_extra(self):
        t, wall = self._wall()
        s = self._session(wall)
        s.feed(hello(ms=1000) + bootf(4, POR) + run(2000, 1, 1, 1) + beat(2500, ctr=(0, 0, 0, 0, 1, 0, 0, 0, 0))
               + run(2900, 7, 1))                                 # sent after the Beat, then the K2 reboots
        s.link_lost("/dev/ttyACM0: the port hung up")
        s.reconnected("/dev/ttyACM1", 9.0)
        s.feed(hello(ms=500) + bootf(5, SW | PIN) + run(600, 1, 1, 1))
        s.feed(b"stream stats frames=3 trace=0/0 log=0/0 run=1/0 power=0 folded=0 same=0 stalls=0\r\n")
        ok, lines = s.summary()
        self.assertTrue(ok, lines)
        self.assertTrue(any("run   received 2, device sent 1 by its last heartbeat (+1 after it)" in x for x in lines), lines)
        gap = [x for x in lines if x.startswith("link gap 1:")]
        self.assertEqual(len(gap), 1, lines)
        self.assertIn("hung up", gap[0])
        self.assertIn("boot 2 of this recording", gap[0])

    def test_a_loss_inside_a_cut_segment_is_still_incomplete(self):
        t, wall = self._wall()
        s = self._session(wall)
        s.feed(hello(ms=1000) + bootf(4, POR) + run(2000, 1, 1, 1) + beat(2500, ctr=(0, 0, 0, 0, 2, 0, 0, 0, 0)))
        s.link_lost("gone")                                       # the device sent 2 before its Beat, 1 arrived
        ok, lines = s.summary()
        self.assertFalse(ok, lines)

    def test_same_boot_history_replay_records_only_what_is_new(self):
        with tempfile.TemporaryDirectory() as d:
            t, wall = self._wall()
            s = ks.Session(d, db_for=lambda fw: (dict(DB), f"test:{fw}", None), names=ks.Names(), wall=wall)
            s.feed(hello(ms=1000) + bootf(4, POR) + log(1000, 0, entry(10, 9), entry(10, 9)) + run(1020, 1, 1, 2)
                   + run(1030, 3, 1, 0, 0, 0) + beat(1040, ctr=(0, 0, 2, 0, 2, 0, 0, 0, 0)))
            s.link_lost("gone")
            t["now"] += 3
            s.reconnected("/dev/ttyACM0", 3.0)
            # the history from the oldest: entries 0..1 and both run events again, then what happened in the gap
            s.feed(hello(ms=4100, history=True) + bootf(4, POR) + log(1000, 0, entry(10, 9), entry(10, 9), entry(2000, 9))
                   + run(1020, 1, 1, 2) + run(1030, 3, 1, 0, 0, 0) + run(3000, 4, 1, 1, 0, 5000))
            s.feed(b"stream stats frames=5 trace=0/0 log=3/0 run=3/0 power=0 folded=0 same=0 stalls=0\r\n")
            ok, lines = s.close()
            self.assertEqual(s.boot_index, 1)
            self.assertEqual([r["seq"] for r in rows(d, "log")], [0, 1, 2])
            self.assertEqual([r["code"] for r in rows(d, "run")], [1, 3, 4])
            self.assertEqual(s.dups, {"log": 2, "run": 2, "trace": 0})
            self.assertTrue(ok, lines)                            # replayed entries count as received against the device

    def test_a_new_boot_history_is_recorded_whole(self):
        with tempfile.TemporaryDirectory() as d:
            t, wall = self._wall()
            s = ks.Session(d, db_for=lambda fw: (dict(DB), f"test:{fw}", None), names=ks.Names(), wall=wall)
            s.feed(hello(ms=50000) + bootf(4, POR) + log(49000, 5, entry(10, 9)) + run(50020, 1, 1, 2))
            s.link_lost("gone")
            t["now"] += 20
            s.reconnected("/dev/ttyACM1", 20.0)
            s.feed(hello(ms=2500, history=True) + bootf(5, SW | PIN) + log(0, 0, entry(5, 9), entry(100, 9))
                   + run(40, 1, 1, 1))
            s.close()
            self.assertEqual([(r["boot_index"], r["seq"]) for r in rows(d, "log")], [(1, 5), (2, 0), (2, 1)])
            self.assertEqual([r["boot_index"] for r in rows(d, "run")], [1, 2])
            self.assertEqual(sum(s.dups.values()), 0)


class TestRecordFollowsTheK2(unittest.TestCase):
    """`record` against ptys: the K2's CDC port vanishes, the recorder waits without the device lock and goes on
    when the K2 comes back under another path."""

    def setUp(self):
        import os
        from unittest import mock
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.lockfile = self.tmp.name + "/k2.lock"
        p = mock.patch.dict(os.environ, {"K2_LOCK_FILE": self.lockfile})
        p.start()
        self.addCleanup(p.stop)
        for name, val in (("CONTROL", ks.CONTROL), ("PORT_SCAN", ks.PORT_SCAN), ("POLL_S", ks.POLL_S), ("OWNER", ks.OWNER)):
            self.addCleanup(setattr, ks, name, val)
        ks.POLL_S = 0.05
        ks.OWNER = lambda path: (None, None)   # no K2 in sysfs behind a pty

    def _lock_free(self):
        import fcntl
        import os
        fd = os.open(self.lockfile, os.O_RDWR | os.O_CREAT)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except OSError:
            return False
        finally:
            os.close(fd)

    def _run(self, args, dev_a, dev_b, disappear):
        """dev_a/dev_b: bytes each device sends on stream start. disappear(master): makes device A go away."""
        import os
        import pty
        import threading
        import k2_lock
        import k2_remote
        m1, s1 = pty.openpty()
        state = {"port_a": os.ttyname(s1), "cur": m1, "gone": False, "back": False, "calls": [], "gap_calls": 0, "gap_free": [], "scans": 0}
        m2 = s2 = None

        def control(op, **kw):       # like the real one: one HID link, under the device lock
            with k2_lock.hold():
                state["calls"].append(op)
                if op == k2_remote.CDC_START:
                    state.setdefault("starts", []).append(kw)
                if state["gone"] and not state["back"]:
                    state["gap_calls"] += 1
                if op == k2_remote.CDC_START:
                    os.write(state["cur"], dev_a if state["cur"] == m1 else dev_b)
                    if state["cur"] == m1:
                        threading.Timer(0.3, go).start()
                elif op == k2_remote.CDC_STOP and state["cur"] != m1 and state["back"] and len(state["calls"]) > 4:
                    os.write(state["cur"], b"stream stats frames=3 trace=0/0 log=0/0 run=2/0 power=0 folded=0 same=0 stalls=0\r\n")
                return {"err": "", "mask": 9, "log_on": False, "session": True}

        def go():
            state["gone"] = True
            disappear(m1)

        def scan(given):
            nonlocal m2, s2
            if not state["gone"]:
                return [given]
            state["scans"] += 1
            if state["scans"] < 4 or dev_b is None:     # the K2 is in DFU: no CDC port yet
                state["gap_free"].append(self._lock_free())
                return []
            if m2 is None:
                m2, s2 = pty.openpty()
                state["cur"], state["back"], state["port_b"] = m2, True, os.ttyname(s2)
            return [os.ttyname(s2)]

        ks.CONTROL, ks.PORT_SCAN = control, scan
        out = io.StringIO()
        with redirect_stdout(out):
            code = ks.main(["record", "--out", self.tmp.name + "/s", "--port", os.ttyname(s1), "--kinds", "log,run",
                            "--echo", "run", "--seconds", "8"] + args)
        for fd in (m1, s1, m2, s2):
            if fd is not None:
                try:
                    os.close(fd)
                except OSError:
                    pass
        return code, out.getvalue(), state, Path(self.tmp.name) / "s"

    def _assert_followed(self, code, out, state, d):
        self.assertEqual(code, 0, out)
        self.assertTrue(state["gap_free"] and all(state["gap_free"]), state)   # the lock stays free in the gap
        self.assertEqual(state["gap_calls"], 0)                                  # and nothing talks to the K2 in it
        gaps = rows(d, "gaps")
        marks = [g["marker"]["marker"] for g in gaps]
        self.assertIn("link_lost", marks)
        back = [g for g in gaps if g["marker"]["marker"] == "link_back"]
        self.assertEqual(len(back), 1, gaps)
        self.assertEqual((back[0]["marker"]["boot_index"], back[0]["marker"]["boot_id"], back[0]["marker"]["restarted"]),
                         (2, 6, True))
        self.assertIn("reset=PIN SW", back[0]["text"])
        self.assertEqual(back[0]["marker"]["port"], state["port_b"])            # the new path, not the old one
        self.assertNotEqual(state["port_b"], state["port_a"])
        self.assertEqual([r["boot_index"] for r in rows(d, "run")], [1, 1, 2, 2])  # the same files go on
        self.assertEqual([k["history"] for k in state["starts"]], [False, True])   # the new boot's first seconds
        self.assertIn("LINK BACK", (d / "timeline.txt").read_text())
        self.assertIn("COMPLETE", out)

    DEV_A = (hello(ms=40000) + bootf(5, POR) + run(40100, 1, 1, 2) + beat(40200, ctr=(0, 0, 0, 0, 1, 0, 0, 0, 0))
             + run(40300, 7, 1))                                  # after the last Beat: not "extra"
    DEV_B = hello(ms=800) + bootf(6, SW | PIN) + run(900, 1, 1, 1) + run(1000, 12, 4, 1)

    def test_a_port_that_errors_is_reopened_under_its_new_path(self):
        import os
        r = self._run(["--until-run-end", "--settle", "0.2"], self.DEV_A, self.DEV_B, lambda m: os.close(m))
        self._assert_followed(*r)

    def test_a_port_that_reads_end_of_file_is_reopened_too(self):
        import os
        from unittest import mock
        hung = set()
        real_read = os.read

        def fake_read(fd, n):
            if fd in hung:
                hung.clear()         # one end of file: the recorder closes that fd, and the number may come back
                return b""
            return real_read(fd, n)

        def hang_up(m):              # a hung-up tty: select says readable, read gives end of file
            hung.update(ks_fds)
            os.write(m, b"x")

        ks_fds = []
        import sniff_stream
        real_open = sniff_stream.open_port

        def open_port(path):
            fd = real_open(path)
            if not ks_fds:
                ks_fds.append(fd)
            return fd

        with mock.patch.object(sniff_stream, "open_port", open_port), mock.patch.object(ks.os, "read", fake_read):
            r = self._run(["--until-run-end", "--settle", "0.2"], self.DEV_A, self.DEV_B, hang_up)
        self._assert_followed(*r)

    def test_a_silent_stream_that_the_k2_reports_off_is_restarted(self):
        import os
        import k2_remote
        import pty
        m, sl = pty.openpty()
        n = {"start": 0}

        def control(op, **kw):
            if op == k2_remote.CDC_START:
                n["start"] += 1
                os.write(m, hello(ms=1000 if n["start"] == 1 else 3000) + bootf(5, POR) +
                         (b"" if n["start"] == 1 else run(3100, 12, 1, 1)))
            return {"err": "", "mask": 0, "log_on": False, "session": True}   # status: the stream is off

        ks.CONTROL = control
        out = io.StringIO()
        with redirect_stdout(out):
            code = ks.main(["record", "--out", self.tmp.name + "/s", "--port", os.ttyname(sl), "--kinds", "run",
                            "--silence", "0.3", "--until-run-end", "--settle", "0.1", "--seconds", "8"])
        os.close(m)
        os.close(sl)
        d = Path(self.tmp.name) / "s"
        gaps = rows(d, "gaps")
        self.assertEqual(n["start"], 2, out.getvalue())
        self.assertTrue(any("stream is off" in g["text"] for g in gaps), gaps)
        self.assertTrue(any(g["marker"]["marker"] == "link_back" and not g["marker"]["restarted"] for g in gaps), gaps)
        self.assertNotEqual(code, 2)

    def _owners(self, first, later):
        """sysfs behind the ptys: `first` owns the port the recording starts on, `later` every other one."""
        seen = []

        def owner(path):
            seen.append(path)
            return first if path == seen[0] else later

        ks.OWNER = owner

    def test_the_meta_names_the_k2_by_serial_and_port(self):
        import os
        self._owners(("3-2", "4ED13138"), ("3-2", "4ED13138"))
        r = self._run(["--until-run-end", "--settle", "0.2"], self.DEV_A, self.DEV_B, lambda m: os.close(m))
        self._assert_followed(*r)
        meta = json.loads((r[3] / "meta.json").read_text())
        self.assertEqual((meta["serial"], meta["usb_port"]), ("4ED13138", "3-2"))

    def test_a_flash_from_older_firmware_is_followed_and_brings_the_serial(self):
        import os
        self._owners(("3-2", None), ("3-2", "4ED13138"))
        r = self._run(["--until-run-end", "--settle", "0.2"], self.DEV_A, self.DEV_B, lambda m: os.close(m))
        self._assert_followed(*r)
        self.assertEqual(json.loads((r[3] / "meta.json").read_text())["serial"], "4ED13138")

    def test_another_k2_on_the_port_is_not_recorded(self):
        import os
        self._owners(("3-2", "4ED13138"), ("3-2", "0A1B2C3D"))
        code, out, state, d = self._run(["--reconnect-wait", "0.6"], self.DEV_A, self.DEV_B, lambda m: os.close(m))
        self.assertEqual(code, 1, out)
        self.assertEqual(state["calls"].count(state["calls"][0]), 1, state["calls"])   # the other K2 is not touched
        self.assertEqual(len(state.get("starts", [])), 1)
        texts = [g["text"] for g in rows(d, "gaps")]
        self.assertTrue(any("another K2 (serial 0A1B2C3D)" in t for t in texts), texts)
        self.assertEqual(json.loads((d / "meta.json").read_text())["serial"], "4ED13138")
        self.assertEqual([r["boot_index"] for r in rows(d, "run")], [1, 1])

    def test_a_k2_that_never_comes_back_ends_at_the_reconnect_wait(self):
        import os
        import time
        t0 = time.monotonic()
        code, out, state, d = self._run(["--reconnect-wait", "0.4"], self.DEV_A, None, lambda m: os.close(m))
        self.assertLess(time.monotonic() - t0, 5)
        self.assertEqual(code, 1, out)
        self.assertIn("gave up", out)
        self.assertTrue(any(g["marker"]["marker"] == "gave_up" for g in rows(d, "gaps")))
        self.assertTrue((d / "meta.json").exists() and (d / "timeline.txt").exists())
        self.assertTrue(all(state["gap_free"]))


class TestDefaultPort(unittest.TestCase):
    """The record port defaults to the logger's stable /dev/serial/by-id name (the K2's product string is
    "Open-K2 Logger"), not to /dev/ttyACM0, whose number depends on enumeration order."""

    def test_the_by_id_entry_wins(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "usb-WITRN_Open-K2_Logger_0001-if02"
            p.touch()
            self.assertEqual(ks.default_port(d), str(p))

    def test_falls_back_to_ttyacm0_without_a_by_id_entry(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(ks.default_port(d), ks.FALLBACK_PORT)
            self.assertEqual(ks.FALLBACK_PORT, "/dev/ttyACM0")

    def test_only_the_loggers_cdc_interfaces_match(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "usb-WITRN_Open-K2_Logger_0001-if02").touch()
            (Path(d) / "usb-SomeOther_Device_0001-if00").touch()
            self.assertEqual(ks.default_port(d), str(Path(d) / "usb-WITRN_Open-K2_Logger_0001-if02"))


class TestEnumParse(unittest.TestCase):
    def test_parse_enum_handles_comments_and_values(self):
        src = "enum class Foo : uint8_t { A, B = 3, /* x */ C, // tail\n D };"
        self.assertEqual(ks.parse_enum(src, "Foo"), ["A", "1", "2", "B", "C", "D"])

    def test_parse_enum_picks_by_member(self):
        src = "enum class Stage { Start, Stop }; enum class Stage { Algorithms, Running };"
        self.assertEqual(ks.parse_enum(src, "Stage", needs="Algorithms"), ["Algorithms", "Running"])


if __name__ == "__main__":
    unittest.main()
