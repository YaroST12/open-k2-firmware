// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD spec section's texts (k2/ui/spec_text.hpp): the cell value, the grid cell, the detail rows and the quantized value a cell keeps.
#include <cstdint>
#include <cstring>
#include <string_view>

#include "test_util.h"
#include "k2/chargertest/spec_section.hpp"
#include "k2/ui/spec_text.hpp"
#include "k2/ui/spec_row.hpp"

using namespace k2;
namespace sc = pdspec;

static std::string_view value_text(sc::Unit u, std::int32_t v) {
    static StrBuf<24> s;
    s.clear();
    spectext::put_value(s, u, v);
    return s.view();
}

static void test_quantize() {
    using specsec::quantize; using specsec::dequantize; using specsec::kUnseen;
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Us, 1234)), 12);        // 0.1 ms steps
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Us, 1250)), 13);        // half rounds away from zero
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Us, -1250)), -13);
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Mv, 5049)), 505);       // 10 mV steps
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Mv, -5049)), -505);
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Count, 7)), 7);
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Ms, 90)), 90);
    // Never seen: the sentinel, for every unit, and for anything past it.
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Us, sc::kNever)), static_cast<int>(kUnseen));
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Mv, 2147483647)), static_cast<int>(kUnseen));
    CHECK_EQ(dequantize(sc::Unit::Count, kUnseen), static_cast<std::int32_t>(sc::kNever));
    // Saturates, never wraps; the sentinel stays out of reach of a real value.
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Count, 100000)), 32766);
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Count, -100000)), -32766);
    CHECK_EQ(static_cast<int>(quantize(sc::Unit::Us, sc::kNever - 1)), 32766);
    CHECK_EQ(dequantize(sc::Unit::Us, 12), 1200);
    CHECK_EQ(dequantize(sc::Unit::Mv, -505), -5050);
}

static void test_value_text() {
    CHECK_COND(value_text(sc::Unit::Us, 12300) == "12.3ms");
    CHECK_COND(value_text(sc::Unit::Us, -400) == "-0.4ms");
    CHECK_COND(value_text(sc::Unit::Ms, 90) == "90ms");
    CHECK_COND(value_text(sc::Unit::Mv, 5050) == "5.05V");
    CHECK_COND(value_text(sc::Unit::Mv, -120) == "-0.12V");
    CHECK_COND(value_text(sc::Unit::Count, 3) == "3");
    CHECK_COND(value_text(sc::Unit::Count, -2147483647 - 1) == "-2147483648");
    CHECK_COND(value_text(sc::Unit::Us, static_cast<std::int32_t>(sc::kNever)) == "not seen");
}

static const sc::CheckDef& cdef(sc::Check c) { return sc::kDefs[static_cast<std::size_t>(c)]; }

static void test_limit_text() {
    StrBuf<24> s;
    spectext::put_limit(s, cdef(sc::Check::AcceptTime), 0, 5000);
    CHECK_COND(s.view().substr(0, 4) == "max ");
    s.clear();
    spectext::put_limit(s, cdef(sc::Check::Accuracy), 4750, 5250);
    CHECK_COND(s.view() == "4.75V-5.25V");
    s.clear();
    spectext::put_limit(s, cdef(sc::Check::Overshoot), -sc::kOpenLimit, 500);   // an open low side: only the bound that applies
    CHECK_COND(s.view() == "max 0.50V");
    // The limit a cell keeps: the same text, the open side through the sentinel.
    sc::Agg a;
    a.n = 1; a.worst = 520; a.lo = -sc::kOpenLimit; a.hi = 500;
    s.clear();
    spectext::put_limit(s, cdef(sc::Check::Overshoot), specsec::cell_of(sc::Check::Overshoot, a));
    CHECK_COND(s.view() == "max 0.50V");
    a.lo = 500; a.hi = sc::kOpenLimit;
    s.clear();
    spectext::put_limit(s, cdef(sc::Check::Overshoot), specsec::cell_of(sc::Check::Overshoot, a));
    CHECK_COND(s.view() == "min 0.50V");
}
static void test_limit_quantize() {
    using specsec::quantize_limit; using specsec::dequantize_limit; using specsec::kUnseen;
    CHECK_EQ(int(quantize_limit(sc::Unit::Us, 25000)), 250);
    CHECK_EQ(dequantize_limit(sc::Unit::Us, 250, true), 25000);
    CHECK_EQ(int(quantize_limit(sc::Unit::Mv, 5250)), 525);
    CHECK_EQ(int(quantize_limit(sc::Unit::Mv, -5250)), -525);
    CHECK_EQ(int(quantize_limit(sc::Unit::Mv, sc::kOpenLimit)), int(kUnseen));      // the open sides
    CHECK_EQ(int(quantize_limit(sc::Unit::Mv, -sc::kOpenLimit)), int(kUnseen));
    CHECK_EQ(dequantize_limit(sc::Unit::Mv, kUnseen, true), sc::kOpenLimit);
    CHECK_EQ(dequantize_limit(sc::Unit::Mv, kUnseen, false), -sc::kOpenLimit);
    CHECK_EQ(dequantize_limit(sc::Unit::Ms, 90, false), 90);
}

