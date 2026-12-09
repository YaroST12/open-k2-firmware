# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The PD spec section of a Deep charger test on the tool side: the decoder (tools/pdspec_blob.py decode_section), the chunked read
(k2_remote.read_charger_spec, request 0x0B [6, off]), the export attach and the summary lines (tools/charger_summary.py).

The decoder is checked against the firmware's own bytes: a small host program built from include/k2/chargertest/spec_section.hpp
fills a Result, writes its wire form with specsec::to_wire, and the decoder must read back what was put in."""
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))

import charger_summary
import k2_remote as kr
import pdspec_blob as pb
from test_k2_remote_charger_test import HEADER2, ROW0, page

HAVE_GXX = shutil.which("g++") is not None

DUMP_CPP = r"""
#include <cstdio>
#include "k2/chargertest/spec_section.hpp"
#include "k2/chargertest/spec_rows.hpp"
#include "k2/core/strpack.hpp"
using namespace k2; using namespace k2::specsec;
static const char* d(const char* s) {   // the keys are K2_P-packed: print them as the device sends them
    static char b[8][48];
    static unsigned n = 0;
    char* o = b[n++ % 8];
    k2::strpack::decode(s, o, sizeof b[0]);
    return o;
}
int main() {
    Result r;
    r.end = End::Done; r.unconfirmed = true;
    const auto unit = [](std::size_t i) { return sc::kDefs[static_cast<std::size_t>(kOrder[i])].unit; };
    r.cells[0] = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, quantize(unit(0), 2500));
    r.cells[1] = make_cell(sc::Verdict::Fail, sc::Skip::None, 3, quantize(unit(1), 40000));
    r.cells[2] = make_cell(sc::Verdict::Skip, sc::Skip::NoPps, 0);
    r.cells[3] = make_cell(sc::Verdict::Unverified, sc::Skip::None, 1, quantize(unit(3), 1200));
    r.cells[4] = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, quantize(unit(4), sc::kNever));
    // The detail form: the limits, count and place the device keeps beside the worst value (a count 0 cell has none).
    r.cells[0].lo = quantize_limit(unit(0), -sc::kOpenLimit); r.cells[0].hi = quantize_limit(unit(0), 25000);
    r.cells[0].n = 12; r.cells[0].a = 2; r.cells[0].b = 3;
    r.cells[1].lo = quantize_limit(unit(1), 0); r.cells[1].hi = quantize_limit(unit(1), 25000);
    r.cells[1].n = 300; r.cells[1].a = 4; r.cells[1].b = 2;
    r.cells[3].lo = quantize_limit(unit(3), 0); r.cells[3].hi = quantize_limit(unit(3), 1000);
    r.cells[3].n = 7;
    // The PDO order (the last cell): AVS after PPS from an R3.2 source fails; the place is the object and the revision.
    r.cells[27] = make_cell(sc::Verdict::Fail, sc::Skip::None, 1, quantize(unit(27), sc::kOrdAvsPps));
    r.cells[27].lo = 0; r.cells[27].hi = 0; r.cells[27].n = 1; r.cells[27].a = 7; r.cells[27].b = 0x32;
    // The caps power rules (cells 28..31): AVS 15-20 V wants 5 A at PDO 7 (PDP 100 W from the SCEDB); PPS 9 V Prog barred with no SCE answer
    // (kCapsNoSce, the PDOs' PDP a bound), a note at every revision.
    r.cells[29] = make_cell(sc::Verdict::Fail, sc::Skip::None, 1, quantize(unit(29), 8));
    r.cells[29].lo = 100 | 0x100; r.cells[29].hi = 0; r.cells[29].n = 1; r.cells[29].a = 7; r.cells[29].b = 100;
    r.cells[30] = make_cell(sc::Verdict::Unverified, sc::Skip::None, 0, quantize(unit(30), 1 | sc::kCapsNoSce));
    r.cells[30].lo = 100; r.cells[30].hi = sc::kCapsNote; r.cells[30].n = 1; r.cells[30].a = 6; r.cells[30].b = 9;
    // The per-transition rows file: cell 1 (a us check) lists two fixed transitions, cell 20 a programmable pass.
    {
        std::array<std::uint16_t, kCells> counts{}; std::array<std::uint8_t, kCells> worst{};
        counts[1] = 2; worst[1] = 0; counts[20] = 1; worst[20] = 0;
        const Row rows[3] = {
            {1, kRowFail, 5000, 9000, 400, 150},                                           // fail: 40 ms, 15 ms past
            {1, 0, 9000, 15000, 120, -130},                                                // pass: 12 ms, inside
            {20, static_cast<std::uint8_t>(kRowFail | kRowProg | (2u << 2)), 3300, 11000, 77, 3}};   // pass window class 2, 3 steps over
        std::array<std::uint8_t, kRowsHdr + 3 * kRowBytes> rf{};
        rows_put_header(rf.data(), 0x01020304u, counts, worst);
        for (std::size_t i = 0; i < 3; ++i) row_encode(rows[i], rf.data() + kRowsHdr + i * kRowBytes);
        std::printf("rows ");
        for (auto b : rf) std::printf("%02x", b);
        std::printf("\nrowshdr %zu\n", kRowsHdr);
    }
    {   // Each range's own cells, the remote stream 0x0B [9]: PPS 5 (a band failure), EPR AVS 9 (passes); the grid split PPS only.
        Apdos a;
        a.add(sc::Check::PpsBand, {300000, 0, 0, 275000, std::uint8_t(5 | 1u << 4), 50});
        a.add(sc::Check::PpsAccuracy, {9180, 0, 8800, 9200, std::uint8_t(5 | 1u << 4), 92});
        a.add(sc::Check::PpsStatus, {0, 0, 0, 0, std::uint8_t(5 | 3u << 4), 0});   // a clean PPS_Status: its bits, as words
        a.add(sc::Check::AvsAccuracy, {15200, 0, 14700, 15300, std::uint8_t(9 | 2u << 4), 150});
        std::printf("ranges ");
        for (std::size_t i = 0; i < apdo_stream_size(a); ++i) std::printf("%02x", apdo_stream_byte(a, i, split_bits({true, false})));
        std::printf("\n");
    }
    std::array<std::uint8_t, kWireBytes> w{};
    to_wire(r, w);
    std::array<std::uint8_t, kDetailBytes> dw{};
    to_detail_wire(r, dw);
    std::array<std::uint8_t, kDetailTailBytes> dt{};
    to_detail_tail_wire(r, dt);
    std::printf("wire ");
    for (auto b : w) std::printf("%02x", b);
    std::printf("\ndetail ");   // the head (0x0B [7]) and the tail ([11]), as the remote read joins them
    for (auto b : dw) std::printf("%02x", b);
    for (auto b : dt) std::printf("%02x", b);
    std::printf("\ndetailsize %zu\nheadsize %zu\nsize %zu\norder", kDetailBytes + kDetailTailBytes, kDetailBytes, kWireBytes);
    for (std::size_t i = 0; i < kCells; ++i) std::printf(" %s", d(sc::kDefs[static_cast<std::size_t>(kOrder[i])].key));
    std::printf("\nsteps %d %d %d\nunseen %d\n", int(unit_step(sc::Unit::Us)), int(unit_step(sc::Unit::Mv)),
                int(unit_step(sc::Unit::Ms)), int(kUnseen));
}
"""


def build_and_run(src, tag):
    with tempfile.TemporaryDirectory() as d:
        cpp = Path(d) / f"{tag}.cpp"
        exe = Path(d) / tag
        cpp.write_text(src)
        subprocess.run(["g++", "-std=c++23", "-DK2_PDSPEC=1", "-DK2_SPECROWS=1", "-I", str(ROOT / "include"), str(cpp), str(ROOT / "src/core/strpack.cpp"), "-o", str(exe)], check=True,
                       capture_output=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout


_dump = {}


def fw_dump():
    if not _dump:
        for line in build_and_run(DUMP_CPP, "section").splitlines():
            k, v = line.split(" ", 1)
            _dump.setdefault(k, []).append(v)
    return _dump


@unittest.skipUnless(HAVE_GXX, "needs a host g++")
class Decode(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fw = fw_dump()
        cls.blob = bytes.fromhex(cls.fw["wire"][0])
        cls.detail = bytes.fromhex(cls.fw["detail"][0])
        cls.sec = pb.decode_section(cls.blob)
        cls.full = pb.decode_section(cls.blob, cls.detail)

    def test_tables_match_the_firmware(self):
        t = pb.section_tables()
        self.assertEqual(t["wire_bytes"], int(self.fw["size"][0]))
        self.assertEqual(t["detail_bytes"], int(self.fw["detailsize"][0]))
        self.assertEqual(t["detail_head_bytes"], int(self.fw["headsize"][0]))
        self.assertEqual([c["key"] for c in t["cells"]], self.fw["order"][0].split())
        self.assertEqual((len(t["cells"]), t["cells_v1"], t["cells_v2"]), (32, 27, 28))
        self.assertEqual((t["steps"]["us"], t["steps"]["mv"], t["steps"]["ms"]), tuple(int(x) for x in self.fw["steps"][0].split()))
        self.assertEqual(t["unseen"], int(self.fw["unseen"][0]))

    def test_the_ranges_read_back_what_the_firmware_wrote(self):
        raw = bytes.fromhex(self.fw["ranges"][0])
        g = pb.decode_ranges(raw)
        self.assertEqual(g["split"], {"pps": True, "avs": False})
        p, a = g["ranges"]
        self.assertEqual((p["pos"], p["kind"], p["tone"], p["word"]), (5, "pps", "fail", "timing"))
        self.assertEqual((a["pos"], a["kind"], a["tone"], a["word"]), (9, "avs", "pass", "spec"))
        self.assertEqual((len(p["cells"]), len(a["cells"])), (11, 8))   # the AVS kind has no status checks and no settle
        band = next(c for c in p["cells"] if c["key"] == "pps_band")
        self.assertEqual((band["verdict"], band["fails"], band["value"], band["count"], band["limit"]), ("fail", 1, 300000, 1, [0, 275000]))
        idle = next(c for c in p["cells"] if c["key"] == "pps_status_time")
        self.assertEqual((idle["verdict"], idle["value"], idle["count"]), ("pending", None, 0))
        status = next(c for c in p["cells"] if c["key"] == "pps_status")
        self.assertEqual((status["verdict"], status["value_text"]), ("pass", "clean"))
        self.assertEqual(pb.decode_ranges(b""), {"split": {"pps": False, "avs": False}, "ranges": []})
        for bad in (raw[:-1], bytes([raw[0] | 0x40]) + raw[1:]):
            with self.assertRaises(ValueError):
                pb.decode_ranges(bad)

    def test_header(self):
        s = self.sec
        self.assertEqual((s["end"], s["unconfirmed"], len(s["cells"])), ("done", True, 32))
        self.assertEqual([c["key"] for c in s["cells"]], self.fw["order"][0].split())
        self.assertEqual(s["tally"], {"pass": 2, "fail": 3, "skip": 1, "unverified": 2, "pending": 24})

    def test_the_pdo_order_cell_reads_as_words(self):
        o = self.full["cells"][27]
        self.assertEqual((o["key"], o["verdict"], o["value_text"]), ("pdo_order", "fail", "AVS after PPS"))
        self.assertEqual((o["count"], o["limit_text"], o["at_text"]), (1, "spec order", "PDO 7, rev 3.2"))

    def test_the_caps_rule_cells_read_as_words(self):
        f, n = self.full["cells"][29], self.full["cells"][30]
        self.assertEqual((f["key"], f["verdict"], f["value_text"]), ("pdp_avs", "fail", "15-20V want 5A"))
        self.assertEqual((f["count"], f["limit_text"], f["at_text"]), (1, "PDP 100W, ext", "PDO 7"))
        self.assertEqual((n["key"], n["verdict"], n["value_text"]), ("pdp_pps", "unverified", "9V Prog barred"))
        self.assertEqual((n["limit_text"], n["at_text"]), ("PDP 100W, PDOs", "PDO 6"))
        self.assertEqual(self.sec["cells"][29]["value_text"], "15-20V want ?A")   # no detail: the want is not known

    def test_a_record_from_before_the_caps_rules_still_decodes(self):
        t = pb.section_tables()
        old = pb.decode_section(self.blob[:t["wire_bytes_v2"]], self.detail[:t["detail_head_bytes"]])
        self.assertEqual(len(old["cells"]), 32)
        self.assertEqual(old["cells"][:28], self.full["cells"][:28])
        self.assertEqual({(c["verdict"], c["skip"], c["count"]) for c in old["cells"][28:]}, {("skip", "no data", 0)})
        # a head-only detail beside a full section (firmware before the tail read): the caps cells keep no detail
        head = pb.decode_section(self.blob, self.detail[:t["detail_head_bytes"]])
        self.assertEqual((head["cells"][29]["verdict"], head["cells"][29]["count"]), ("fail", 0))

    def test_a_record_from_before_the_pdo_order_still_decodes(self):
        t = pb.section_tables()
        old = pb.decode_section(self.blob[:t["wire_bytes_v1"]], self.detail[:t["detail_bytes_v1"]])
        self.assertEqual(len(old["cells"]), 32)
        self.assertEqual(old["cells"][:27], self.full["cells"][:27])
        self.assertEqual((old["cells"][27]["verdict"], old["cells"][27]["skip"], old["cells"][27]["count"]), ("skip", "no data", 0))

    def test_cells(self):
        c = self.sec["cells"]
        self.assertEqual((c[0]["verdict"], c[0]["fails"], c[0]["skip"]), ("pass", 0, None))
        self.assertEqual((c[1]["verdict"], c[1]["fails"]), ("fail", 3))
        self.assertEqual((c[2]["verdict"], c[2]["skip"], c[2]["value"]), ("skip", "no PPS", None))
        self.assertEqual((c[3]["verdict"], c[3]["fails"]), ("unverified", 1))
        self.assertEqual(c[5]["verdict"], "pending")
        self.assertIsNone(c[5]["value"])
        # accept_time is a us check: 2500 us quantized to 0.1 ms, read back as 2.5 ms
        self.assertEqual(c[0]["unit"], "us")
        self.assertEqual(c[0]["value"], 2500)
        self.assertEqual(c[0]["value_text"], "2.5 ms")
        self.assertEqual(c[1]["value_text"], "40.0 ms")
        # the event that never came
        self.assertEqual((c[4]["value"], c[4]["value_text"]), (pb.NEVER, "not seen"))

    def test_the_shared_fixture_is_current(self):
        # tests/fixtures/ct_spec_section.json is read by the web tests too: the firmware's bytes and this decoder's reading of them
        fx = json.loads((ROOT / "tests" / "fixtures" / "ct_spec_section.json").read_text())
        self.assertEqual(fx["wire"], self.fw["wire"][0])
        self.assertEqual(fx["decoded"], self.sec)
        self.assertEqual(fx["detail"], self.fw["detail"][0])
        self.assertEqual(fx["decoded_detail"], self.full)
        self.assertEqual(fx["ranges"], self.fw["ranges"][0])                    # the remote stream 0x0B [9] (each range's cells)
        self.assertEqual(fx["decoded_ranges"], pb.decode_ranges(bytes.fromhex(self.fw["ranges"][0])))

    def test_the_detail_form_gives_limit_count_and_place(self):
        c = self.full["cells"]
        # accept_time: a one-sided max 25 ms judged 12 times, the worst between PDO 2 and 3
        self.assertEqual((c[0]["count"], c[0]["limit_text"], c[0]["limit"], c[0]["at_text"]), (12, "<= 25.0 ms", [-pb.OPEN, 25000], "PDO 2 to 3"))
        self.assertEqual((c[1]["count"], c[1]["limit_text"]), (300, "<= 25.0 ms"))
        # ps_rdy_early (mV, a max) keeps a limit and its count; nothing for a pending or skipped cell
        self.assertEqual((c[3]["count"], c[3]["limit_text"]), (7, "<= 1.000 V"))
        self.assertEqual((c[2]["count"], c[2]["limit_text"], c[2]["at_text"]), (0, None, None))
        self.assertEqual((c[5]["count"], c[5]["limit_text"]), (0, None))
        self.assertTrue(self.full["detailed"])
        self.assertFalse(self.sec["detailed"])
        self.assertNotIn("count", self.sec["cells"][0])   # the first form alone adds no detail keys

    def test_a_measured_cell_with_no_count_has_no_detail(self):
        # a section restored from a journal written before the detail record: counts 0, the cells show nothing kept
        blank = pb.decode_section(self.blob, bytes(pb.section_tables()["detail_bytes"]))
        self.assertTrue(all(c["limit_text"] is None for c in blank["cells"]))
        self.assertFalse(blank["detailed"])

    def test_a_wrong_detail_size_is_rejected(self):
        with self.assertRaises(ValueError):
            pb.decode_section(self.blob, self.detail[:-1])

    def test_bad_blobs(self):
        with self.assertRaises(ValueError):
            pb.decode_section(self.blob[:-1])
        bad = bytearray(self.blob)
        bad[0] = 9   # an End past the last one
        with self.assertRaises(ValueError):
            pb.decode_section(bytes(bad))

    def test_why_text(self):
        w = bytearray(self.blob)
        w[0], w[1] = 3, 1   # Fault, a pdspec::Stop
        s = pb.decode_section(bytes(w))
        self.assertEqual(s["end"], "fault")
        self.assertEqual(s["why"], pb.load_tables()["stops"][1])


def wire_chunks(blob, run_id, total=None):
    """The 0x0B [6, off] (or [7, off]) replies the firmware gives: run_id u32, total u8, off u8, n u8, data (48 bytes a chunk)."""
    total = len(blob) if total is None else total
    out = []
    for off in range(0, max(total, 1), 48):
        data = blob[off:off + 48] if total else b""
        out.append(struct.pack("<IBBB", run_id, total, off, len(data)) + data)
    return out


def detail_chunks(detail, run_id):
    """The detail as the firmware serves it: the head (0x0B [7, off], kCellsV2 cells), then the tail ([11, off], the cells past it)."""
    head = pb.section_tables()["detail_head_bytes"]
    return wire_chunks(detail[:head], run_id) + wire_chunks(detail[head:], run_id)


def rows_chunks(blob, run_id, total=None):
    """The 0x0B [8, off16] replies the firmware gives: run_id u32, total u16, off u16, n u8, data (48 bytes a chunk)."""
    total = len(blob) if total is None else total
    out = []
    for off in range(0, max(total, 1), 48):
        data = blob[off:off + 48] if total else b""
        out.append(struct.pack("<IHHB", run_id, total, off, len(data)) + data)
    return out


class Link:
    def __init__(self, payloads):
        self.payloads, self.sent = list(payloads), []

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, payload))
        p = self.payloads.pop(0)
        if isinstance(p, Exception):
            raise p
        return kr.Response(cmd, len(self.sent), 0, p)


@unittest.skipUnless(HAVE_GXX, "needs a host g++")
class Read(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.blob = bytes.fromhex(fw_dump()["wire"][0])
        cls.detail = bytes.fromhex(fw_dump()["detail"][0])
        cls.rows = bytes.fromhex(fw_dump()["rows"][0])
        cls.ranges = bytes.fromhex(fw_dump()["ranges"][0])

    def test_chunked_read_and_exact_requests(self):
        link = Link(wire_chunks(self.blob, 0x01020304) + detail_chunks(self.detail, 0x01020304) + rows_chunks(self.rows, 0x01020304) +
                    rows_chunks(b"", 0x01020304, total=0))
        sec = kr.read_charger_spec(link, 0x01020304)
        self.assertEqual(link.sent, [(0x0B, bytes([6, 0])), (0x0B, bytes([6, 48])), (0x0B, bytes([6, 96])),
                                     (0x0B, bytes([7, 0])), (0x0B, bytes([7, 48])), (0x0B, bytes([7, 96])), (0x0B, bytes([7, 144])),
                                     (0x0B, bytes([7, 192])), (0x0B, bytes([11, 0])),
                                     (0x0B, bytes([8, 0, 0])), (0x0B, bytes([8, 48, 0])), (0x0B, bytes([8, 96, 0])),
                                     (0x0B, bytes([9, 0, 0]))])
        base = pb.decode_section(self.blob, self.detail)
        self.assertEqual(sec["cells"][1]["count"], 300)
        # the rows ride on the cells that list them, and nothing else changes
        self.assertEqual([c["key"] for c in sec["cells"] if "rows" in c], [sec["cells"][1]["key"], sec["cells"][20]["key"]])
        for c, b in zip(sec["cells"], base["cells"]):
            c = {k: v for k, v in c.items() if k not in ("rows", "worst_row")}
            self.assertEqual(c, b)
        self.assertEqual(len(sec["cells"][1]["rows"]), 2)
        self.assertEqual(sec["cells"][1]["worst_row"], 0)

    def test_the_rows_read_back_what_the_firmware_wrote(self):
        got = pb.decode_rows(self.rows, 0x01020304)["cells"]
        keys = [c["key"] for c in pb.section_tables()["cells"]]
        r = got[keys[1]]["rows"]
        self.assertEqual((r[0]["from_mv"], r[0]["to_mv"], r[0]["fail"], r[0]["value"], r[0]["value_text"], r[0]["margin"]),
                         (5000, 9000, True, 40000, "40.0 ms", 15000))
        self.assertEqual((r[1]["fail"], r[1]["value"], r[1]["margin"]), (False, 12000, -13000))
        self.assertEqual(pb.row_name(r[0]), "5->9V")
        p = got[keys[20]]["rows"][0]
        self.assertEqual((p["min_mv"], p["max_mv"], p["step_class"], p["failing_steps"], p["fail"]), (3300, 11000, 2, 3, True))
        self.assertEqual(pb.row_name(p), "3.3-11V class 2")
        self.assertEqual(got[keys[0]], {"worst": None, "rows": []})
        with self.assertRaises(ValueError):
            pb.decode_rows(self.rows, 7)                    # another run
        with self.assertRaises(ValueError):
            pb.decode_rows(self.rows[:-1], 0x01020304)      # a file its counts do not fill
        with self.assertRaises(ValueError):
            pb.decode_rows(b"XXXX" + self.rows[4:], 0x01020304)

    def test_each_range_rides_on_the_section_with_the_grid_split(self):
        link = Link(wire_chunks(self.blob, 5) + detail_chunks(self.detail, 5) + rows_chunks(b"", 5, total=0) + rows_chunks(self.ranges, 5))
        sec = kr.read_charger_spec(link, 5)
        self.assertEqual([p for _, p in link.sent if p[0] == 9], [struct.pack("<BH", 9, off) for off in range(0, len(self.ranges), 48)])
        self.assertEqual(sec["split"], {"pps": True, "avs": False})
        self.assertEqual([r["pos"] for r in sec["ranges"]], [5, 9])
        self.assertEqual({k: v for k, v in sec.items() if k not in ("ranges", "split")}, pb.decode_section(self.blob, self.detail))
        link = Link(wire_chunks(self.blob, 5) + detail_chunks(self.detail, 5) + rows_chunks(b"", 5, total=0) + rows_chunks(self.ranges, 6))
        with self.assertRaises(kr.ResultsChanged):
            kr.read_charger_spec(link, 5)

    def test_firmware_without_the_rows_form_gives_the_cells_without_them(self):
        link = Link(wire_chunks(self.blob, 5) + detail_chunks(self.detail, 5) + [kr.RemoteError(kr.STATUS_BAD_LENGTH, 0x0B)] * 2)
        sec = kr.read_charger_spec(link, 5)
        self.assertEqual(sec, pb.decode_section(self.blob, self.detail))

    def test_firmware_without_the_detail_tail_keeps_the_head(self):
        head = pb.section_tables()["detail_head_bytes"]
        link = Link(wire_chunks(self.blob, 5) + wire_chunks(self.detail[:head], 5) + [kr.RemoteError(kr.STATUS_BAD_LENGTH, 0x0B)] * 3)
        sec = kr.read_charger_spec(link, 5)
        self.assertEqual(sec, pb.decode_section(self.blob, self.detail[:head]))
        self.assertEqual(link.sent[-3], (0x0B, bytes([11, 0])))

    def test_a_run_that_moves_during_the_rows_read_is_a_changed_result(self):
        link = Link(wire_chunks(self.blob, 5) + detail_chunks(self.detail, 5) + rows_chunks(self.rows, 6))
        with self.assertRaises(kr.ResultsChanged):
            kr.read_charger_spec(link, 5)

    def test_firmware_without_the_detail_form_gives_the_section_alone(self):
        link = Link(wire_chunks(self.blob, 5) + [kr.RemoteError(kr.STATUS_BAD_LENGTH, 0x0B)] + rows_chunks(b"", 5, total=0) +
                    [kr.RemoteError(kr.STATUS_BAD_LENGTH, 0x0B)])
        sec = kr.read_charger_spec(link, 5)
        self.assertEqual(sec, pb.decode_section(self.blob))
        self.assertEqual(link.sent[-3], (0x0B, bytes([7, 0])))
        self.assertEqual(link.sent[-2], (0x0B, bytes([8, 0, 0])))
        self.assertEqual(link.sent[-1], (0x0B, bytes([9, 0, 0])))   # firmware before the ranges: the merged section alone

    def test_a_run_that_moves_during_the_detail_read_is_a_changed_result(self):
        link = Link(wire_chunks(self.blob, 5) + detail_chunks(self.detail, 6) + rows_chunks(b"", 5, total=0))
        with self.assertRaises(kr.ResultsChanged):
            kr.read_charger_spec(link, 5)

    def test_no_section_is_none(self):
        link = Link(wire_chunks(b"", 7, total=0))
        self.assertIsNone(kr.read_charger_spec(link, 7))   # nothing asked for the detail either
        self.assertEqual(link.sent, [(0x0B, bytes([6, 0]))])

    def test_a_moved_run_is_a_changed_result(self):
        link = Link(wire_chunks(self.blob, 8))
        with self.assertRaises(kr.ResultsChanged):
            kr.read_charger_spec(link, 7)

    def test_a_stuck_chunk_is_a_frame_error(self):
        link = Link([struct.pack("<IBBB", 7, 111, 0, 0)])
        with self.assertRaises(kr.FrameError):
            kr.read_charger_spec(link, 7)


def deep_meta():
    meta = bytearray(HEADER2)
    meta[11] = 1; meta[12] = 0     # total 1, current 0
    meta[18] |= 0x20               # run_mask bits 28..29 = 2: the run in hand ran at Deep
    return bytes(meta)


@unittest.skipUnless(HAVE_GXX, "needs a host g++")
class Export(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.blob = bytes.fromhex(fw_dump()["wire"][0])
        cls.detail = bytes.fromhex(fw_dump()["detail"][0])

    def args(self, *args):
        return kr.build_parser().parse_args(["charger-test", *args])

    def test_a_deep_export_carries_the_spec_section(self):
        meta = deep_meta()
        run_id = int.from_bytes(meta[1:5], "little")
        link = Link([meta, page(meta, 0, [ROW0]), meta, *wire_chunks(self.blob, run_id), *detail_chunks(self.detail, run_id),
                     *rows_chunks(b"", run_id, total=0), *rows_chunks(b"", run_id, total=0)])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual(r["selection"]["run_level"], "deep")
        self.assertEqual([p for _, p in link.sent[3:]], [bytes([6, 0]), bytes([6, 48]), bytes([6, 96]), bytes([7, 0]), bytes([7, 48]),
                                                         bytes([7, 96]), bytes([7, 144]), bytes([7, 192]), bytes([11, 0]), bytes([8, 0, 0]),
                                                         bytes([9, 0, 0])])
        self.assertEqual(r["spec"], pb.decode_section(self.blob, self.detail))
        text = kr._render("charger-test", dict(r, _summary=True))
        self.assertIn("PD spec", text)

    def test_a_deep_export_carries_the_rows_and_the_json_stays_plain(self):
        meta = deep_meta()
        run_id = int.from_bytes(meta[1:5], "little")
        rows = fw_dump()["rows"][0]
        rb = bytearray(bytes.fromhex(rows))
        rb[4:8] = run_id.to_bytes(4, "little")
        link = Link([meta, page(meta, 0, [ROW0]), meta, *wire_chunks(self.blob, run_id), *detail_chunks(self.detail, run_id),
                     *rows_chunks(bytes(rb), run_id), *rows_chunks(b"", run_id, total=0)])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual(len(r["spec"]["cells"][1]["rows"]), 2)
        json.dumps(r)   # keys only added: the card stays JSON
        self.assertIn("5->9V", "\n".join(charger_summary._spec_lines(r["spec"])))

    def test_a_medium_export_does_not_ask(self):
        meta = bytes(HEADER2[:11]) + bytes([1, 0]) + bytes(HEADER2[13:])
        link = Link([meta, page(meta, 0, [ROW0]), meta])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertEqual(len(link.sent), 3)
        self.assertNotIn("spec", r)

    def test_a_deep_export_without_the_command_stands(self):
        meta = deep_meta()
        link = Link([meta, page(meta, 0, [ROW0]), meta, kr.RemoteError(kr.STATUS_BAD_LENGTH, 0x0B)])
        r = kr.cmd_charger_test(link, self.args("results"))
        self.assertNotIn("spec", r)


@unittest.skipUnless(HAVE_GXX, "needs a host g++")
class Summary(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sec = pb.decode_section(bytes.fromhex(fw_dump()["wire"][0]))
        cls.full = pb.decode_section(bytes.fromhex(fw_dump()["wire"][0]), bytes.fromhex(fw_dump()["detail"][0]))

    def lines(self, sec):
        return charger_summary._spec_lines(sec)

    def test_none_is_nothing(self):
        self.assertEqual(self.lines(None), [])

    def test_header_failures_and_unverified(self):
        text = "\n".join(self.lines(self.sec))
        self.assertIn("PD spec: 2 pass, 3 fail, 1 skip, 2 unverified", text)
        self.assertIn("PDO order: FAIL, AVS after PPS\n", text)
        self.assertIn("PDO order: FAIL, AVS after PPS at PDO 7, rev 3.2", "\n".join(self.lines(self.full)))
        self.assertIn("AVS per PDP: FAIL, 15-20V want 5A at PDO 7", "\n".join(self.lines(self.full)))
        self.assertIn("PPS per PDP: note, 9V Prog barred at PDO 6 (no SCE answer: the PDP of the PDOs is a bound)", "\n".join(self.lines(self.full)))
        self.assertIn("return to 5 V was not confirmed", text)
        fail = pb.section_tables()["cells"][1]["label"]
        self.assertIn(f"{fail}: FAIL", text)
        self.assertIn("40.0 ms", text)
        self.assertIn("no PPS", text)

    def test_the_limit_and_count_join_the_failure_line_when_the_device_kept_them(self):
        text = "\n".join(self.lines(self.full))
        fail = pb.section_tables()["cells"][1]["label"]
        self.assertIn(f"{fail}: FAIL, worst 40.0 ms, 3 over (limit <= 25.0 ms, 300 measured)", text)
        self.assertNotIn("(limit", "\n".join(self.lines(self.sec)))   # a journal from before the detail: the line as it was

    def test_each_range_has_its_word_and_the_split_blocks_leave(self):
        rg = pb.decode_ranges(bytes.fromhex(fw_dump()["ranges"][0]))
        pps_keys = pb.split_keys({"pps": True})
        cells = [dict(c) for c in self.full["cells"]]
        k = next(i for i, c in enumerate(cells) if c["key"] in pps_keys)
        cells[k].update(verdict="fail", fails=2, value_text="1.00 V")   # a merged PPS failure: the range lines carry it now
        sec = dict(self.full, cells=cells, ranges=rg["ranges"], split=rg["split"])
        text = "\n".join(self.lines(sec))
        self.assertNotIn(f"{cells[k]['label']}: FAIL, worst 1.00 V", text)
        self.assertIn(f"{cells[k]['label']}: FAIL, worst 1.00 V", "\n".join(self.lines(dict(sec, split={"pps": False, "avs": False}))))
        self.assertIn("PPS range, PDO #5: timing", text)
        self.assertIn("AVS range, PDO #9: spec", text)
        band = next(c for c in rg["ranges"][0]["cells"] if c["key"] == "pps_band")
        self.assertIn(f"    - {band['label']}: FAIL, worst {band['value_text']}, 1 over (limit {band['limit_text']}, 1 measured)", text)

    def test_an_ended_early_stage_says_why(self):
        sec = dict(self.sec, end="cancelled", why="user stop")
        self.assertIn("cancelled", "\n".join(self.lines(sec)))


if __name__ == "__main__":
    unittest.main()
