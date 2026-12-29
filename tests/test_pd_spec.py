# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for the PD Spec Check tool side: the result blob decoder (tools/pdspec_blob.py), `k2_remote pd-spec`
(CMD_PD_SPEC 0x5A) and tools/pd_spec.py.

The decoder is checked against the firmware's own bytes: a small host program built from include/k2/pdspec/result.hpp fills the
aggregates, timers and records, streams the blob through the firmware's BlobReader, and the decoder must read back exactly what was put
in. The name tables of k2_remote are checked against the ones parsed from the firmware headers."""
import contextlib
import functools
import io
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
import os
os.environ.setdefault("K2_DEVICE", "any")   # the tools must not scan the real USB bus (tools/k2_select.py)
sys.path.insert(0, str(ROOT / "tools"))

import k2_remote as kr
import pd_spec
import pdspec_blob as pb

HAVE_GXX = shutil.which("g++") is not None


class ScoreRule(unittest.TestCase):
    """The score rule's shared vectors (tests/fixtures/pdspec/score_vectors.tsv: the firmware's and the web's twins read them too)."""

    def test_vectors(self):
        rows = [l.split() for l in (Path(__file__).parent / "fixtures" / "pdspec" / "score_vectors.tsv").read_text().splitlines() if l and l[0] != "#"]
        self.assertGreaterEqual(len(rows), 30)
        total = {"A": 0, "B": 0}
        for run, key, weight, n, fails, want in rows:
            d = {"key": key, "weight": int(weight), "inferred": False}
            self.assertEqual(pb.check_penalty(d, int(n), int(fails), marginal=run == "m"), int(want), (run, key, n, fails))
            if run in total:
                total[run] += int(want)
        self.assertEqual(total, {"A": 36, "B": 35})

    def test_an_inferred_limit_adds_nothing_and_a_marginal_one_weighs_one(self):
        self.assertEqual(pb.check_penalty({"weight": 1, "inferred": True}, 990, 544), 0)
        d = {"weight": 2, "inferred": False}
        self.assertEqual(pb.check_penalty(d, 600, 300, marginal=True), 10)
        self.assertEqual(pb.check_penalty(d, 600, 255, marginal=True, saturated=True), 10)   # x10 whatever the true count
        self.assertIsNone(pb.check_penalty(d, 1000, 255, marginal=True, saturated=True))    # x5 at 255, x10 from 330


DUMP_CPP = r"""
#include <array>
#include <cstdio>
#include "k2/pdspec/engine.hpp"
#include "k2/pdspec/result.hpp"
using namespace k2::pdspec;
int main() {
    std::array<Agg, kChecks> agg{};
    for (auto &a : agg) a.skip = Skip::NotSelected;
    // Accept: two passing measurements, the slower one is the worst (closest to the limit)
    agg[std::size_t(Check::AcceptTime)].skip = Skip::None;
    agg[std::size_t(Check::AcceptTime)].add(Kind::Max, Meas{9000, 0, 0, 30000, 1, 2});
    agg[std::size_t(Check::AcceptTime)].add(Kind::Max, Meas{12500, 0, 0, 30000, 2, 3});
    // PS_RDY early: one down-step with VBUS 350 mV above the new level's band at PS_RDY
    agg[std::size_t(Check::PsRdyEarly)].skip = Skip::None;
    agg[std::size_t(Check::PsRdyEarly)].add(Kind::Max, Meas{9800, 0, 0, 9450, 3, 2});
    agg[std::size_t(Check::PsRdyEarly)].add(Kind::Max, Meas{5100, 0, 0, 5250, 2, 1});
    // a Range check failing low, and a skip with its reason
    agg[std::size_t(Check::HrRecover)].skip = Skip::None;
    agg[std::size_t(Check::HrRecover)].add(Kind::Range, Meas{500, 0, 660, 1000, 0, 0});
    agg[std::size_t(Check::PpsKeepAlive)].skip = Skip::NoPps;
    // an up-step's overshoot: a Range with the low side open
    agg[std::size_t(Check::PpsSettle)].skip = Skip::None;   // an inferred limit: over it, but unverified (no penalty)
    agg[std::size_t(Check::PpsSettle)].add(Kind::Max, Meas{40000, 0, 0, 25000, 0x05, 50});
    // a programmable check: where = APDO 5, class 2 (500 mV), down (a = 5 | 2 << 4 | 0x80), to 5.0 V (b = 50)
    agg[std::size_t(Check::PpsBand)].skip = Skip::None;
    agg[std::size_t(Check::PpsBand)].add(Kind::Max, Meas{3700, 0, 0, 275000, 0xA5, 50});
    agg[std::size_t(Check::Overshoot)].skip = Skip::None;
    agg[std::size_t(Check::Overshoot)].add(Kind::Range, Meas{21300, 0, -kOpenLimit, 21500, 2, 3});
    agg[std::size_t(Check::PdoOrder)].skip = Skip::None;   // AVS after PPS from an R3.1 source: a note (passes under hi 1, unverified)
    agg[std::size_t(Check::PdoOrder)].add(Kind::Max, Meas{kOrdAvsPps, 0, 0, kOrdAvsPps, 7, 0x31});
    agg[std::size_t(Check::PdpAvs)].skip = Skip::None;   // AVS 15-20 V wants 5 A (100 x 50 mA) at PDO 7; PDP 100 W from the SCEDB
    agg[std::size_t(Check::PdpAvs)].add(Kind::Max, Meas{8, 0, 100 | 0x100, 0, 7, 100});
    BlobHead h;
    h.families = kFamNew | kFamFixed | kFamPps | kFamAvs | kFamCaps; h.cable = Cable{kCableEpr, 5000, 50000}; h.rev = 0x32; h.notes = 1;
    h.state = 2; h.stop = 1; h.n_trans = 1; h.n_pass = 2;
    h.score = score(agg); h.elapsed_s = 321; h.flags = 1; h.caps_note = CapsNote::PpsNoAvs; h.opts = kOptFull20;
    Timers t;
    t.pps_ka_ms = 14100; t.hr_from_mv = 9000; t.hr_off_ms = 420; t.hr_dark_ms = 500; t.hr_on_ms = 290; t.det_from_mv = 5000;
    t.det_off_ms = 120; t.poll_gap_ms = 3; t.stall_ms = 42; t.stall_stage = 5; t.suspect = 3;
    std::array<TransRec, 1> tr{};
    tr[0].from = 1; tr[0].to = 2; tr[0].flags = kTrEpr | kTrLiveBand; tr[0].accept_100us = 123; tr[0].psrdy_ms = 180;
    tr[0].start_ms = 30; tr[0].band_ms = 150; tr[0].psrdy_mv = 8950; tr[0].peak_mv = 9100; tr[0].final_mv = 9010; tr[0].gap_ms = 2;
    std::array<PassRec, 2> pp{};
    pp[0].pos = 5; pp[0].cls = 2; pp[0].steps = 770; pp[0].lo_mv = 3300; pp[0].hi_mv = 11000; pp[0].band_100us = 37;
    pp[0].psrdy_100us = 1200; pp[0].worst_err_mv = -45; pp[0].min_delta_mv = -2; pp[0].over_mv = 25; pp[0].out_100us = 4;
    pp[0].mono_fails = 1; pp[0].status = kPsOmf; pp[0].track = 1;
    pp[1].pos = 6; pp[1].cls = 3 | kPassAvs; pp[1].steps = 2; pp[1].lo_mv = 9000; pp[1].hi_mv = 15000;
    const BlobReader r(h, agg, t, tr, pp);
    std::array<std::uint8_t, 48> b{};
    for (std::size_t off = 0; off < r.size();) {
        const std::size_t n = r.read(off, std::span<std::uint8_t>(b));
        if (!n) break;
        for (std::size_t k = 0; k < n; k++) std::printf("%02x", b[k]);
        off += n;
    }
    std::printf("\n%u\n", unsigned(h.score));
    // the same run stopped by a changed source list: a PPS PDO swapped for an AVS one at item 3 of 8 (Transitions), 12.5 s in
    CapsChange c;
    c.why = ChgWhy::Voltage; c.pos = 3; c.family = std::uint8_t(0); c.item = 2; c.items = 8; c.at_ms = 12500;
    c.old_raw[0] = 0x0001912C; c.old_raw[1] = 0x0002D12C; c.old_raw[2] = 0xC8DC213C;
    c.new_raw[0] = 0x0001912C; c.new_raw[1] = 0x0002D12C; c.new_raw[2] = 0x0004B12C; c.new_raw[3] = 0x9F40B4C8;
    h.stop = std::uint8_t(Stop::CapsChanged);
    const BlobReader rc(h, agg, t, tr, pp, &c);
    for (std::size_t off = 0; off < rc.size();) {
        const std::size_t n = rc.read(off, std::span<std::uint8_t>(b));
        if (!n) break;
        for (std::size_t k = 0; k < n; k++) std::printf("%02x", b[k]);
        off += n;
    }
    std::printf("\n");
}
"""

NAMES_CPP = r"""
#include <cstdio>
#include "k2/core/strpack.hpp"
#include "k2/pdspec/engine.hpp"
using namespace k2::pdspec;
static const char* d(const char* s) {   // the names are K2_P-packed: print them as the device shows them
    static char b[4][96];
    static unsigned i;
    char* o = b[i++ & 3];
    k2::strpack::decode(s, o, sizeof b[0]);
    return o;
}
int main() {
    for (std::size_t i = 0; i < kChecks; i++) {
        char key[4];
        key_text(Check(i), key);
        std::printf("check %s|%s|%u|%d|%s\n", d(kDefs[i].key), d(kDefs[i].label), unsigned(kDefs[i].weight), int(kDefs[i].inferred), key);
    }
    for (const Check c : kByKey) std::printf("bykey %s\n", d(def(c).key));
    for (int i = 0; i <= int(kSkipLast); i++) std::printf("skip %s\n", d(skip_name(Skip(i))));
    for (int i = 0; i <= int(CapsNote::AvsOnly); i++) std::printf("note %s\n", d(caps_note_name(CapsNote(i))));
    for (int k = 0; k < 2; k++)
        for (int c = 0; c < 3; c++) std::printf("step %d\n", int(step_mv(k ? ProgKind::Avs : ProgKind::Pps, std::uint8_t(c))));
    for (int i = 0; i <= int(Stop::CapsChanged); i++) std::printf("stop %s\n", d(stop_name(Stop(i))));
    for (int i = 0; i <= int(ChgWhy::Churn); i++) std::printf("chg %s\n", d(chg_name(ChgWhy(i))));
    for (int i = 0; i <= int(k2::pd::CapsFault::BadRange); i++) std::printf("fault %s\n", d(k2::pd::caps_fault_name(k2::pd::CapsFault(i))));
    for (int i = 0; i <= int(StartResult::NoCable); i++) std::printf("start %s\n", d(start_name(StartResult(i))));
    for (int i = 0; i < int(Family::Count); i++) std::printf("family %s\n", d(family_name(Family(i))));
    std::printf("const %ld %ld %u\n", long(kNever), long(kOpenLimit), unsigned(kBlobHeader));
    std::printf("fam %u %u %u\n", unsigned(kFamAll), unsigned(kFamNew), unsigned(kFamCaps));
    for (int i = 0; i <= int(kCableRefused); i++) std::printf("cable %d\n", i);
}
"""