static void test_where_text() {
    StrBuf<20> s;
    CHECK_COND(spectext::put_where(static_cast<int>(sc::Check::PsRdyTime), 2, 3, s));
    CHECK_COND(s.view() == "PDO 2 to 3");
    s.clear();
    // A programmable move: APDO 5, step class 2, down, 10.9 V.
    CHECK_COND(spectext::put_where(static_cast<int>(sc::Check::PpsAccuracy), 0x80 | (2 << 4) | 5, 109, s));
    CHECK_COND(s.view() == "APDO 5 c2 dn 10.9V");
    s.clear();
    CHECK_COND(spectext::put_where(static_cast<int>(sc::Check::AvsBand), 0x03, 250, s));
    CHECK_COND(s.view() == "APDO 3 c0 up 25.0V");
    s.clear();
    CHECK_COND(!spectext::put_where(static_cast<int>(sc::Check::SourceReset), 0, 0, s));   // no object: "the source"
    CHECK_COND(s.view() == "the source");
}

static specsec::Cell cell_of(sc::Verdict v, unsigned fails, std::int16_t value, sc::Skip sk = sc::Skip::None) {
    return specsec::make_cell(v, sk, fails, value);
}

static void test_cell_text() {
    StrBuf<24> s;
    std::string_view shown;
    // Pass: the value alone.
    CHECK_EQ(static_cast<int>(spectext::cell_view(0, cell_of(sc::Verdict::Pass, 0, 123), s, shown)), static_cast<int>(kit::Verdict::Pass));
    CHECK_COND(shown == "12.3ms");   // AcceptTime is in us: 123 x 0.1 ms
    // Fail: the value and the count.
    s.clear();
    CHECK_EQ(static_cast<int>(spectext::cell_view(8, cell_of(sc::Verdict::Fail, 3, 505), s, shown)), static_cast<int>(kit::Verdict::Fail));
    CHECK_COND(shown == "5.05V, 3 fail");
    // Unverified: the number, no pass/fail look.
    s.clear();
    CHECK_EQ(static_cast<int>(spectext::cell_view(11, cell_of(sc::Verdict::Unverified, 0, 40), s, shown)), static_cast<int>(kit::Verdict::None));
    CHECK_COND(!shown.empty());
    // Skip: the reason, struck out by the grid.
    s.clear();
    CHECK_EQ(static_cast<int>(spectext::cell_view(9, cell_of(sc::Verdict::Skip, 0, 0, sc::Skip::NoPps), s, shown)), static_cast<int>(kit::Verdict::Skip));
    CHECK_COND(shown == sc::skip_name(sc::Skip::NoPps));
    // Pending: an empty cell.
    s.clear();
    CHECK_EQ(static_cast<int>(spectext::cell_view(9, cell_of(sc::Verdict::Pending, 0, 0), s, shown)), static_cast<int>(kit::Verdict::Pending));
    CHECK_COND(shown.empty());
    // The same cell in a nutshell: the most extreme value any cell can hold still fits the 24-byte buffer whole.
    s.clear();
    spectext::cell_view(0, cell_of(sc::Verdict::Fail, 255, -32766), s, shown);
    CHECK_COND(shown == "-3276.6ms, 255 fail");
    s.clear();
    spectext::cell_view(8, cell_of(sc::Verdict::Fail, 255, -32766), s, shown);
    CHECK_COND(shown == "-327.66V, 255 fail");
    s.clear();
    spectext::cell_view(8, cell_of(sc::Verdict::Fail, 255, specsec::kUnseen), s, shown);
    CHECK_COND(shown == "not seen, 255 fail");
}