@functools.cache   # tests/test_charger_export.py uses the dump too, in the same process (tools/py_tests.py JOIN)
def build_and_run(src, tag):
    with tempfile.TemporaryDirectory() as d:
        cpp = Path(d) / f"{tag}.cpp"
        exe = Path(d) / tag
        cpp.write_text(src)
        subprocess.run(["g++", "-std=c++23", "-I", str(ROOT / "include"), str(cpp), str(ROOT / "src/core/strpack.cpp"), "-o",
                        str(exe)], check=True, capture_output=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout


class Tables(unittest.TestCase):
    def test_pass_shape_texts(self):
        # the range cell's ends, a plateau, the window cut at the K2's ceiling (a bit 6); a step's move in whole mV (mv1)
        r = {"key": "eavs_range", "lo": 35500, "hi": 15000, "a": 0x40 | 0x10 | 9, "b": 150, "worst": 35000}
        self.assertEqual(pb.range_text(r), "adv 15.0-36.0 V, eff 15.0-35.0 V (plateau), K2 max")
        self.assertEqual(pb.range_text(dict(r, a=0x10 | 9, worst=35600)), "adv 15.0-36.0 V, eff 15.0-35.6 V")
        self.assertEqual(pb.fmt_value("mv1", 44), "0.044 V")
        self.assertEqual(pb.fmt_value("pct", -2000), "-20.00 %")

    def test_matrix_cell_of_an_inferred_check(self):
        # pps_settle (inferred, Unverified) never reads fail in the matrix, a stored fail bit from older firmware included
        t = pb.load_tables()
        settle = next(c for c in t["checks"] if c["key"] == "pps_settle")
        acc = next(c for c in t["checks"] if c["key"] == "pps_accuracy")
        self.assertEqual([pb.matrix_cell(settle, k) for k in range(4)], ["na", "unverified", "unverified", "skip"])
        self.assertEqual([pb.matrix_cell(acc, k) for k in range(4)], ["na", "pass", "fail", "skip"])
        self.assertEqual(pb.MATRIX_MARK["unverified"], "U")

    def test_parsed_tables(self):
        t = pb.load_tables()
        self.assertEqual(len(t["checks"]), 73)
        self.assertEqual(t["checks"][0]["key"], "accept_time")
        self.assertEqual(t["checks"][pb.PSC1_CHECKS - 1]["key"], "source_reset")   # PSC1 blobs end here; the new checks are appended
        self.assertEqual(t["checks"][pb.PSC1_CHECKS - 1]["weight"], 20)
        v5 = t["checks"][:51]   # the checks of the version 5 / 6 records; the analysis and the probes follow
        self.assertEqual(v5[-17]["key"], "pps_track")
        self.assertEqual(v5[-16]["key"], "avs_track")
        self.assertEqual(v5[-15]["key"], "pdo_order")
        self.assertEqual([c["key"] for c in v5[-14:-10]], ["pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"])
        self.assertEqual([c["key"] for c in v5[-10:-3]], ["eavs_" + k for k in ("monotonic", "accuracy", "band", "ps_rdy", "overshoot", "transient", "track")])
        self.assertEqual([(c["key"], c["weight"]) for c in v5[-3:]], [("pps_stable", 3), ("avs_stable", 3), ("eavs_stable", 3)])
        self.assertEqual([(c["key"], c["weight"]) for c in t["checks"][51:63]],
                         [(f + k, w) for k, w in (("gain", 2), ("step", 1), ("range", 3), ("rdy_early", 3)) for f in ("pps_", "avs_", "eavs_")])
        self.assertEqual([(c["ref"], c["key"], c["inferred"]) for c in t["checks"][63:]],
                         [("P25", "pps_toggle", False), ("A25", "avs_toggle", False), ("E25", "eavs_toggle", False), ("P55", "pps_backlash", False),
                          ("A55", "avs_backlash", False), ("E55", "eavs_backlash", False), ("T60", "apdo_entry", False), ("T70", "apdo_handoff", False),
                          ("P61", "pps_rdy_spec", False), ("C60", "cable_limit", False)])
        self.assertEqual([c["key"] for c in t["checks"] if c["weight"] == 0], ["pps_rdy_spec"])   # a note check: no penalty
        self.assertEqual(t["caps_keys"], ["pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"])
        self.assertEqual((pb.caps_text("pdp_avs", 8, 100), pb.caps_text("pdp_fixed", 2, 65), pb.caps_text("pdp_fixed", 2, 44),
                          pb.caps_text("pdp_pps", 1 | 2, 9), pb.caps_text("pdp_epr", 0, 0), pb.caps_text("pdp_epr", 8, 140)),
                         ("15-20V want 5A", "needs 3.25A", "needs 2.2A", "9V Prog barred", "fits PDP", "AVS PDP want 140W"))
        self.assertEqual((pb.note_text("pdp_fixed", 2), pb.note_text("pdp_fixed", 8), pb.note_text("pdp_pps", 8), pb.note_text("pdp_pps", 32)),
                         ("a fail from PD R2.0 on", "a note at every revision", "a note at every revision", "a note at every revision"))
        self.assertEqual((pb.note_text("pdp_pps", 128), pb.note_text("pdo_order", 32)), ("a fail on PD R3.0-3.1", "a fail from PD R3.1 on"))
        # no SCEDB heard (kCapsNoSce): the finding stays named, the note says why it is one; the limit names the basis
        self.assertEqual(pb.note_text("pdp_pps", 1 | 16), "no SCE answer: the PDP of the PDOs is a bound")
        self.assertEqual(pb.fmt_limit({"key": "pdp_fixed", "lo": 60 | 0x200, "hi": 0}), "PDP 60W, no SCE")
        self.assertEqual((pb.order_text(0), pb.order_text(1), pb.order_text(1 | 4)), ("in order", "AVS after PPS", "type order"))
        # the tool's runs keep the named bit in lo bits 10..13 (index + 1, result.hpp caps_named_lo); without it the lowest bit names the cell
        self.assertEqual((pb.caps_text("pdp_fixed", 8 | 32, 67, 6 << 10 | 67), pb.caps_text("pdp_fixed", 8 | 32, 12, 67),
                          pb.caps_text("pdp_pps", 32 | 256 | 512, 20, 9 << 10 | 65), pb.caps_text("pdp_fixed", 8 | 256, 0, 9 << 10 | 65)),
                         ("3.35A over cable", "12V out of spec", "no 20V Prog", "cable not read"))
        # Cable Off with no cable read: the over-3 A offer is a note at every revision, and the cable line says so
        self.assertEqual((pb.caps_text("pdp_fixed", 256, 67), pb.note_text("pdp_fixed", 256), pb.word_fail_bits("pdp_fixed", 256, 0x32)),
                         ("cable not read", "a note at every revision", 0))
        # the charger never asked the presented cable: the caution names it and the report says it, whatever else the cell holds
        self.assertEqual((pb.caps_text("pdp_fixed", 256 | 512, 0, 10 << 10 | 65), pb.note_text("pdp_fixed", 512), pb.word_fail_bits("pdp_fixed", 512, 0x32)),
                         ("cable never asked", "the charger did not read the cable, no penalty", 0))
        cell = lambda key, worst, verdict="unverified": [{"key": key, "worst": worst, "verdict": verdict}]
        self.assertEqual([pb.cable_caution(c) for c in (cell("pdp_fixed", 512 | 256), cell("pdp_epr", 512 | 1, "fail"), cell("pdp_pps", 512), cell("pdp_fixed", 256))],
                         ["The charger did not read the cable"] * 2 + [None] * 2)
        self.assertEqual((pb.cable_text(1, 0, 0), pb.cable_text(6, 0, 0), pb.cable_text(1, 100, 20), pb.cable_text(2, 60, 20)),
                         ("off (no cable read: cable rules are notes)", "refused (no cable read: cable rules are notes)", "off (5 A, 20 V)", "3 A (3 A, 20 V)"))
        self.assertEqual(t["skips"][0], "-")
        self.assertEqual(t["skips"][-5:], ["no AVS", "no SCE", "max 60W, 3A", "cable not asked", "cable not shown"])
        self.assertEqual(t["verdicts"], ["pending", "pass", "fail", "skip", "unverified"])
        self.assertEqual([c["key"] for c in t["checks"] if c["inferred"]], ["pps_settle"])
        self.assertEqual(t["steps"], {"pps": [20, 100, 500], "avs": [100, 500, 1000]})
        self.assertEqual(t["caps_notes"][1], "PPS without AVS: allowed before PD R3.3")
        # the keys (released names: a rename fails here) and the wire ids
        refs = {c["key"]: c["ref"] for c in t["checks"]}
        self.assertEqual((refs["accept_time"], refs["pdo_order"], refs["pps_stable"], refs["source_reset"], refs["pps_status"]),
                         ("T10", "C10", "P20", "R10", "X10"))
        self.assertEqual([c["id"] for c in t["checks"]], list(range(73)))
        self.assertEqual((refs["pps_gain"], refs["avs_step"], refs["eavs_range"], refs["pps_rdy_early"]), ("P15", "A35", "E45", "P65"))
        self.assertEqual(t["by_key"][:2] + t["by_key"][-2:], ["pdo_order", "pdp_fixed", "pps_status", "pps_status_time"])

    def test_five_offset_keys_parse_and_sort(self):
        # The next checks slot in between (P15 .. P65, T60, T70): the kDefs parser reads them and the display order puts them by number.
        rows = "\n".join(f"    {{'{f}', {n}, kColPps, K2_P(\"{k}\"), K2_P(\"{k}\"), Kind::Max, Unit::Us, 2}},"
                         for f, n, k in [("P", 20, "p20"), ("T", 70, "t70"), ("P", 15, "p15"), ("P", 10, "p10"), ("T", 60, "t60"),
                                         ("P", 65, "p65"), ("T", 10, "t10"), ("R", 5, "r05"), ("P", 25, "p25")])
        defs = pb.parse_defs(rows, {"kColPps": 2})
        self.assertEqual([d["ref"] for d in defs], ["P20", "T70", "P15", "P10", "T60", "P65", "T10", "R05", "P25"])
        self.assertEqual(pb.by_key_of(defs, list("CTFPAERKX")), ["t10", "t60", "t70", "p10", "p15", "p20", "p25", "p65", "r05"])

    def test_web_tables_are_generated(self):
        # k2proto.js's check tables are written by tools/web/sync_proto.py from the C++ tables: `make web-sync` after a change there
        sys.path.insert(0, str(ROOT / "tools" / "web"))
        import sync_proto
        src = (ROOT / "tools" / "web" / "k2proto.js").read_text()
        self.assertEqual(sync_proto.with_generated(src), src, "k2proto.js generated blocks are stale: make web-sync")

    @unittest.skipUnless(HAVE_GXX, "needs a host g++")
    def test_tables_match_the_compiled_firmware(self):
        out = build_and_run(NAMES_CPP, "names").splitlines()
        by = {}
        for l in out:
            k, v = l.split(" ", 1)
            by.setdefault(k, []).append(v)
        t = pb.load_tables()
        self.assertEqual(by["check"], [f"{c['key']}|{c['label']}|{c['weight']}|{int(c['inferred'])}|{c['ref']}" for c in t["checks"]])
        self.assertEqual(by["bykey"], t["by_key"])   # the display order is the firmware's (kByKey)
        self.assertEqual(by["skip"], t["skips"])
        self.assertEqual(by["stop"], t["stops"])
        self.assertEqual(by["start"], t["starts"])
        self.assertEqual(by["family"], t["families"])
        self.assertEqual(by["chg"], t["chg_whys"])
        self.assertEqual(by["fault"], t["caps_faults"])
        self.assertEqual(by["note"], t["caps_notes"])
        self.assertEqual([int(s) for s in by["step"]], t["steps"]["pps"] + t["steps"]["avs"])
        self.assertEqual(by["const"], [f"{pb.NEVER} {pb.OPEN} {pb.HEADER3}"])
        self.assertEqual(by["fam"], [f"{pb.FAM_ALL} {pb.FAM_NEW} {sum(b for b, _, _ in pb.FAM_BITS if b >= 0x100)}"])
        self.assertEqual(len(by["cable"]), len(pb.CABLES))


@unittest.skipUnless(HAVE_GXX, "needs a host g++")
class Decode(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        hexline, score, chg_hex = build_and_run(DUMP_CPP, "dump").split()
        cls.blob = bytes.fromhex(hexline)
        cls.chg_blob = bytes.fromhex(chg_hex)
        cls.fw_score = int(score)
        cls.r = pb.decode_blob(cls.blob)

    def check(self, key):
        return next(c for c in self.r["checks"] if c["key"] == key)

    def test_pdo_words(self):   # tests/test_k2tools.mjs holds the same table for k2proto.js pdSpecPdoText
        from report_card import pdo_text
        for w, t in [(0x0001912C, "PD 5V 3A"), (0x0008C1F4, "EPR 28V 5A"), (0xC0DC213C, "PPS 3.3-11V 3A"), (0xE00001F4, "AVS 9-20V 5A"),
                     (0xE004B000, "AVS 9-15V 3A"), (0xD230968C, "AVS 15-28V 5A"), (0x9F40B4C8, "PDO 0x9F40B4C8")]:
            self.assertEqual(pdo_text(w), t)

    def test_list_change_trailer(self):
        self.assertIsNone(self.r["caps_change"])   # a finished run is byte for byte what it was: no trailer, flag byte 0
        self.assertEqual(self.blob[23], 0)
        self.assertEqual(len(self.chg_blob), len(self.blob) + pb.CHANGE)
        self.assertEqual(self.chg_blob[23], 1)
        r = pb.decode_blob(self.chg_blob)
        self.assertEqual(r["stop"], "source list changed")
        c = r["caps_change"]
        self.assertEqual((c["why"], c["fault"], c["pos"], c["epr"], c["family"], c["item"], c["items"], c["at_ms"]),
                         ("voltage", None, 3, False, "Transitions", 2, 8, 12500))
        self.assertEqual(c["old"], [0x0001912C, 0x0002D12C, 0xC8DC213C, 0, 0, 0, 0])
        self.assertEqual(c["new"][:4], [0x0001912C, 0x0002D12C, 0x0004B12C, 0x9F40B4C8])
        text = pb.render_text(r)
        self.assertIn("source list changed: voltage at PDO 3; 12500 ms into the run, Transitions 3/8", text)
        self.assertIn("  run list: 1: PD 5V 3A; 2: PD 9V 3A; 3: ", text)   # the old list in the Xiaomi section's words
        self.assertIn("  new list: 1: PD 5V 3A;", text)
        self.assertNotIn("source list changed", pb.render_text(self.r))
        with self.assertRaises(ValueError):   # the flag says a trailer follows: a blob cut inside it is refused
            pb.decode_blob(self.chg_blob[:-(pb.FP_BYTES + 1)])
        self.assertEqual(r["fp"], 0)   # the fingerprint tail comes after the trailer

    def test_fingerprint_tail(self):   # 1.4: the blob's last 4 bytes; an older blob (no tail) decodes with fp None
        self.assertEqual(self.r["fp"], 0)
        self.assertIsNone(pb.decode_blob(self.blob[:-pb.FP_BYTES])["fp"])
        tail = bytes(self.blob[:-pb.FP_BYTES]) + bytes([0xD6, 0xB4, 0xD1, 0x06])
        self.assertEqual(pb.decode_blob(tail)["fp"], 0x06D1B4D6)

    def test_provenance_tail(self):   # 1.4.2: the build and the cable seen after the fingerprint; JS reads the same
        import json, shutil, subprocess
        self.assertIsNone(self.r["fw"]); self.assertIsNone(self.r["cable_seen"])
        rec = (bytes([1, 0x23, 1, 4, 2]) + (77).to_bytes(3, "little") + (0x0BCD1234).to_bytes(4, "little") + (0x2B01).to_bytes(2, "little")
               + (0x4051).to_bytes(2, "little") + (0x000A2640).to_bytes(4, "little") + bytes(4) + bytes([5, 50, 2, 2]) + bytes(2))
        tailed = bytes(self.blob) + rec
        r = pb.decode_blob(tailed)
        self.assertEqual(r["fp"], 0)
        self.assertEqual(r["fw"], "1.4.2-77-0bcd1234")
        c = r["cable_seen"]
        self.assertEqual((c["kind"], c["max_current_a"], c["max_voltage_v"], c["name"], c["spoof_id"]), ("spoof", 5, 50, "EPR 50V 5A", 1))
        node = shutil.which("node")
        if node:
            src = ("const P=require(%s);const b=Uint8Array.from(Buffer.from(process.argv[1],'hex'));const d=P.decodePdSpecBlob(b);"
                   "console.log(JSON.stringify({fw:d.fw,cable_seen:d.cable_seen,fp:d.fp}))"
                   % json.dumps(str(Path(__file__).resolve().parent.parent / "tools" / "web" / "k2proto.js")))
            out = json.loads(subprocess.run([node, "-e", src, tailed.hex()], capture_output=True, text=True, check=True).stdout)
            self.assertEqual(out, {"fw": r["fw"], "cable_seen": r["cable_seen"], "fp": 0})

    def test_marginal_reads_as_a_note_at_weight_one(self):
        # result.hpp marginal: a time over its limit by at most the wire allowance is stored Unverified on an allowance row. It reads
        # "marginal <value>", counts as a note and weighs kMarginalWeight under the share rule, not the check's weight.
        t = pb.load_tables()
        self.assertEqual([d["key"] for d in t["checks"] if d["marginal"]],
                         ["accept_time", "pps_ps_rdy", "pps_status_time", "avs_ps_rdy", "eavs_ps_rdy"])
        self.assertEqual(t["marginal_weight"], 1)
        k = next(d["id"] for d in t["checks"] if d["key"] == "accept_time")
        b = bytearray(self.blob)
        o = pb.HEADER3 + k * pb.AGG
        b[o] = t["verdicts"].index("unverified")
        struct.pack_into("<HHi", b, o + 4, 3, 2, 18000)   # n, fails, worst 18.0 ms over 17.0 ms
        c = next(c for c in pb.decode_blob(bytes(b))["checks"] if c["key"] == "accept_time")
        self.assertEqual((c["verdict"], c["marginal"], c["fails"], c["penalty"]), ("unverified", True, 2, 1))
        self.assertIn("accept_time     marginal", pb.render_text(pb.decode_blob(bytes(b))))
        u = self.check("pps_settle")   # an inferred check's unverified cell stays a plain note
        self.assertEqual((u.get("marginal"), u["penalty"]), (None, 0))

    def test_phone_key_only_when_set(self):
        # additive (docs/features/PD_SPEC_CHECK.md): the phone preset (opts bit 2) adds "phone"; a run without it has no such key
        self.assertNotIn("phone", self.r)
        b = bytearray(self.blob)
        b[15] |= 4
        self.assertIs(pb.decode_blob(bytes(b))["phone"], True)

    def test_header(self):
        r = self.r
        self.assertEqual((r["state"], r["stop"], r["elapsed_s"], r["release_unconfirmed"]), ("finished", "done", 321, True))
        # PS_RDY early 3 x 1 fail + HR off time 3 x 1 fail; the AVS per PDP fail the firmware scored (3) is judged again at the
        # revision the source answered (R3.1, the PdoOrder cell's b): an R3.2 rule, a note
        self.assertEqual(r["score"], self.fw_score - 3)
        self.assertEqual(r["score"], 6)
        self.assertEqual(r["score"], sum(c["penalty"] for c in r["checks"]))
        self.assertEqual(r["tally"], {"pass": 3, "fail": 2, "skip": 65, "unverified": 3})
        self.assertEqual((r["version"], r["caps_note"], r["full20"]), (3, "PPS without AVS: allowed before PD R3.3", True))
        m = r["meta"]
        self.assertEqual((m["families_text"], m["cable"], m["cable_ma"], m["cable_mv"], m["revision_text"], m["notes"]),
                         ("Fixed steps, PPS walk, AVS walk, Caps R2.0, Caps R3.0, Caps R3.1, Caps R3.2, Caps R3.3", 4, 5000, 50000, "3.2", 1))
        self.assertEqual(m["cable_text"], "EPR 50V 5A (5 A, 50 V)")

    def test_checks(self):
        a = self.check("accept_time")
        self.assertEqual((a["verdict"], a["n"], a["fails"], a["worst"], a["hi"], a["a"], a["b"]), ("pass", 2, 0, 12500, 30000, 2, 3))
        e = self.check("ps_rdy_early")
        self.assertEqual((e["verdict"], e["n"], e["fails"], e["worst"], e["hi"], e["a"], e["b"], e["penalty"]),
                         ("fail", 2, 1, 9800, 9450, 3, 2, 3))
        h = self.check("hr_recover")
        self.assertEqual((h["verdict"], h["worst"], h["lo"], h["hi"]), ("fail", 500, 660, 1000))
        p = self.check("pps_keepalive")
        self.assertEqual((p["verdict"], p["skip"], p["worst"]), ("skip", "no PPS", None))
        self.assertEqual(self.check("detach_safe0v")["skip"], "not selected")
        u = self.check("pps_settle")
        self.assertEqual((u["verdict"], u["n"], u["fails"], u["worst"], u["hi"], u["penalty"]), ("unverified", 1, 1, 40000, 25000, 0))
        self.assertEqual(self.check("reattach")["skip"], "not selected")
        k = [d["key"] for d in pb.load_tables()["checks"]]
        b = self.check("pps_band")
        self.assertEqual(pb.fmt_at(k.index("pps_band"), b), "APDO 5 500 mV down to 5.0 V")
        self.assertEqual(pb.fmt_at(k.index("pps_settle"), u), "APDO 5 20 mV up to 5.0 V")
        self.assertEqual(pb.fmt_at(k.index("accept_time"), self.check("accept_time")), "PDO 2 to 3")
        # accept_time is shared: its worst may come from a programmable move (b = the level in 100 mV, never a PDO index)
        mv = {"key": "accept_time", "a": 0x96, "b": 106}
        self.assertEqual(pb.fmt_at(k.index("accept_time"), mv), "APDO 6 100 mV down to 10.6 V")
        self.assertEqual(pb.fmt_at(k.index("accept_time"), {"key": "accept_time", "a": 0x93, "b": 180},
                                   passes=[{"pos": 3, "kind": "avs"}]), "APDO 3 500 mV down to 18.0 V")
        o = self.check("pdo_order")   # AVS after PPS, the source on R3.1: a note (unverified), no penalty
        self.assertEqual((o["verdict"], o["worst"], o["hi"], o["penalty"]), ("unverified", 1, 1, 0))
        self.assertEqual(pb.fmt_at(k.index("pdo_order"), o), "PDO 7, rev 3.1")
        self.assertEqual(pb.fmt_at(k.index("pdo_order"), {"key": "pdo_order", "a": 0, "b": 0}), "the source")
        # the PPS timeout's finding (pdspec::kKaPpsWithdrawn in b): the source withdrew its PPS until a re-attach
        self.assertEqual(pb.fmt_at(k.index("pps_keepalive"), {"key": "pps_keepalive", "a": 6, "b": 1}),
                         "PDO 6, PPS withdrawn after timeout until re-attach")
        self.assertEqual(pb.fmt_at(k.index("pps_keepalive"), {"key": "pps_keepalive", "a": 6, "b": 0}), "PDO 6")
        self.assertEqual(pb.fmt_at(k.index("pdo_order"), {"key": "pdo_order", "a": 0, "b": 0x32}), "the source, rev 3.2")   # a pass names the revision too
        self.assertEqual(pb.fmt_limit(o), "later rules: note")
        c = self.check("pdp_avs")   # an R3.2 caps power rule from an R3.1 source: a note naming the PDO and the current it wants
        self.assertEqual((c["verdict"], c["worst"], c["penalty"]), ("unverified", 8, 0))
        self.assertEqual((pb.fmt_at(k.index("pdp_avs"), c), pb.fmt_limit(c)), ("PDO 7", "PDP 100W, ext"))
        self.assertEqual(pb.cell_text("pdp_avs", "count", c["worst"], c["b"]), "15-20V want 5A")

    def test_source_reset_names_what_was_lost(self):
        # result.hpp kLossPos in the cell's a / b: the PDO, the level, VBUS cut or Hard Reset, how often (the value), the rest not run
        t = pb.load_tables()
        k = next(d["id"] for d in t["checks"] if d["key"] == "source_reset")

        def decoded(count, a, b):
            blob = bytearray(self.blob)
            o = pb.HEADER3 + k * pb.AGG
            blob[o:o + 4] = bytes([t["verdicts"].index("fail"), 0, a, b])
            struct.pack_into("<HHiii", blob, o + 4, 1, 1, count, -pb.OPEN, 0)
            return pb.decode_blob(bytes(blob))

        cases = [((3, 0x80 | 0x20 | 6, 33), "PDO 6 3.3 V, VBUS cut, 3 times, rest not run"),
                 ((1, 3, 150), "PDO 3 15.0 V, Hard Reset"),
                 ((2, 0x80 | 0x20 | 0x10 | 8, 480 - 256), "PDO 8 48.0 V, VBUS cut, 2 times, rest not run"),
                 ((2, 0, 0), "the source")]   # a run saved before: the count alone
        for (count, a, b), want in cases:
            r = decoded(count, a, b)
            c = next(c for c in r["checks"] if c["key"] == "source_reset")
            self.assertEqual(pb.fmt_at(k, c), want)
            self.assertEqual(c.get("at_text"), want if a else None)   # --json
            self.assertIn(f"fails 1   at {want}", pb.render_text(r))
        node = shutil.which("node")
        if node:
            args = [{"key": "source_reset", "worst": n, "a": a, "b": b} for (n, a, b), _ in cases]
            src = ("const P=require(%s);const D=require(%s);const c=JSON.parse(process.argv[1]);console.log(JSON.stringify("
                   "c.map(x=>[P.pdSpecAt(x),D.fmtAt(2,x.key,x.a,x.b,x.worst)])))"
                   % (json.dumps(str(ROOT / "tools/web/k2proto.js")), json.dumps(str(ROOT / "docs/site/r/deep.js"))))
            out = json.loads(subprocess.run([node, "-e", src, json.dumps(args)], capture_output=True, text=True, check=True).stdout)
            self.assertEqual(out, [[want, want] for _, want in cases])

    def test_timers_and_records(self):
        t = self.r["timers"]
        self.assertEqual((t["pps_ka_ms"], t["epr_ka_ms"], t["hr_from_mv"], t["hr_off_ms"], t["hr_dark_ms"], t["hr_on_ms"]),
                         (14100, None, 9000, 420, 500, 290))
        self.assertEqual((t["hr_caps_ms"], t["det_from_mv"], t["det_off_ms"], t["det_back_ms"], t["poll_gap_ms"]),
                         (None, 5000, 120, None, 3))
        self.assertEqual((t["k2_stall_ms"], t["k2_stall_stage"], t["suspect"]), (42, 5, 3))
        self.assertEqual(pb.stall_caution(t), "K2 loop stalled 42 ms (remote): host traffic during the run? 3 timings read late, not judged")
        self.assertIn("CAUTION: K2 loop stalled 42 ms", pb.render_text(self.r))
        self.assertIsNone(pb.stall_caution({"k2_stall_ms": 9, "suspect": 0}))   # a healthy loop: no caution
        ui = pb.load_tables()["stages"].index("ui")
        self.assertEqual(pb.stall_caution({"k2_stall_ms": 12, "k2_stall_stage": ui, "suspect": 0}), "K2 loop stalled 12 ms (ui).")
        x = self.r["transitions"][0]
        self.assertEqual((x["from"], x["to"], x["flags"], x["accept_ms"], x["psrdy_ms"], x["start_ms"], x["band_ms"]),
                         (1, 2, ["epr", "live band"], 12.3, 180, 30, 150))
        self.assertEqual((x["psrdy_mv"], x["peak_mv"], x["final_mv"], x["gap_ms"]), (8950, 9100, 9010, 2))
        self.assertEqual(self.r["pps"], [])
        p, q = self.r["passes"]
        self.assertEqual((p["pos"], p["kind"], p["class"], p["step"], p["steps"], p["lo_mv"], p["hi_mv"]),
                         (5, "pps", 2, "500 mV", 770, 3300, 11000))
        self.assertEqual((p["band_ms"], p["psrdy_ms"], p["worst_err_mv"], p["min_delta_mv"], p["over_mv"], p["out_ms"]),
                         (3.7, 120.0, -45, -2, 25, 0.4))
        self.assertEqual((p["fails"]["monotonic"], p["fails"]["band"], p["status"], p["status_text"]), (1, 0, 16, "OMF"))
        self.assertEqual((q["kind"], q["class"], q["step"], q["steps"], q["status_text"]), ("avs", 3, "slams", 2, None))
        self.assertEqual((p["track"], q["track"]), (True, False))

    def test_report_text(self):
        text = pb.render_text(self.r)
        self.assertIn("score 6", text)
        self.assertIn("unplug", text)
        self.assertIn("ps_rdy_early    fail", text)
        self.assertIn("worst 9.800 V", text)
        self.assertIn("at PDO 3 to 2", text)
        self.assertIn("accept_time     pass", text)
        self.assertIn("worst 12.5 ms", text)
        self.assertIn("pps_keepalive   skip       no PPS", text)
        self.assertIn("pps_settle      unverified worst 40.0 ms", text)
        self.assertIn("unverified 3", text)
        self.assertIn("pdo_order       unverified worst AVS after PPS", text)
        self.assertIn("at PDO 7, rev 3.1", text)
        self.assertIn("pdp_avs         unverified worst 15-20V want 5A", text)
        self.assertIn("limit PDP 100W, ext", text)
        self.assertIn("caps note (advisory, no verdict): PPS without AVS: allowed before PD R3.3", text)
        self.assertIn("families: Fixed steps, PPS walk, AVS walk, Caps R2.0", text)
        self.assertIn("cable: EPR 50V 5A (5 A, 50 V); source revision: 3.2; notes 1", text)
        self.assertIn("20 mV over the whole window", text)
        self.assertIn("     5 pps  500 mV    3300..11000 mV   770", text)
        self.assertIn("1/0/0/0  OMF", text.replace("0/0/1/0/0/0", "1/0/0/0"))
        self.assertIn("     6 avs  slams", text)
        self.assertIn("limit <= 21.500 V", text)     # the overshoot's open low side is not printed
        self.assertIn("limit 660 ms .. 1000 ms", text)

    def test_psc1_blob_still_decodes(self):
        # A blob from before the sweep passes: magic PSC1, 21 checks, the 14-byte PPS points, bytes 13..15 zero.
        b = self.blob
        t_off = pb.HEADER3 + len(pb.load_tables()["checks"]) * pb.AGG
        head = bytearray(b[:pb.HEADER])
        head[0:4] = b"PSC1"
        head[7] = 1
        head[13:16] = b"\0\0\0"
        point = bytes([5, 10, 1, 0]) + (5000).to_bytes(2, "little") + (-45).to_bytes(2, "little", signed=True) + \
            (-2).to_bytes(2, "little", signed=True) + (25).to_bytes(2, "little", signed=True) + (37).to_bytes(2, "little")
        old = bytes(head) + b[pb.HEADER3:pb.HEADER3 + 21 * pb.AGG] + b[t_off:t_off + pb.TIMERS + pb.TRANS] + point
        r = pb.decode_blob(old)
        self.assertEqual((r["version"], len(r["checks"]), r["caps_note"], r["passes"]), (1, 21, None, []))
        p = r["pps"][0]
        self.assertEqual((p["pos"], p["steps"], p["mono_fails"], p["set_mv"], p["worst_err_mv"], p["max_settle_ms"]),
                         (5, 10, 1, 5000, -45, 3.7))
        self.assertEqual(r["transitions"], self.r["transitions"])
        text = pb.render_text(r)
        self.assertIn("APDO 5 at 5000 mV", text)
        self.assertIn("at APDO 5, point 50", text)      # PSC1 reads a programmable check's where as APDO + point

    def test_psc2_blob_still_decodes(self):
        # A PSC2 blob (41 checks, 16-byte header, no meta) of the 1.3 firmware: the frozen fixture. Its checks are the first 41.
        old = bytes.fromhex((ROOT / "tests/fixtures/pdspec/psc2_gold.hex").read_text())
        r = pb.decode_blob(old)
        self.assertEqual((r["version"], len(r["checks"]), r["meta"], r["groups"]), (2, 41, None, None))
        self.assertEqual(r["score"], sum(c["penalty"] for c in r["checks"]))
        self.assertIn("pass ", pb.render_text(r))
        self.assertNotIn("families:", pb.render_text(r))

    def test_group_summary_per_family(self):
        g = {x["group"]: x for x in self.r["groups"]}
        self.assertEqual(list(g), ["Offers and power", "Fixed timing", "Fixed levels", "PPS", "AVS", "EPR AVS", "Resets and detach", "Timeouts", "Protocol answers"])
        self.assertEqual([x["fam"] for x in self.r["groups"]], list("CTFPAERKX"))   # one per key family, in key order
        self.assertEqual((g["Offers and power"]["fail"], g["Offers and power"]["unverified"], g["Offers and power"]["penalty"]), (0, 2, 0))   # the AVS per PDP rule, R3.1 heard
        self.assertEqual(g["Fixed levels"]["worst"]["key"], "ps_rdy_early")
        self.assertEqual(g["Resets and detach"]["worst"]["key"], "hr_recover")
        self.assertEqual(sum(x["penalty"] for x in self.r["groups"]), self.r["score"])
        self.assertEqual(sum(x["pass"] + x["fail"] + x["skip"] + x["unverified"] for x in self.r["groups"]), 73)
        self.assertIn("  Offers and power pass 0  fail 0", pb.render_text(self.r))

    def test_caps_families_by_revision(self):
        # The AVS per PDP rule (15-20 V current) is a R3.2 word; the PDO order note (AVS after PPS) is the order's own row
        f = {x["key"]: x for x in self.r["caps_families"]}
        self.assertEqual(list(f), ["order", "r20", "r30", "r31", "r32", "r33"])
        self.assertEqual([f[k]["name"] for k in f], ["Caps order", "Caps R2.0", "Caps R3.0", "Caps R3.1", "Caps R3.2", "Caps R3.3"])
        self.assertEqual([(f[k]["fail"], f[k]["notes"]) for k in f], [(0, 1), (0, 0), (0, 0), (0, 0), (0, 1), (0, 0)])
        self.assertIsNone(f["r32"]["worst"])   # a note names no worst finding
        self.assertTrue(all(x["selected"] for x in f.values()))
        self.assertIn("  Caps R3.2    fail 0  note 1", pb.render_text(self.r))

    def test_truncated_or_foreign_blob_is_refused(self):
        with self.assertRaises(ValueError):
            pb.decode_blob(self.blob[:100])
        with self.assertRaises(ValueError):
            pb.decode_blob(b"PSX1" + self.blob[4:])

    def test_saved_result_round_trips(self):
        s = pd_spec.saved_result(self.blob, charger="bank")
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "result.json"
            p.write_text(json.dumps(s))
            self.assertEqual(pd_spec.load_saved(p)["result"], self.r)
            out = subprocess.run([sys.executable, str(ROOT / "tools/pd_spec.py"), "report", str(p)], check=True,
                                 capture_output=True, text=True).stdout
        self.assertIn("PD Spec Check finished: done", out)


FIXTURES = ROOT / "tests" / "fixtures" / "pdspec"


class CapsFamilies(unittest.TestCase):
    def test_split_matches_the_engine(self):
        # caps_families.tsv is written by test_pdspec_plan from result.hpp caps_split: every word and pair of words of every caps
        # check at every heard revision. The Python derivation (and the JS twin, tests/test_k2tools.mjs) must give the same fail / note masks.
        rows = [l.split("\t") for l in (FIXTURES / "caps_families.tsv").read_text().splitlines()]
        keys = pb.load_tables()["caps_keys"]
        self.assertGreater(len(rows), 500)
        for i, bits, heard, fail, note in rows:
            self.assertEqual(pb.caps_split(keys[int(i)], int(bits), int(heard)), (int(fail), int(note)), (i, bits, heard))

    def test_family_worst_is_its_own_finding(self):
        # Baseus 65W strip, cable off, R3.0 header: the pdp_pps cell holds "no 20V Prog" (R3.0, fail), "cable not read" (R2.0 note) and
        # "9V out of spec" (R3.2 note), lo naming the Prog bit. R3.0's worst is its own finding, not R2.0's note (ROADMAP: family line).
        order = {"key": "pdo_order", "label": "PDO order", "unit": "count", "verdict": "pass", "worst": 0, "lo": 48, "b": 0, "a": 0, "n": 1}
        pps = {"key": "pdp_pps", "label": "PPS per PDP", "unit": "count", "verdict": "fail", "worst": 800, "lo": 9537, "b": 20, "a": 0}
        f = pb.caps_families([order, pps], {"revision": 0x30, "families": 0x9F00})
        self.assertEqual([(x["fail"], x["notes"]) for x in f], [(0, 0), (0, 1), (1, 0), (0, 0), (0, 1), (0, 0)])
        self.assertEqual(f[2]["worst"]["text"], "no 20V Prog")
        self.assertIn("Caps R3.0    fail 1  note 0  worst PPS per PDP: no 20V Prog", "\n".join(pb.caps_family_lines(f)))

    def test_word_verdicts_match_the_engine(self):
        # word_verdicts.tsv (test_pdspec_plan, result.hpp word_fail_bits): the fail mask of every word check at every heard revision.
        keys = ["pdo_order"] + pb.load_tables()["caps_keys"]
        words = pb.load_tables()["caps_words"]
        nosce = pb.load_tables()["caps_no_sce"]
        rows = [l.split("\t") for l in (FIXTURES / "word_verdicts.tsv").read_text().splitlines()]
        self.assertGreater(len(rows), 50)
        for i, heard, ns, legacy, mask in rows:
            key = keys[int(i)]
            every = (sum(b for b, _ in pb.load_tables()["order_revs"]) if key == "pdo_order"
                     else sum(w["bit"] for w in words if w["key"] == key))
            bits = every if int(ns) else every & ~nosce
            self.assertEqual(pb.word_fail_bits(key, bits, int(heard), bool(int(legacy))), int(mask), (i, heard, ns, legacy))

    def test_claim_sums_match_the_k2(self):
        # claim_sums.tsv (test_spec_tool, spec_tool.hpp claim_sum): the claim line's counts over a spread of claims and Caps cells.
        keys = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"]
        verdicts = ["pending", "pass", "fail", "skip", "unverified"]
        rows = [[int(x) for x in l.split("\t")] for l in (FIXTURES / "claim_sums.tsv").read_text().splitlines()]
        self.assertGreater(len(rows), 50)
        for r in rows:
            cells = [{"key": k, "verdict": verdicts[r[3 + 3 * i]], "skip": "skipped" if r[3 + 3 * i] == 3 else None,
                      "n": 0 if r[3 + 3 * i] == 3 else 1, "worst": r[5 + 3 * i], "b": 0} for i, k in enumerate(keys)]
            code, frm, legacy, disagree, missed, first, first_bit, judged, skip = r[18:]
            s = pb.claim_sum(cells, pb.claim_of(*r[:3], pb.epr_seen(cells)))
            if not code:
                self.assertIsNone(s, r)
                continue
            self.assertEqual([s["code"], s["from"], s["legacy"], s["disagree"], s["missed"], s["first_key"], s["first_bit"],
                              s["caps_judged"], bool(s["caps_skip"])],
                             [code, ["none", "header", "revision", "epr"][frm], bool(legacy), bool(disagree), missed,
                              keys[first] if first < len(keys) else None, first_bit, judged, bool(skip)], r)

    def test_caps_words_read_the_same_on_bytes_no_run_makes(self):
        # every finding bit set, every named bit (lo bits 10..13) and want bytes the engine never writes: the card's Deep decoder
        # (docs/site/r/deep.js, no named bit) and the record's (k2proto.js) say what Python says
        node = shutil.which("node")
        if not node:
            self.skipTest("needs node")
        keys = pb.load_tables()["caps_keys"]
        bits = [0] + [1 << i for i in range(16)] + [3, 5, 12, 18, 40, 66, 130, 160, 384, 513, 1023, 0x7FFF]
        wants = [None, 0, 5, 9, 63, 129, 255]
        los = [0] + [i << 10 for i in range(1, 16)]
        src = ("const P=require(%s),D=require(%s);const [ks,bs,ws,ls]=JSON.parse(require('fs').readFileSync(0));const out=[];"
               "for(const k of ks)for(const v of bs)for(const b of ws){out.push(D.capsText(k,v,b===null?undefined:b));"
               "for(const lo of ls)out.push(P.pdSpecCapsText(k,v,b,lo),P.pdSpecNoteText(k,v,lo));}console.log(JSON.stringify(out))"
               % (json.dumps(str(ROOT / "tools/web/k2proto.js")), json.dumps(str(ROOT / "docs/site/r/deep.js"))))
        got = json.loads(subprocess.run([node, "-e", src], input=json.dumps([keys, bits, wants, los]), capture_output=True,
                                        text=True, check=True).stdout)
        want = []
        for k in keys:
            for v in bits:
                for b in wants:
                    want.append(pb.caps_text(k, v, b))
                    for lo in los:
                        want += [pb.caps_text(k, v, b, lo), pb.note_text(k, v, lo)]
        self.assertEqual(got, want)

    def test_a_real_run_reads_the_same_in_python_and_on_the_web(self):
        # the recorded Baseus 140W blob: both decoders judge its word cells again from one table (word_verdicts.tsv locks the engine)
        node = shutil.which("node")
        if not node:
            self.skipTest("needs node")
        h = (FIXTURES / "psc3_fh22_140w.hex").read_text().strip()
        r = pb.decode_blob(bytes.fromhex(h))
        src = ("const P=require(" + json.dumps(str(ROOT / "tools/web/k2proto.js")) + ");const d=P.decodePdSpecBlob(Uint8Array.from("
               "Buffer.from(process.argv[1],'hex')));console.log(JSON.stringify({v:d.checks.map(c=>[c.key,c.verdict,c.fails,c.penalty]),"
               "t:d.tally,s:d.score,f:d.caps_families}))")
        j = json.loads(subprocess.run([node, "-e", src, h], capture_output=True, text=True, check=True).stdout)
        self.assertEqual(j, {"v": [[c["key"], c["verdict"], c["fails"], c["penalty"]] for c in r["checks"]], "t": r["tally"],
                             "s": r["score"], "f": r["caps_families"]})
        self.assertEqual([c["verdict"] for c in r["checks"] if c["key"] in ("pdo_order", "pdp_fixed", "pdp_pps", "pdp_epr")],
                         ["pass", "pass", "unverified", "pass"])

    def test_a_stored_cell_is_judged_again(self):
        # "needs #" (fixed current) is an R2.0 rule: an R3.1 source's note from before the re-tag reads a fail, as on the K2.
        checks = [{"key": "pdo_order", "verdict": "pass", "n": 1, "worst": 0, "b": 0x31, "fails": 0, "weight": 3, "penalty": 0},
                  {"key": "pdp_fixed", "verdict": "unverified", "n": 1, "worst": 2, "b": 60, "fails": 0, "weight": 3, "penalty": 0}]
        self.assertEqual(pb.rejudge(checks)["code"], 0x31)
        self.assertEqual((checks[1]["verdict"], checks[1]["fails"], checks[1]["penalty"]), ("fail", 1, 3))
        checks[0]["b"] = 0
        pb.rejudge(checks)
        self.assertEqual(checks[1]["verdict"], "unverified")


class Fixtures(unittest.TestCase):
    """Blobs recorded on hardware (`pd_spec.py run` saves result.json with the raw blob): each must decode, and its score must be the
    sum of its penalties. Vacuous until the first recordings land."""

    def test_recorded_results_decode(self):
        for p in sorted(FIXTURES.glob("*.json")) if FIXTURES.is_dir() else []:
            with self.subTest(fixture=p.name):
                s = json.loads(p.read_text())
                blob = bytes.fromhex(s["blob_hex"])
                self.assertIn(blob[:4], pb.MAGICS)
                r = pb.decode_blob(blob)
                self.assertEqual(r["score"], min(0xFFFF, sum(c["penalty"] for c in r["checks"])))
                self.assertEqual(sum(r["tally"].values()), len(r["checks"]))
                self.assertIn("PD Spec Check", pb.render_text(r))


class RecordText(unittest.TestCase):
    def test_source_reset_says_where_in_a_saved_record(self):
        d = pb.decode_tool_record(bytes.fromhex((ROOT / "tests/fixtures/pdspec/tool_v7_gold.hex").read_text()))
        c = next(c for c in d["checks"] if c["key"] == "source_reset")
        c.update(verdict="fail", worst=3, text="3", n=1, fails=1, a=0x80 | 0x20 | 6, b=33, at_text="PDO 6 3.3 V, VBUS cut, 3 times, rest not run")
        line = next(l for l in pb.render_record_text(d).splitlines() if " source_reset " in l)
        self.assertIn("at PDO 6 3.3 V, VBUS cut, 3 times, rest not run", line)


class RecordV7(unittest.TestCase):
    """The version 7 record of an engine run (tests/fixtures/pdspec/tool_v7_gold.hex, written by tests/test_pdspec_engine.cpp with
    tool_v7_gold.tsv: the cells and matrix cells the C++ reader got back) decodes to the same cells and matrix here."""

    def test_v7_golden_matches_the_cpp_reader(self):
        rec = bytes.fromhex((FIXTURES / "tool_v7_gold.hex").read_text().strip())
        d = pb.decode_tool_record(rec)
        t, s = pb.load_tables(), pb.section_tables()
        by_ref = {c["ref"]: c for c in t["checks"]}
        checks = {c["key"]: c for c in d["checks"]}
        self.assertEqual(d["version"], 7)
        self.assertEqual(d["seq"], 7)
        self.assertEqual(d["meta"]["revision"], 0x32)
        seen = set()
        for line in (FIXTURES / "tool_v7_gold.tsv").read_text().splitlines():
            f = line.split()
            if f[0] == "C":
                key = by_ref[f[1]]["key"]
                code, fails, value, lo, hi, n, a, b = map(int, f[2:])
                c = checks[key]
                seen.add(key)
                with self.subTest(cell=f[1]):
                    self.assertEqual(t["verdicts"].index(c["verdict"]), code & 7)
                    self.assertEqual(c["fails"], fails)
                    measured = code & 7 not in (0, 3)
                    if measured:
                        self.assertEqual((c["n"], c["a"], c["b"]), (n, a, b))
                        step = s["steps"].get(by_ref[f[1]]["unit"]) or 1
                        unseen = lambda r, high: (pb.OPEN if high else -pb.OPEN) if r == s["unseen"] else r * step
                        self.assertEqual((c["lo"], c["hi"]), (unseen(lo, False), unseen(hi, True)))
            elif f[0] == "M":
                key, col, mx = by_ref[f[1]]["key"], int(f[2]), int(f[3])
                self.assertEqual(d["matrix"]["rows"][key][col], pb.matrix_cell(by_ref[f[1]], mx))   # an inferred check: unverified
        for key, c in checks.items():   # a cell the record does not hold reads pending
            if key not in seen:
                self.assertEqual(c["verdict"], "pending")
        m = sum(1 for line in (FIXTURES / "tool_v7_gold.tsv").read_text().splitlines() if line.startswith("M "))
        self.assertEqual(m, sum(1 for row in d["matrix"]["rows"].values() for x in row if x not in (None, "na")))

    def test_v7_p60_usbif_limit_and_p61_note(self):
        # A small PPS step's PS_RDY is judged against tSrcTransReq + 2 ms (P60); past the spec figure (25 + 2 ms) it is a P61 note with
        # no penalty. The golden has 15 such steps at 39 ms: P60 fails only on the slam (399 ms over 277 ms).
        d = pb.decode_tool_record(bytes.fromhex((FIXTURES / "tool_v7_gold.hex").read_text().strip()))
        c = {x["key"]: x for x in d["checks"]}
        self.assertEqual((c["pps_ps_rdy"]["verdict"], c["pps_ps_rdy"]["fails"], c["pps_ps_rdy"]["hi"]), ("fail", 1, 277000))
        n = c["pps_rdy_spec"]
        self.assertEqual((n["verdict"], n["fails"], n["n"], n["worst"], n["hi"], n["penalty"]), ("unverified", 15, 506, 39000, 27000, 0))
        self.assertIn("P61 pps_rdy_spec    unverified worst 39.0 ms", d["text"])
        self.assertEqual(pb.limit_tables()[("pps_ps_rdy", 3)], (0, 3270))   # appended: index 1 (27 ms) stays for older records
        # The same run written before P61 (tool_v7_gold_pre_p61.hex): its stored P60 fail and penalty decode as they were.
        old = pb.decode_tool_record(bytes.fromhex((FIXTURES / "tool_v7_gold_pre_p61.hex").read_text().strip()))
        o = {x["key"]: x for x in old["checks"]}
        self.assertEqual((o["pps_ps_rdy"]["verdict"], o["pps_ps_rdy"]["fails"], o["pps_ps_rdy"]["penalty"]), ("fail", 16, 2))   # 3 %: x1
        self.assertEqual(o["pps_rdy_spec"]["verdict"], "pending")
        self.assertEqual(sum(x["penalty"] for x in d["checks"]), sum(x["penalty"] for x in old["checks"]))   # both once: under 4 %

    def test_v7_cable_limit(self):
        # The golden's charger keeps to the 3 A cable and refuses EPR over it; the same run from before C60 reads it pending.
        read = lambda name: pb.decode_tool_record(bytes.fromhex((FIXTURES / name).read_text().strip()))
        c = next(x for x in read("tool_v7_gold.hex")["checks"] if x["key"] == "cable_limit")
        self.assertEqual((c["verdict"], c["worst"], c["a"], c["b"]), ("pass", 0, 0, 1))
        self.assertEqual(pb.cell_text("cable_limit", "count", 0, 1), "limit kept, EPR refused: cable not EPR capable")
        self.assertEqual(pb.cell_text("cable_limit", "count", 3, 100), "5 A over the cable's limit, EPR entered")
        old = next(x for x in read("tool_v7_gold_pre_c60.hex")["checks"] if x["key"] == "cable_limit")
        self.assertEqual(old["verdict"], "pending")

    def test_v7_reads_past_a_newer_check(self):
        # tool_v7_unknown.hex (tests/test_spec_record.cpp): a record with a check id this table lacks (its cell and matrix row), then
        # the same record without it. Both decode alike.
        newer, plain = [bytes.fromhex(x) for x in (FIXTURES / "tool_v7_unknown.hex").read_text().split()]
        a, b = pb.decode_tool_record(newer), pb.decode_tool_record(plain)
        self.assertEqual(a["checks"], b["checks"])
        self.assertEqual(a["matrix"], b["matrix"])
        self.assertEqual(a["matrix"]["rows"]["accuracy"][1], "fail")

    def test_v7_probe_lists(self):
        # tool_v7_lists.hex (tests/test_spec_record.cpp): a record with the probe lists (kFlagLists), then the lists alone; the json is
        # their expected decode (fixtures/pdspec_lists_decoded.json). The blob carries the same bytes after its provenance (the Baseus 140W blob, 1.4.2, ends at it).
        rec, lists = [bytes.fromhex(x) for x in (FIXTURES / "tool_v7_lists.hex").read_text().split()]
        want = json.loads((FIXTURES.parent / "pdspec_lists_decoded.json").read_text())
        d = pb.decode_tool_record(rec)
        self.assertEqual(d["probe_lists"], want)
        self.assertIn("  APDO 5 7.98-8.02 V at 8.00 V: 40 mV, trend -20 mV, toggling, off in 2 of 3 looks", d["text"].splitlines())
        self.assertIn("  +2 more", d["text"].splitlines())
        self.assertIn("  APDO 6 13.90-13.90 V: up leg 90 mV high, 1 level", d["text"].splitlines())
        for n in range(len(rec)):   # every cut, inside the lists too
            with self.assertRaises(ValueError):
                pb.decode_tool_record(rec[:n])
        blob = bytes.fromhex((FIXTURES / "psc3_fh22_140w.hex").read_text().strip())
        self.assertNotIn("probe_lists", pb.decode_blob(blob))
        r = pb.decode_blob(blob + lists)
        self.assertEqual(r["probe_lists"], want)
        self.assertEqual(r["fw"], pb.decode_blob(blob)["fw"])
        self.assertIn("up/down (the leg that landed high):", pb.render_text(r).splitlines())

    def test_v7_refuses_a_cut_record(self):
        rec = bytes.fromhex((FIXTURES / "tool_v7_gold.hex").read_text().strip())
        for n in range(len(rec)):   # every cut, inside a cell's fields too
            with self.assertRaises(ValueError):
                pb.decode_tool_record(rec[:n])
        with self.assertRaises(ValueError):
            pb.decode_tool_record(rec + b"\0")


class Reboot(unittest.TestCase):
    def test_poll_state(self):
        run = {"state": "running"}
        self.assertEqual(pd_spec.poll_state(run, 1000, 3000), "running")
        self.assertEqual(pd_spec.poll_state({"state": "finished"}, 1000, 3000), "ended")
        self.assertEqual(pd_spec.poll_state(run, 90000, 800), "reboot")            # uptime went back
        self.assertEqual(pd_spec.poll_state({"state": "idle"}, 1000, 3000), "reboot")   # a run never reads idle once started
        self.assertEqual(pd_spec.poll_state(run, None, 3000), "running")
        # The START's wait for the charger is a run in progress; a refusal after it reads idle with the start byte that says no.
        self.assertEqual(pd_spec.poll_state({"state": "waiting", "start": "ok"}, 1000, 3000), "running")
        self.assertEqual(pd_spec.poll_state({"state": "idle", "start": "no PD source"}, 1000, 3000), "refused")
        self.assertEqual(pd_spec.poll_state({"state": "idle", "start": "ok"}, 1000, 3000), "reboot")

    def test_status_waiting_flag(self):
        p = bytearray(17)
        p[10] = 2
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["state"], st["start"]), ("waiting", "ok"))
        self.assertIn("waiting for the charger", kr.render_pdspec({"pdspec": st}))
        p[0] = 1
        self.assertEqual(kr.decode_pdspec_status(bytes(p))["state"], "running")   # the flag only reads on an idle block
        p[10] = 0
        p[0] = 0
        p[2] = 2
        self.assertEqual(kr.decode_pdspec_status(bytes(p))["state"], "idle")

    def test_status_chain_byte(self):
        st = kr.decode_pdspec_status(bytes(19))
        self.assertEqual((st["chained"], st["chain"]), (None, None))   # older firmware: no byte 19
        p = bytearray(20)
        p[19] = 1 | 2 << 1
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["chained"], st["chain"]), (True, "started"))
        self.assertIn("started by the charger test", kr.render_pdspec({"pdspec": st}))
        p[19] = 5 << 1
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["chained"], st["chain"]), (False, "cancelled"))
        self.assertIn("Then PD Spec cancelled", kr.render_pdspec({"pdspec": st}))

    def test_status_save_byte(self):
        p = bytearray(17)
        self.assertIsNone(kr.decode_pdspec_status(bytes(p))["save"])   # older firmware: 17 bytes
        p = bytearray(19)
        p[17] = 4   # summary only (firmware before 2026-12-19: the card had no charger test)
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual(st["save"], "summary")
        self.assertIn("older firmware", kr.render_pdspec({"pdspec": st}))
        p[17], p[18] = 3, 5   # same as the saved run, seen 5 times
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["save"], st["seen"]), ("same", 5))
        self.assertIn("seen 5 times", kr.render_pdspec({"pdspec": st}))
        p[17], p[18] = 7, 0   # a partial run over a card's full one: nothing written
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual(st["save"], "kept")
        self.assertIn("Full run kept: this partial run is not saved", kr.render_pdspec({"pdspec": st}))
        # a run that stopped saves nothing: the status says why (Blade H1 bank, 2026-12-16: "source list changed", save none)
        p[0], p[1], p[17], p[18] = kr.PSC_STATES.index("finished"), kr.PSC_STOPS.index("source list changed"), 0, 0
        st = kr.decode_pdspec_status(bytes(p))
        self.assertIn("NOTE: not saved: only a finished run is saved, this one stopped (source list changed)", kr.render_pdspec({"pdspec": st}))
        p[1] = kr.PSC_STOPS.index("done")
        self.assertNotIn("not saved", kr.render_pdspec({"pdspec": kr.decode_pdspec_status(bytes(p))}))

    def test_status_save_failed_and_saved_run_read(self):
        p = bytearray(17)
        self.assertFalse(kr.decode_pdspec_status(bytes(p))["save_failed"])
        p[10] = 0x80   # the finished run was not saved whole (storage full)
        self.assertTrue(kr.decode_pdspec_status(bytes(p))["save_failed"])
        self.assertIn("not saved whole to its card", kr.render_pdspec({"pdspec": kr.decode_pdspec_status(bytes(p))}))
        blob = bytes(range(100))
        sent = []

        class Link:
            def call(self, cmd, req):
                sent.append(bytes(req))
                at = req[-2] | req[-1] << 8
                part = blob[at:at + 48]

                class R:
                    payload = bytes([at & 255, at >> 8, len(blob), 0, len(part)]) + part
                return R()
        self.assertEqual(kr.pdspec_read_blob(Link(), 0x0102), blob)   # op 4, the card number, then the offset
        self.assertEqual(sent[:3], [bytes([4, 2, 1, 0, 0]), bytes([4, 2, 1, 48, 0]), bytes([4, 2, 1, 96, 0])])
        sent.clear()
        self.assertEqual(kr.pdspec_read_blob(Link()), blob)   # op 2: RAM, else the newest saved run
        self.assertEqual(sent[0], bytes([2, 0, 0]))

    def test_saved_run_seen(self):
        # op 5's reply as tests/test_remote_proto.cpp's dispatcher sends it: card 7, 3 times, last at boot 0x0102, now boot 0x0105
        rsp = bytes([7, 0, 3, 0, 2, 1, 4, 3, 2, 1, 5, 1, 0x0D, 0x0C, 0x0B, 0x0A])
        sent = []

        class Link:
            def __init__(self, payload=rsp, err=None):
                self.payload, self.err = payload, err

            def call(self, cmd, req):
                sent.append(bytes(req))
                if self.err is not None:
                    raise kr.RemoteError(self.err, cmd)
                outer = self

                class R:
                    payload = outer.payload
                return R()
        s = kr.pdspec_seen(Link(), 7)
        self.assertEqual(sent[-1], bytes([5, 7, 0]))
        self.assertEqual((s["card"], s["times"], s["boots"], s["uptime_s"], s["now_boots"], s["now_uptime_s"]),
                         (7, 3, 0x0102, 0x01020304, 0x0105, 0x0A0B0C0D))
        self.assertEqual((s["boots_ago"], s["ago_s"]), (3, None))
        self.assertEqual(kr.pdspec_seen_text(s), "card 7: seen 3 times, last 3 boots ago")
        same = bytes([7, 0, 3, 0, 5, 0, 100, 0, 0, 0, 5, 0, 0x2C, 0x01, 0, 0])   # boot 5, uptime 100 s; now boot 5, uptime 300 s
        s = kr.pdspec_seen(Link(same))
        self.assertEqual(sent[-1], bytes([5, 0, 0]))
        self.assertEqual(s["ago_s"], 200)
        self.assertIn("seen 3 times, last 3 min ago (", kr.pdspec_seen_text(s))
        self.assertEqual(kr.pdspec_seen_text(kr.pdspec_seen(Link(bytes([7, 0, 1, 0]) + bytes(12)))), "card 7: seen once (never repeated)")
        self.assertEqual(kr.pdspec_seen_text(kr.pdspec_seen(Link(bytes(16)))), "no saved run")
        self.assertIsNone(kr.pdspec_seen(Link(err=kr.STATUS_BAD_ARG)))   # firmware before op 5
        self.assertIn("not reported", kr.pdspec_seen_text(None))
        with self.assertRaises(kr.RemoteError):
            kr.pdspec_seen(Link(err=kr.STATUS_BUSY))

    def test_status_cable_reattach_and_refusal(self):
        p = bytearray(17)
        p[10] = 2 | 8   # waiting, re-attached to present the cable
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["reattach"], st["cable_refusal"]), (True, None))
        self.assertIn("re-attached the charger to present the cable", kr.render_pdspec({"pdspec": st}))
        p[10] = 8 | 2 << 4   # refused after the re-attach: the Ra still saw a contract
        p[2] = kr.PSC_STARTS.index("cable not presented")
        st = kr.decode_pdspec_status(bytes(p))
        self.assertEqual((st["start"], st["cable_refusal"]), ("cable not presented", "contract"))
        text = kr.render_pdspec({"pdspec": st})
        self.assertIn("last start refused: cable not presented", text)
        self.assertIn("cable not presented: contract", text)
        p[10] = 7 << 4
        self.assertEqual(kr.decode_pdspec_status(bytes(p))["cable_refusal"], "not presented")

    def test_family_times(self):
        seen = [("Transitions", 0), ("PPS/AVS", 40), ("PPS timeout", 400), ("Detach", 430)]
        self.assertEqual(pd_spec.family_times(seen, 445), {"Transitions": 40, "PPS/AVS": 360, "PPS timeout": 30, "Detach": 15})
        self.assertIn("PPS/AVS 360 s", pd_spec.family_text(pd_spec.family_times(seen, 445)))