static void test_detail_rows() {
    StrBuf<20> s;
    std::uint16_t col = 0;
    const specsec::Cell pass = cell_of(sc::Verdict::Pass, 0, 123);
    spectext::detail_value(0, 0, pass, s, col);
    CHECK_COND(s.view() == "Pass");
    s.clear();
    spectext::detail_value(1, 0, pass, s, col);
    CHECK_COND(s.view() == "12.3ms");
    // A cell with no detail (a journal written before it) reads the limit, the count and the place as dim "-".
    for (int row : {2, 3, 5}) {
        s.clear(); col = 0;
        spectext::detail_value(row, 0, pass, s, col);
        CHECK_COND(s.view() == "-");
        CHECK_EQ(int(col), int(kDim));
    }
    s.clear();
    spectext::detail_value(4, 0, pass, s, col);
    CHECK_COND(s.view() == "0");
    // The penalty is the check's weight times its fails.
    const specsec::Cell bad = cell_of(sc::Verdict::Fail, 2, 505);
    s.clear();
    spectext::detail_value(6, 8, bad, s, col);
    CHECK_EQ(static_cast<unsigned>(s.view().empty() ? 0 : s.view()[0] - '0') > 0u, true);
    s.clear();
    spectext::detail_value(0, 8, bad, s, col);
    CHECK_COND(s.view() == "Fail");
    // With the detail in the cell they all read.
    sc::Agg a;
    a.n = 4; a.fails = 2; a.worst = 5050; a.lo = 4750; a.hi = 5250; a.a = 0x02; a.b = 3;
    const specsec::Cell kept = specsec::cell_of(sc::Check::Accuracy, a);
    s.clear();
    spectext::detail_value(2, 8, kept, s, col);
    CHECK_COND(s.view() == "4.75V-5.25V");
    s.clear();
    spectext::detail_value(3, 8, kept, s, col);
    CHECK_COND(s.view() == "4");
    s.clear();
    spectext::detail_value(5, 8, kept, s, col);
    CHECK_COND(s.view() == "PDO 2 to 3");
    // Skip: the reason in the Worst row, no limit.
    const specsec::Cell skip = cell_of(sc::Verdict::Skip, 0, 0, sc::Skip::NoPps);
    s.clear();
    spectext::detail_value(1, 9, skip, s, col);
    CHECK_STR(s.c_str(), sc::skip_name(sc::Skip::NoPps));   // packed: compare decoded
    s.clear();
    spectext::detail_value(0, 9, skip, s, col);
    CHECK_COND(s.view() == "Skip");
    // Skip and pending: every value reads dim, the Count "0" and the not-judged rows included.
    for (const specsec::Cell &nj : {skip, cell_of(sc::Verdict::Pending, 0, 0)}) {
        for (int row = 0; row <= 6; row++) {
            s.clear(); col = 0;
            spectext::detail_value(row, 9, nj, s, col);
            CHECK_EQ(int(col), int(kDim));
        }
    }
    // An inferred limit is reported, never judged: Unverified.
    s.clear();
    spectext::detail_value(0, static_cast<int>(sc::Check::PpsSettle), cell_of(sc::Verdict::Unverified, 0, 40), s, col);
    CHECK_COND(s.view() == "Unverified");
}

// The user's decision of 2026-11-16: a resumed run reads the same limit, count and place as the live one. Every check of a result is
// shown from the engine's aggregates (the live cells), then through both wire forms and back (the journal's two records), and every
// Detail row must read the same text and colour; and each of them equals what the aggregate itself says.
static void test_a_restored_cell_shows_what_the_live_one_does() {
    std::array<sc::Agg, sc::kChecks> agg{};
    for (std::size_t i = 0; i < specsec::kCells; ++i) {
        sc::Agg& a = agg[static_cast<std::size_t>(specsec::kOrder[i])];
        const sc::CheckDef& d = sc::kDefs[static_cast<std::size_t>(specsec::kOrder[i])];
        a.n = static_cast<std::uint16_t>(1 + 37 * i);
        a.fails = static_cast<std::uint16_t>(i % 3);
        a.worst = d.unit == sc::Unit::Mv ? 5000 + 13 * static_cast<int>(i) : 1000 + 250 * static_cast<int>(i);
        a.lo = d.unit == sc::Unit::Mv ? 4750 : 0;
        a.hi = d.unit == sc::Unit::Mv ? 5250 : 2500 + 100 * static_cast<int>(i);
        if (d.kind == sc::Kind::Range && i % 2) a.lo = -sc::kOpenLimit;   // overshoots: one open side
        if (d.kind == sc::Kind::Range && i % 4 == 0) { a.lo = 4750; a.hi = sc::kOpenLimit; }
        a.a = static_cast<std::uint8_t>(0x10 + i); a.b = static_cast<std::uint8_t>(20 + i);
    }
    const specsec::Result live = specsec::from_aggs(agg, specsec::End::Done, 0, false);
    std::array<std::uint8_t, specsec::kWireBytes> w{};
    std::array<std::uint8_t, specsec::kDetailBytes> dw{};
    specsec::to_wire(live, w);
    specsec::to_detail_wire(live, dw);
    specsec::Result back;
    CHECK_COND(specsec::from_wire(w.data(), w.size(), back));
    CHECK_COND(!back.same(live));   // the first record alone has no detail
    CHECK_COND(specsec::from_detail_wire(dw.data(), dw.size(), back));
    CHECK_COND(!back.same(live));   // the caps power rules' detail travels in the tail form
    std::array<std::uint8_t, specsec::kDetailTailBytes> tw{};
    specsec::to_detail_tail_wire(live, tw);
    CHECK_COND(specsec::from_detail_tail_wire(tw.data(), tw.size(), back));
    CHECK_COND(back.same(live));
    CHECK_EQ(dw.size(), static_cast<std::size_t>(8 * specsec::kCellsV2));
    CHECK_EQ(dw.size() + tw.size(), static_cast<std::size_t>(8 * specsec::kCells));
    CHECK_COND(!specsec::from_detail_tail_wire(tw.data(), tw.size() - 1, back));
    CHECK_COND(!specsec::from_detail_wire(dw.data(), dw.size() - 1, back));
    int judged = 0;
    for (std::size_t i = 0; i < specsec::kCells; ++i) {
        const int check = static_cast<int>(specsec::kOrder[i]);
        const sc::Agg& a = agg[static_cast<std::size_t>(check)];
        for (int row = 0; row < spectext::kDetailRows; ++row) {
            StrBuf<20> x, y;
            std::uint16_t cx = 0, cy = 0;
            spectext::detail_value(row, check, live.cells[i], x, cx);
            spectext::detail_value(row, check, back.cells[i], y, cy);
            CHECK_COND(x.view() == y.view());
            CHECK_EQ(int(cx), int(cy));
        }
        // And the cell's own text is the aggregate's: the limit as put_limit prints the bounds, the count, the place.
        if (!live.cells[i].measured()) continue;
        ++judged;
        StrBuf<20> lim, ref, cnt, at, refat;
        std::uint16_t col = 0;
        spectext::detail_value(2, check, back.cells[i], lim, col);
        spectext::put_limit(ref, sc::kDefs[static_cast<std::size_t>(check)], a.lo, a.hi);
        if (spectext::is_order(check)) {   // the PDO order's limit is its rule set in words, a caps rule's the PDP it used
            ref.clear();
            if (spectext::is_caps(check)) ref.put("PDP ").put_u32(std::uint32_t(a.lo) & 0xFFu).put(a.lo & 0x200 ? "W, no SCE" : a.lo & 0x100 ? "W, ext" : "W, PDOs");
            else ref.put(a.hi ? "AVS: fail if R3.2" : "spec order");
        }
        CHECK_COND(lim.view() == ref.view());
        spectext::detail_value(3, check, back.cells[i], cnt, col);
        StrBuf<20> refn;
        refn.put_u32(a.n);
        if (spectext::is_caps(check)) {   // a judged finding beside a note one: "N, 1 note"
            const std::int32_t soft = sc::caps_soft(static_cast<sc::Check>(check));
            if ((a.worst & soft) && (a.worst & ~soft & ~sc::kCapsNoSce)) refn.put(", 1 note");
        }
        CHECK_COND(cnt.view() == refn.view());
        spectext::detail_value(5, check, back.cells[i], at, col);
        spectext::put_where(check, a.a, a.b, refat);
        CHECK_COND(at.view() == refat.view());
    }
    CHECK_EQ(judged > 20, true);
}