class Segments(unittest.TestCase):
    """The blobs a list change splits a START into: two real runs of the firmware's session (tests/test_ui_pdspec_session.cpp, a 20 V level
    moved to 12 V mid-run): the first ended on the change, the second ran on the new list."""
    @staticmethod
    def blob(n):
        return bytes.fromhex((ROOT / "tests" / "fixtures" / f"pdspec_seg{n}.hex").read_text())

    def test_segment_tag_and_change_trailer(self):
        a, b = pb.decode_blob(self.blob(0)), pb.decode_blob(self.blob(1))
        self.assertEqual(a["stop"], "done")
        self.assertTrue(a["segment"]["continues"])
        self.assertEqual(a["segment"]["index"], 0)
        self.assertEqual(a["segment"]["act"], "Request")
        self.assertTrue(a["caps_change"]["cont"])
        self.assertEqual(a["caps_change"]["why"], "voltage")
        self.assertFalse(b["segment"]["continues"])
        self.assertEqual(b["segment"]["index"], 1)
        self.assertEqual(a["segment"]["next_id"], b["segment"]["list_id"])   # the second run stands on the list the first ended on
        self.assertIsNone(a.get("probe_lists"))   # the header-only list that carries the tag is no list

    def test_start_runs_are_the_cards_that_changed(self):
        b0, b1 = self.blob(0), self.blob(1)
        before = {3: b0}
        after = {3: b0, 4: b1, 5: b0}   # card 3 unchanged (not this START's); 4 and 5 are new
        runs = pd_spec.new_runs(before, after)
        self.assertEqual([no for no, _ in runs], [5, 4])   # run index 0 before run index 1
        text = pd_spec.runs_text(runs)
        self.assertEqual(text.count("sig "), 2)
        self.assertIn("card 5: presentation 1, run 1, sig ", text.splitlines()[0])
        self.assertIn("2 source lists judged", text)   # the merged report follows the lines
        self.assertEqual(pd_spec.new_runs(after, after), [])
        self.assertNotIn("source lists", pd_spec.runs_text(runs[:1]))

    def test_saved_runs_read_each_card(self):
        keep = (kr._card_numbers, kr.pdspec_read_blob)
        try:
            kr._card_numbers = lambda link: [3, 4, 5]
            kr.pdspec_read_blob = lambda link, card=None: {3: b"", 4: self.blob(0), 5: self.blob(1)}[card]
            self.assertEqual(sorted(kr.pdspec_saved_runs(None)), [4, 5])
            out = kr.cmd_pd_spec(None, type("A", (), {"pdspec_cmd": "saved"})())
            self.assertEqual([x["card"] for x in out["pdspec_saved"]], [4, 5])
            text = kr.render_pdspec(out)
            self.assertEqual(len(text.splitlines()), 2)
            self.assertIn("card 4: presentation 1, run 1", text)
            kr.pdspec_read_blob = lambda link, card=None: b""
            self.assertIn("no card keeps", kr.render_pdspec(kr.cmd_pd_spec(None, type("A", (), {"pdspec_cmd": "saved"})())))
        finally:
            kr._card_numbers, kr.pdspec_read_blob = keep

    def test_the_merged_view_keeps_the_worst_cell(self):
        a, b = pb.decode_blob(self.blob(0)), pb.decode_blob(self.blob(1))
        m = pb.merge_segments([b, a])   # any order
        self.assertEqual(len(m["lists"]), 2)
        self.assertEqual(m["lists"][0]["why"], "voltage")
        self.assertEqual(m["tally"]["fail"], max(a["tally"]["fail"], b["tally"]["fail"]))
        for c, ca, cb in zip(m["checks"], a["checks"], b["checks"]):
            self.assertEqual(c["n"], ca["n"] + cb["n"])
            if ca["verdict"] == "fail" or cb["verdict"] == "fail":
                self.assertEqual(c["verdict"], "fail")
        self.assertTrue(any(c["fail_lists"] for c in m["checks"]) == (m["tally"]["fail"] > 0))
        text = pb.render_text(m)
        self.assertIn("2 source lists judged", text)
        self.assertIn("list 1:", text)
        self.assertIn("the run goes on in the next record", pb.render_text(a))
        self.assertIs(pb.merge_segments([a]), a)


    def test_a_presentation_pass_tag(self):
        """Flag bit1 = a presentation follows, bit2 = the list is the one an earlier presentation judged (SegTag in result.hpp)."""
        b = bytearray(self.blob(1))
        g = len(b) - pb.SEG_BYTES
        b[g] = 2 | 4
        b[g + 2] = 1   # the second presentation
        r = pb.decode_blob(bytes(b))
        self.assertTrue(r["segment"]["next_pass"])
        self.assertTrue(r["segment"]["same"])
        self.assertEqual(r["segment"]["pass"], 1)
        self.assertIn("presentation 2", pb.render_text(r))
        m = pb.merge_segments([pb.decode_blob(self.blob(1)) | {"segment": dict(pb.decode_blob(self.blob(1))["segment"], index=0)}, r])
        self.assertEqual(m["lists"][1]["pass"], 1)
        self.assertTrue(m["lists"][1]["same"])
        self.assertIn("presentation 2", pb.render_text(m))
        l = FakeLink()
        kr.pdspec_start(l, 0x21, True, unlocks=True)
        self.assertEqual(l.sent[0], bytes([kr.PSC_START, 0x21, kr.PSC_FLAG_CONFIRM | kr.PSC_FLAG_UNLOCKS]))
        self.assertEqual(kr.PSC_FLAG_UNLOCKS, 16)

    def test_report_merges_several_files(self):
        with tempfile.TemporaryDirectory() as d:
            files = []
            for n in (0, 1):
                p = Path(d) / f"r{n}.json"
                p.write_text(json.dumps(pd_spec.saved_result(self.blob(n), "x")))
                files.append(str(p))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(pd_spec.main(["report"] + files), 0)
            self.assertIn("2 source lists judged", out.getvalue())