static void test_from_aggs_and_wire() {
    std::array<sc::Agg, sc::kChecks> agg{};
    sc::Agg& acc = agg[static_cast<std::size_t>(sc::Check::AcceptTime)];
    acc.n = 2; acc.worst = 12340; acc.hi = 25000;
    sc::Agg& lvl = agg[static_cast<std::size_t>(sc::Check::Accuracy)];
    lvl.n = 3; lvl.fails = 2; lvl.worst = -5049; lvl.lo = 4750; lvl.hi = 5250;
    sc::Agg& set = agg[static_cast<std::size_t>(sc::Check::PpsSettle)];   // an inferred limit: measured, never judged
    set.n = 1; set.worst = 40;
    sc::Agg& unseen = agg[static_cast<std::size_t>(sc::Check::PpsMonotonic)];
    unseen.n = 1; unseen.worst = static_cast<std::int32_t>(sc::kNever);
    agg[static_cast<std::size_t>(sc::Check::AvsBand)].skip = sc::Skip::NoAvs;   // n == 0: not run
    const specsec::Result r = specsec::from_aggs(agg, specsec::End::Done, 0, true);
    auto cell = [&](sc::Check c) -> const specsec::Cell& {
        for (std::size_t i = 0; i < specsec::kCells; ++i) if (specsec::kOrder[i] == c) return r.cells[i];
        static const specsec::Cell none{};
        return none;
    };
    CHECK_EQ(int(cell(sc::Check::AcceptTime).verdict()), int(sc::Verdict::Pass));
    CHECK_EQ(int(cell(sc::Check::AcceptTime).value), 123);
    CHECK_EQ(int(cell(sc::Check::Accuracy).verdict()), int(sc::Verdict::Fail));
    CHECK_EQ(int(cell(sc::Check::Accuracy).fails), 2);
    CHECK_EQ(int(cell(sc::Check::Accuracy).value), -505);
    CHECK_EQ(int(cell(sc::Check::PpsSettle).verdict()), int(sc::Verdict::Unverified));
    CHECK_EQ(int(cell(sc::Check::PpsMonotonic).value), int(specsec::kUnseen));
    CHECK_EQ(int(cell(sc::Check::AvsBand).verdict()), int(sc::Verdict::Skip));
    CHECK_EQ(int(cell(sc::Check::AvsBand).skip()), int(sc::Skip::NoAvs));
    CHECK_EQ(int(cell(sc::Check::AvsBand).value), 0);
    CHECK_COND(r.unconfirmed);

    std::array<std::uint8_t, specsec::kWireBytes> w{};
    specsec::to_wire(r, w);
    specsec::Result back;
    CHECK_COND(specsec::from_wire(w.data(), w.size(), back));
    CHECK_COND(!back.same(r));   // the first form carries no detail (the second does, below)
    std::array<std::uint8_t, specsec::kDetailBytes> dw{};
    specsec::to_detail_wire(r, dw);
    CHECK_COND(specsec::from_detail_wire(dw.data(), dw.size(), back));
    std::array<std::uint8_t, specsec::kDetailTailBytes> tw{};
    specsec::to_detail_tail_wire(r, tw);
    CHECK_COND(specsec::from_detail_tail_wire(tw.data(), tw.size(), back));
    CHECK_COND(back.same(r));
    CHECK_EQ(int(back.cells[0].value), int(r.cells[0].value));
    CHECK_EQ(int(back.cells[8].n), 3);   // Accuracy: the engine's count rides along
    CHECK_EQ(w.size(), static_cast<std::size_t>(3 + 4 * specsec::kCells));
    // A different value is a different result (same() reads the number too).
    specsec::Result other = r;
    other.cells[0].value = static_cast<std::int16_t>(other.cells[0].value + 1);
    CHECK_COND(!other.same(r));
    // Negative values and the sentinel survive the little-endian halves.
    specsec::Result ext;
    ext.end = specsec::End::Done;
    ext.cells[0] = specsec::make_cell(sc::Verdict::Fail, sc::Skip::None, 300, -32766);
    ext.cells[1] = specsec::make_cell(sc::Verdict::Pass, sc::Skip::None, 0, specsec::kUnseen);
    specsec::to_wire(ext, w);
    CHECK_COND(specsec::from_wire(w.data(), w.size(), back));
    CHECK_EQ(int(back.cells[0].value), -32766);
    CHECK_EQ(int(back.cells[0].fails), 255);   // saturated
    CHECK_EQ(int(back.cells[1].value), int(specsec::kUnseen));
    // Damaged or foreign records are refused and leave the result alone.
    specsec::Result keep = r;
    CHECK_COND(!specsec::from_wire(w.data(), w.size() - 1, keep));
    CHECK_COND(keep.same(r));
    w[0] = specsec::kEndMax + 1;
    CHECK_COND(!specsec::from_wire(w.data(), w.size(), keep));
    w[0] = 1; w[3] = 7;   // verdict code out of range
    CHECK_COND(!specsec::from_wire(w.data(), w.size(), keep));
    // The old two-bytes-a-cell record is not one of this version.
    CHECK_COND(!specsec::from_wire(w.data(), 3 + 2 * specsec::kCells, keep));
}

// Layout B texts. A range line's footer names the check behind its word: "PPS ovs: 9.90V, 2 fail" in the 27 footer cells; a range's
// spec row on its Steps page has the worst value as its tail and the limit and count as its note (31 cells), whatever the cell holds.
static void test_range_texts() {
    using C = sc::Check;
    specsec::Apdos a;
    const auto m = [](std::int32_t v, std::int32_t lo, std::int32_t hi) { sc::Meas x{v, 0, lo, hi, 5, 50}; return x; };
    a.add(C::PpsOvershoot, m(9900, 8000, 9655));
    a.add(C::PpsOvershoot, m(9800, 8000, 9655));
    a.add(C::PpsBand, m(120000, 0, 275000));
    const specsec::Apdo& p = *a.find(5);
    const specsec::RangeSpec rs = specsec::range_spec(p);
    CHECK_COND(rs.tone == specsec::RangeTone::Fail);
    StrBuf<32> f;
    spectext::range_footer(f, p, rs);
    CHECK_STR(std::string(f.view()).c_str(), "PPS ovs: 9.90V, 2 fail");
    StrBuf<16> t;
    StrBuf<48> n;
    const specsec::Cell& ov = p.cells[specsec::apdo_slot(C::PpsOvershoot)];
    spectext::slot_tail(static_cast<int>(C::PpsOvershoot), ov, t);
    spectext::slot_note(static_cast<int>(C::PpsOvershoot), ov, n);
    CHECK_STR(std::string(t.view()).c_str(), "9.90V");
    CHECK_STR(std::string(n.view()).c_str(), "8.00V-9.66V, 2 measured");   // the bounds as the cell keeps them (10 mV)
    // Unjudged slots: the skip reason or "not judged" in the note, no tail.
    t.clear(); n.clear();
    spectext::slot_tail(static_cast<int>(C::PpsStatus), specsec::make_cell(sc::Verdict::Skip, sc::Skip::NoData, 0), t);
    spectext::slot_note(static_cast<int>(C::PpsStatus), specsec::make_cell(sc::Verdict::Skip, sc::Skip::NoData, 0), n);
    CHECK_COND(t.view().empty());
    CHECK_STR(std::string(n.view()).c_str(), sc::skip_name(sc::Skip::NoData));
    n.clear();
    spectext::slot_note(static_cast<int>(C::PpsStatus), specsec::Cell{}, n);
    CHECK_STR(std::string(n.view()).c_str(), "not judged");
    // Worst case: every slot of both kinds, the widest values, limits and counts fit their cells.
    for (const bool avs : {false, true}) {
        for (std::size_t s = 0; s < specsec::kApdoSlots; ++s) {
            const C c = specsec::apdo_check(avs, s);
            if (c == C::Count) continue;
            for (const std::int16_t v : {std::int16_t(-32766), std::int16_t(32766), specsec::kUnseen}) {
                specsec::Apdo q;
                q.pos = 15; q.avs = avs;
                specsec::Cell& cell = q.cells[s];
                cell = specsec::make_cell(sc::def(c).inferred ? sc::Verdict::Unverified : sc::Verdict::Fail, sc::Skip::None, 255, v);
                cell.lo = -32766; cell.hi = v; cell.n = 65535;
                const specsec::RangeSpec r2{sc::def(c).inferred ? specsec::RangeTone::Caution : specsec::RangeTone::Fail,
                                            specsec::slot_group(s), static_cast<std::uint8_t>(s)};
                f.clear(); t.clear(); n.clear();
                spectext::range_footer(f, q, r2);
                spectext::slot_tail(static_cast<int>(c), cell, t);
                spectext::slot_note(static_cast<int>(c), cell, n);
                CHECK_COND(!f.view().empty() && text_cells(f.view()) <= 27);
                CHECK_COND(text_cells(t.view()) + 1 + static_cast<int>(std::strlen(spectext::label(c))) <= 23);   // label at x28, tail to x214
                CHECK_COND(!n.view().empty() && text_cells(n.view()) <= static_cast<int>(kit::kNoteMaxPx / kLabelAdv));
            }
        }
    }
}