class Cli(unittest.TestCase):
    def test_run_needs_confirm_and_touches_no_device(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools/pd_spec.py"), "run", "--charger", "x"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 1)
        self.assertIn("--confirm", r.stderr)

    def test_remote_parser_takes_the_pd_spec_commands(self):
        p = kr.build_parser()
        a = p.parse_args(["pd-spec", "start", "--families", "transitions,detach", "--confirm"])
        self.assertEqual((a.command, a.pdspec_cmd, a.families, a.confirm), ("pd-spec", "start", "transitions,detach", True))
        self.assertFalse(a.pps_full)
        self.assertTrue(p.parse_args(["pd-spec", "start", "--pps-full", "--confirm"]).pps_full)
        for argv in (["pd-spec", "start", "--any-list", "--confirm"],):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                p.parse_args(argv)   # the flag is gone
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            pd_spec.build_parser().parse_args(["run", "--any-list", "--confirm"])
        self.assertTrue(pd_spec.build_parser().parse_args(["run", "--pps-full", "--confirm"]).pps_full)
        for c in ("status", "result", "saved", "stop"):
            self.assertEqual(p.parse_args(["pd-spec", c]).pdspec_cmd, c)

    def test_family_names_and_masks(self):
        self.assertEqual(kr.parse_families("all"), 0)
        self.assertEqual(kr.parse_families("0x3f"), 0x3F)
        self.assertEqual(kr.parse_families("transitions,detach"), 0x8021)   # a name list is the new form (bit 15)
        self.assertEqual(kr.parse_families("pps-steps, Hard Reset"), 0x8032)   # the old name still reads
        self.assertEqual(kr.parse_families("PPS/AVS"), 0x8042)
        self.assertEqual(kr.parse_families("fixed,epr-avs,caps"), 0x8000 | 1 | 0x80 | 0x1F00)
        self.assertEqual(kr.parse_families("r32,r33"), 0x8000 | 0x800 | 0x1000)
        self.assertEqual(kr.parse_families("0x9fff"), 0x9FFF)
        self.assertEqual([kr.parse_pdspec_cable(c) for c in (None, "off", "3A", "5a", "epr", "vendor:2", "saved:3", "7")], [0, 1, 2, 3, 4, 18, 67, 7])
        with self.assertRaises(SystemExit):
            kr.parse_pdspec_cable("usb4")
        with self.assertRaises(SystemExit):
            kr.parse_families("0x2000")
        with self.assertRaises(SystemExit):
            kr.parse_families("transitions,nope")


class FakeLink:
    """Answers CMD_PD_SPEC from a canned blob; records the requests."""

    def __init__(self, blob=b"\x01" * 100):
        self.blob = blob
        self.sent = []

    def call(self, cmd, payload=b""):
        assert cmd == kr.CMD_PD_SPEC
        self.sent.append(bytes(payload))
        if payload[0] == kr.PSC_READ:
            off = int.from_bytes(payload[1:3], "little")
            ch = self.blob[off:off + kr.PSC_CHUNK]
            return type("R", (), {"payload": off.to_bytes(2, "little") + len(self.blob).to_bytes(2, "little") + bytes([len(ch)]) + ch})()
        # running, stop 0, start ok, family PPS/AVS, item 4 of 12, families 0x23, fails 1 passes 2 skips 3, release unconfirmed
        st = bytes([1, 0, 0, 1, 4, 12, 0x23, 1, 2, 3, 1]) + (9).to_bytes(2, "little") + (75).to_bytes(2, "little") + \
            len(self.blob).to_bytes(2, "little")
        return type("R", (), {"payload": st})()


class Remote(unittest.TestCase):
    def test_command_id(self):
        self.assertEqual(kr.CMD_PD_SPEC, 0x5A)

    def test_name_tables_follow_the_firmware_headers(self):
        t = pb.load_tables()
        self.assertEqual(kr.PSC_STARTS, t["starts"])
        self.assertEqual(kr.PSC_STOPS, t["stops"])
        self.assertEqual(kr.PSC_FAMILIES, t["families"])
        self.assertEqual(kr.PSC_UNIT_MASK, (1 << len(t["families"])) - 1)
        self.assertEqual(kr.PSC_FAMILY_MASK, pb.FAM_ALL)
        self.assertEqual(kr.PSC_FAM_BITS, [(k, b) for b, k, _ in pb.FAM_BITS])
        self.assertEqual(kr.PSC_CABLES["epr"], 4)

    def test_status_decode_and_render(self):
        s = kr.pdspec_status(FakeLink())
        self.assertEqual((s["state"], s["start"], s["family"], s["item"], s["items"], s["families"]),
                         ("running", "ok", "PPS/AVS", 4, 12, 0x23))
        self.assertEqual(s["families_text"], "Transitions, PPS/AVS, Detach")
        self.assertEqual((s["fails"], s["passes"], s["skips"], s["score"], s["elapsed_s"], s["blob_len"]), (1, 2, 3, 9, 75, 100))
        self.assertTrue(s["release_unconfirmed"])
        text = kr.render_pdspec({"pdspec": s})
        self.assertIn("PPS/AVS 4/12", text)
        self.assertIn("score 9", text)
        self.assertIn("unplug", text)

    def test_status_held_at_the_list_warning(self):
        # flags bit1 (waiting) + bit2 (held): the wire value is 6 and the state reads listwarn; a run in flight keeps its state
        class Held(FakeLink):
            def call(self, cmd, payload=b""):
                st = bytearray(FakeLink().call(cmd, payload).payload)
                st[0], st[10] = 0, 6
                return type("R", (), {"payload": bytes(st)})()
        s = kr.pdspec_status(Held())
        self.assertEqual(s["state"], "listwarn")
        self.assertIn("start again", kr.render_pdspec({"pdspec": s}))
        self.assertEqual(pd_spec.poll_state(s, None, None), "listwarn")
        self.assertEqual(pd_spec.poll_state({"state": "waiting", "start": "ok"}, None, None), "running")

    def test_status_too_short(self):
        class Short(FakeLink):
            def call(self, cmd, payload=b""):
                return type("R", (), {"payload": b"\x00" * 16})()
        with self.assertRaises(kr.FrameError):
            kr.pdspec_status(Short())

    def test_start_payload_and_confirm(self):
        l = FakeLink()
        kr.pdspec_start(l, families=0x21, confirm=True)
        self.assertEqual(l.sent[0], bytes([kr.PSC_START, 0x21, kr.PSC_FLAG_CONFIRM]))
        kr.pdspec_start(l, confirm=True)
        self.assertEqual(l.sent[1], bytes([kr.PSC_START, 0, kr.PSC_FLAG_CONFIRM]))
        kr.pdspec_start(l, families=0x02, confirm=True, full20=True)
        self.assertEqual(l.sent[2], bytes([kr.PSC_START, 0x02, kr.PSC_FLAG_CONFIRM | kr.PSC_FLAG_FULL20]))
        self.assertEqual(kr.PSC_FLAG_FULL20, 2)
        with self.assertRaises(SystemExit):
            kr.pdspec_start(FakeLink(), confirm=False)
        with self.assertRaises(SystemExit):
            kr.pdspec_start(FakeLink(), families=0x2000, confirm=True)
        # the 1.4 form: op, families lo, flags, families hi, cable
        kr.pdspec_start(l, families=0x8021, confirm=True, cable=kr.parse_pdspec_cable("3a"))
        self.assertEqual(l.sent[-1], bytes([kr.PSC_START, 0x21, kr.PSC_FLAG_CONFIRM, 0x80, 2]))
        kr.pdspec_start(l, confirm=True, cable=4)
        self.assertEqual(l.sent[-1], bytes([kr.PSC_START, 0, kr.PSC_FLAG_CONFIRM, 0, 4]))
        self.assertFalse(hasattr(kr, "PSC_FLAG_ANY_LIST"))   # start flag bit 2 is retired

    def test_read_blob_chunks(self):
        l = FakeLink(bytes(range(100)))
        self.assertEqual(kr.pdspec_read_blob(l), bytes(range(100)))
        self.assertEqual([int.from_bytes(s[1:3], "little") for s in l.sent], [0, 48, 96])

    def test_result_without_a_blob_is_one_line(self):
        # A refused start (or no run yet) leaves no blob: the result command says so in one line, no traceback (hardware 2026-11-29).
        for start, tail in ((0, ""), (3, " (last start refused: ")):
            class Empty(FakeLink):
                def call(self, cmd, payload=b""):
                    if payload[0] == kr.PSC_READ:
                        return type("R", (), {"payload": b"\x00\x00\x00\x00\x00"})()
                    st = bytearray(FakeLink().call(cmd, payload).payload)
                    st[0], st[2] = 0, start   # idle, the last start's code
                    return type("R", (), {"payload": bytes(st)})()
            a = type("A", (), {"pdspec_cmd": "result"})()
            r = kr.cmd_pd_spec(Empty(), a)
            self.assertIsNone(r["pdspec_result"])
            text = kr.render_pdspec(r)
            self.assertTrue(text.startswith("pd-spec: no result"))
            self.assertNotIn("\n", text)
            self.assertTrue(tail in text)

    def test_stop(self):
        l = FakeLink()
        kr.pdspec_stop(l)
        self.assertEqual(l.sent[0], bytes([kr.PSC_STOP]))


if __name__ == "__main__":
    unittest.main()