// The caps power rules read in words: the finding with its wanted value, the PDO in At, the PDP in Limit.
static void test_caps_rule_words() {
    auto word = [](sc::Check c, std::int32_t v, std::uint8_t b) {
        StrBuf<24> s;
        spectext::put_word(s, static_cast<int>(c), v, b);
        return std::string(s.view());
    };
    CHECK_COND(word(sc::Check::PdpAvs, 8, 100) == "15-20V want 5A");
    CHECK_COND(word(sc::Check::PdpAvs, 8 | 4, 65) == "9-15V want 3.25A");   // the lowest bit names the cell
    CHECK_COND(word(sc::Check::PdpFixed, 2, 44) == "needs 2.2A");
    CHECK_COND(word(sc::Check::PdpFixed, 4, 12) == "12V not allowed");
    CHECK_COND(word(sc::Check::PdpFixed, 8, 12) == "12V out of spec");
    CHECK_COND(word(sc::Check::PdpPps, 32, 9) == "9V out of spec");
    CHECK_COND(word(sc::Check::PdpFixed, 1, 20) == "no 20V fixed");
    CHECK_COND(word(sc::Check::PdpPps, 1, 9) == "9V Prog barred");
    CHECK_COND(word(sc::Check::PdpEpr, 8, 140) == "AVS PDP want 140W");
    CHECK_COND(word(sc::Check::PdpEpr, 2, 100) == "20V fixed want 5A");
    CHECK_COND(word(sc::Check::PdpPps, 0, 0) == "fits PDP");
    CHECK_COND(word(sc::Check::PdoOrder, sc::kOrdVolt, 0) == "voltage order");
    CHECK_COND(word(sc::Check::PdpPps, 4, 0) == "no SPR AVS");
    CHECK_COND(word(sc::Check::PdpPps, 8, 0) == "no AVS yet");
    CHECK_COND(word(sc::Check::PdpFixed, 16, 0) == "no SCE");
    CHECK_COND(word(sc::Check::PdpEpr, 16 | 8, 140) == "AVS PDP want 140W");   // the finding stays named; the note says why it is one
    // A note names the revision its finding fails from (the word's own), the soft bits alone their finding.
    const auto note = [](sc::Check c, std::int32_t bits, std::uint8_t b) {
        StrBuf<32> s;
        spectext::put_note(s, static_cast<int>(c), bits, b);
        return std::string(s.view());
    };
    CHECK_COND(note(sc::Check::PdpPps, 4, 0) == "note, R3.3 rule");
    CHECK_COND(note(sc::Check::PdpPps, 2 | 4, 60) == "note, R3.2 rule");
    CHECK_COND(note(sc::Check::PdpPps, 8, 0) == "no AVS yet");
    CHECK_COND(note(sc::Check::PdpPps, 1 | sc::kCapsNoSce, 9) == "no SCE");
    CHECK_COND(note(sc::Check::PdpAvs, sc::kCapsNoSce, 0) == "no SCE");
    CHECK_COND(note(sc::Check::PdpFixed, 8, 12) == "12V out of spec (R3.2)");   // out of spec offers: notes at every revision
    CHECK_COND(note(sc::Check::PdpPps, 32, 9) == "9V out of spec (R3.2)");
    CHECK_COND(note(sc::Check::PdpPps, 1 | 32, 9) == "note, R3.2 rule");
    CHECK_COND(note(sc::Check::PdpAvs, 8, 100) == "note, R3.2 rule");
    CHECK_COND(note(sc::Check::PdoOrder, sc::kOrdAvsPps, 0x31) == "note, R3.2 rule");
    // A judged finding on a reported R3.2 fails; below it the same value is a note.
    for (const bool r32 : {true, false}) {
        sc::Agg a;
        a.add(sc::Kind::Max, {8, 0, 100 | 0x100, r32 ? 0 : sc::kCapsNote, 7, 100});
        std::array<sc::Agg, sc::kChecks> agg{};
        agg[static_cast<std::size_t>(sc::Check::PdpAvs)] = a;
        const specsec::Result r = specsec::from_aggs(agg, specsec::End::Done, 0, false);
        const specsec::Cell& c = r.cells[specsec::kCells - 3];
        CHECK_EQ(int(specsec::kOrder[specsec::kCells - 3]), int(sc::Check::PdpAvs));
        StrBuf<20> t, v, lim, at;
        std::string_view shown;
        std::uint16_t col = 0;
        const kit::Verdict kv = spectext::cell_view(static_cast<int>(sc::Check::PdpAvs), c, t, shown);
        CHECK_COND(shown == "15-20V want 5A");
        CHECK_EQ(int(kv), int(r32 ? kit::Verdict::Fail : kit::Verdict::None));
        spectext::detail_value(0, static_cast<int>(sc::Check::PdpAvs), c, v, col);
        CHECK_COND(v.view() == (r32 ? "Fail, R3.2 rule" : "Note"));   // a failing caps rule names the revision it comes from
        spectext::detail_value(2, static_cast<int>(sc::Check::PdpAvs), c, lim, col);
        CHECK_COND(lim.view() == "PDP 100W, ext");
        spectext::detail_value(5, static_cast<int>(sc::Check::PdpAvs), c, at, col);
        CHECK_COND(at.view() == "PDO 7");
    }
    {   // SCE never answered: the limit says so (lo 0x200 survives the cell's 16-bit limit)
        sc::Agg a;
        a.add(sc::Kind::Max, {8 | sc::kCapsNoSce, 0, 60 | 0x200, sc::kCapsNote, 7, 100});
        std::array<sc::Agg, sc::kChecks> agg{};
        agg[static_cast<std::size_t>(sc::Check::PdpAvs)] = a;
        const specsec::Result r = specsec::from_aggs(agg, specsec::End::Done, 0, false);
        const specsec::Cell& c = r.cells[specsec::kCells - 3];
        StrBuf<24> lim;
        std::uint16_t col = 0;
        spectext::detail_value(2, static_cast<int>(sc::Check::PdpAvs), c, lim, col);
        CHECK_COND(lim.view() == "PDP 60W, no SCE");
        // it survives both wire forms (the journal's records) and the finding reads the same
        std::array<std::uint8_t, specsec::kWireBytes> w{};
        std::array<std::uint8_t, specsec::kDetailBytes> dw{};
        std::array<std::uint8_t, specsec::kDetailTailBytes> tw{};
        specsec::to_wire(r, w); specsec::to_detail_wire(r, dw); specsec::to_detail_tail_wire(r, tw);
        specsec::Result back;
        CHECK_COND(specsec::from_wire(w.data(), w.size(), back));
        CHECK_COND(specsec::from_detail_wire(dw.data(), dw.size(), back));
        CHECK_COND(specsec::from_detail_tail_wire(tw.data(), tw.size(), back));
        CHECK_COND(back.same(r));
        StrBuf<24> lim2, cnt, shown_v;
        spectext::detail_value(2, static_cast<int>(sc::Check::PdpAvs), back.cells[specsec::kCells - 3], lim2, col);
        CHECK_COND(lim2.view() == "PDP 60W, no SCE");
        spectext::detail_value(3, static_cast<int>(sc::Check::PdpAvs), back.cells[specsec::kCells - 3], cnt, col);
        CHECK_COND(cnt.view() == "1");   // the flag is no extra note
        std::string_view shown2;
        StrBuf<20> t2;
        spectext::cell_view(static_cast<int>(sc::Check::PdpAvs), back.cells[specsec::kCells - 3], t2, shown2);
        CHECK_COND(shown2 == "15-20V want 5A");
    }
    {   // a soft finding beside the flag: the flag is not "1 note" either
        sc::Agg a;
        a.add(sc::Kind::Max, {8 | sc::kCapsNoSce, 0, 60 | 0x200, sc::kCapsNote, 0, 0});
        std::array<sc::Agg, sc::kChecks> agg{};
        agg[static_cast<std::size_t>(sc::Check::PdpPps)] = a;
        const specsec::Result r = specsec::from_aggs(agg, specsec::End::Done, 0, false);
        StrBuf<24> cnt;
        std::uint16_t col = 0;
        spectext::detail_value(3, static_cast<int>(sc::Check::PdpPps), r.cells[specsec::kCells - 2], cnt, col);
        CHECK_COND(cnt.view() == "1");
    }
}

// UI consistency audit: a judged PDP fail wears the VerdictCell fail look on the grid (solid kError, black ink), like a timing fail;
// the white no-fill rows are notes (a finding below the revision it fails from, an inferred limit), never judged fails.
static void test_pdp_fail_look_on_the_grid() {
    const int pdp = static_cast<int>(sc::Check::PdpAvs);
    std::size_t row = 0;
    for (std::size_t i = 0; i < specsec::kToolOrder.size(); ++i) if (static_cast<int>(specsec::kToolOrder[i]) == pdp) row = i;
    for (const sc::Verdict v : {sc::Verdict::Fail, sc::Verdict::Unverified}) {
        StrBuf<24> t;
        kit::ResultRowSpec spec;
        spectext::tool_row(static_cast<int>(row), specsec::make_cell(v, sc::Skip::None, v == sc::Verdict::Fail ? 1 : 0, 100), false, t, spec);
        const kit::Verdict kv = spec.cells[0].verdict;
        const kit::VerdictStyle st = kit::verdict_style(kv);
        if (v == sc::Verdict::Fail) {
            CHECK_EQ(int(kv), int(kit::Verdict::Fail));
            CHECK_COND(st.filled && st.fill == kError && st.ink == kErrInk);
        } else {
            CHECK_EQ(int(kv), int(kit::Verdict::Noted));
            CHECK_COND(!st.filled);
        }
    }
}

int main() {
    test_pdp_fail_look_on_the_grid();
    test_caps_rule_words();
    test_range_texts();
    test_from_aggs_and_wire();
    test_quantize();
    test_value_text();
    test_limit_text();
    test_limit_quantize();
    test_a_restored_cell_shows_what_the_live_one_does();
    test_where_text();
    test_cell_text();
    test_detail_rows();
    return test_report("test_spec_text");
}
