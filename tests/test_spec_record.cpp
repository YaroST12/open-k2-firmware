// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec record, version 7 (k2/chargertest/spec_record.hpp): every cell and matrix cell back as written, the common limits as an
// index, the bounds of a dense and a worst record, the refusals, the older readers' view, and the limit table the host decoders read.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "k2/chargertest/spec_record.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/qrshare_link.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::specsec;
using sc::Check;
using sc::Mx;

namespace {

struct Cells {
    std::array<Cell, sc::kChecks> c{};
    std::array<std::uint16_t, sc::kChecks> fails{};
};
Cell cell_at(const void* ctx, std::size_t id) { return static_cast<const Cells*>(ctx)->c[id]; }
std::uint16_t fails_at(const void* ctx, std::size_t id) { return static_cast<const Cells*>(ctx)->fails[id]; }

Cell judged(sc::Verdict v, std::int16_t value, std::int16_t lo, std::int16_t hi, std::uint16_t n, std::uint8_t a = 0, std::uint8_t b = 0) {
    Cell c = make_cell(v, sc::Skip::None, v == sc::Verdict::Fail ? 1 : 0, value);
    c.lo = lo; c.hi = hi; c.n = n; c.a = a; c.b = b;
    return c;
}

// A list of 4 fixed PDOs, a PPS APDO, an AVS APDO and an EPR AVS APDO at 8.
sc::Matrix list_matrix() {
    sc::Matrix m;
    for (std::size_t c = 0; c < 4; ++c) m.kinds |= std::uint32_t(sc::kColKindFix) << (2 * c);
    m.kinds |= std::uint32_t(sc::kColKindPps) << 8 | std::uint32_t(sc::kColKindAvs) << 10 | std::uint32_t(sc::kColKindAvs) << 14;
    return m;
}

std::vector<std::uint8_t> write_v(const rec::Head& h, const Cells& cs, const sc::Matrix* mx, std::span<const std::uint8_t> prov = {}) {
    std::vector<std::uint8_t> out(2048);
    out.resize(rec::write(h, cell_at, fails_at, &cs, mx, prov, out));
    return out;
}

}  // namespace

// An inferred-limit check (P70 pps_settle: Unverified, never a fail) never marks a matrix cell fail: the engine's add keeps it measured,
// and a fail bit an older firmware stored reads measured too (2026-12-11, a hardware share showed P70 fail on APDO 5).
void inferred_check_never_fails_a_cell() {
    static_assert(sc::kDefs[static_cast<std::size_t>(Check::PpsSettle)].inferred);
    sc::Matrix mx = list_matrix();
    mx.add(Check::PpsSettle, 5, true);
    CHECK_COND(mx.at(Check::PpsSettle, 4) == Mx::Pass);
    mx.add(Check::PpsAccuracy, 5, true);
    CHECK_COND(mx.at(Check::PpsAccuracy, 4) == Mx::Fail);   // a judged check still fails its cell
    sc::Matrix old = mx;                                   // what firmware before the rule wrote
    old.rows[sc::matrix_row(Check::PpsSettle)].fail = 1u << 4;
    Cells cs;
    cs.c[static_cast<std::size_t>(Check::PpsSettle)] = judged(sc::Verdict::Unverified, 9000, 0, 4000, 6, 0x05, 110);
    cs.c[static_cast<std::size_t>(Check::PpsAccuracy)] = judged(sc::Verdict::Fail, 9, -1, 1, 6, 0x05, 110);
    rec::Head h;
    h.end = End::Done; h.families = sc::kFamAll;
    for (const sc::Matrix* m : {&mx, &old}) {
        const auto w = write_v(h, cs, m);
        CHECK_COND(rec::matrix_at(w.data(), w.size(), static_cast<std::size_t>(Check::PpsSettle), 4) == Mx::Pass);
        CHECK_COND(rec::matrix_at(w.data(), w.size(), static_cast<std::size_t>(Check::PpsAccuracy), 4) == Mx::Fail);
    }
}

// Every present cell reads back as written (the true fail count too), a pending one stays out, the matrix cells come back by (id, col).
void round_trip() {
    Cells cs;
    sc::Matrix mx = list_matrix();
    const auto ix = [](Check c) { return static_cast<std::size_t>(c); };
    cs.c[ix(Check::AcceptTime)] = judged(sc::Verdict::Pass, 52, 0, 170, 14);                   // the common 17 ms
    cs.c[ix(Check::PsRdyTime)] = judged(sc::Verdict::Fail, 3400, 0, 3000, 12, 2, 3);           // a limit of its own
    cs.fails[ix(Check::PsRdyTime)] = 300;
    cs.c[ix(Check::PsRdyTime)].fails = 255;
    cs.c[ix(Check::Accuracy)] = judged(sc::Verdict::Pass, -12, -25, 25, 4);
    cs.c[ix(Check::PpsAccuracy)] = judged(sc::Verdict::Pass, 7, -1, 1, 1);
    cs.c[ix(Check::AvsAccuracy)] = make_cell(sc::Verdict::Skip, sc::Skip::Refused, 0);
    cs.c[ix(Check::EAvsBand)] = judged(sc::Verdict::Unverified, 300, 0, 500, 3, 0x18, 150);    // the common EPR AVS small step
    cs.c[ix(Check::HrRecover)] = judged(sc::Verdict::Pass, 700, 660, 1000, 1);                 // a run check, the common SPR window
    cs.c[ix(Check::EprKeepAlive)] = judged(sc::Verdict::Pass, 900, 750, 1000, 1);
    cs.c[ix(Check::PdoOrder)] = judged(sc::Verdict::Pass, 0, 0, 0, 1);
    for (std::size_t c = 0; c < 4; ++c) mx.add(Check::Accuracy, std::uint8_t(c + 1), c == 2);
    mx.add(Check::AcceptTime, 1, false); mx.add(Check::AcceptTime, 5, false); mx.add(Check::AcceptTime, 8, true);
    mx.add(Check::PsRdyTime, 2, true); mx.add(Check::PsRdyTime, 3, false);
    mx.add(Check::PpsAccuracy, 5, false);
    mx.add(Check::EAvsBand, 8, false);
    mx.skip_cols = 1u << 5;   // the AVS APDO refused
    rec::Head h;
    h.end = End::Done; h.why = 0; h.unconfirmed = true; h.families = sc::kFamAll; h.cable_id = 2; h.cable_ma50 = 100; h.cable_mv1000 = 50;
    h.rev = 0x32; h.notes = 1; h.seq = 0x1234;
    std::array<std::uint8_t, rec::kProv> prov{};
    for (std::size_t i = 0; i < prov.size(); ++i) prov[i] = std::uint8_t(0xA0 + i);
    for (const bool with_prov : {false, true}) {
        const auto w = write_v(h, cs, &mx, with_prov ? std::span<const std::uint8_t>(prov) : std::span<const std::uint8_t>{});
        CHECK_COND(!w.empty());
        rec::Index x;
        CHECK_COND(rec::parse(w.data(), w.size(), x));
        CHECK_EQ(int(x.head.end), int(End::Done));
        CHECK_COND(x.head.unconfirmed);
        CHECK_EQ(x.head.cable_ma50, 100);
        CHECK_EQ(x.head.rev, 0x32);
        CHECK_EQ(x.head.seq, 0x1234);
        CHECK_EQ(x.kinds, mx.kinds);
        CHECK_EQ(x.prov_at != 0, with_prov);
        CHECK_COND(x.matrix_at != 0);
        for (std::size_t id = 0; id < sc::kChecks; ++id) {
            std::uint16_t f = 0;
            const Cell got = rec::cell(w.data(), w.size(), id, &f);
            CHECK_COND(got == cs.c[id]);
            if (!(got == cs.c[id])) std::printf("  id %zu (%s)\n", id, sc::kDefs[id].label);
            CHECK_EQ(f, cs.c[id].measured() ? (cs.fails[id] ? cs.fails[id] : cs.c[id].fails) : 0);
            for (std::size_t col = 0; col < sc::kCols; ++col) {
                const Mx want = cs.c[id].measured() ? mx.at(Check(id), col) : Mx::Na;
                CHECK_COND(rec::matrix_at(w.data(), w.size(), id, col) == want);
            }
        }
        CHECK_COND(rec::matrix_at(w.data(), w.size(), ix(Check::Accuracy), 2) == Mx::Fail);
        CHECK_COND(rec::matrix_at(w.data(), w.size(), ix(Check::AcceptTime), 7) == Mx::Fail);
        CHECK_COND(rec::matrix_at(w.data(), w.size(), ix(Check::PpsAccuracy), 5) == Mx::Na);   // an AVS column
        CHECK_COND(rec::matrix_at(w.data(), w.size(), ix(Check::Accuracy), 4) == Mx::Na);
        // the card store's view: valid, version 7, the sequence in place, the provenance found
        CHECK_COND(wire_valid(w.data(), w.size()));
        CHECK_EQ(wire_version(w.data(), w.size()), 7u);
        CHECK_EQ(get_seq(w.data(), w.size()), 0x1234);
        auto v = w;
        put_seq(v.data(), v.size(), 9);
        CHECK_EQ(get_seq(v.data(), v.size()), 9);
        CHECK_EQ(wire_prov(w.data(), w.size()).size(), with_prov ? rec::kProv : 0u);
        if (with_prov) CHECK_EQ(wire_prov(w.data(), w.size())[0], 0xA0);
        ToolResult r;
        CHECK_COND(from_wire(w.data(), w.size(), r));
        CHECK_EQ(r.meta.seq, 0x1234);
        CHECK_COND(r.cells[tool_index(Check::PsRdyTime)].value == 3400);
        CHECK_EQ(get_fails(w.data(), w.size(), tool_index(Check::PsRdyTime)), 300u);
    }
    // without a matrix: the cells alone
    const auto w = write_v(h, cs, nullptr);
    rec::Index x;
    CHECK_COND(rec::parse(w.data(), w.size(), x));
    CHECK_EQ(x.matrix_at, 0u);
    CHECK_COND(rec::matrix_at(w.data(), w.size(), ix(Check::Accuracy), 0) == Mx::Na);
}

// A cell judged against a common limit carries its index, not the numbers: two bytes fewer or more each.
void common_limits_ride_as_an_index() {
    Cells a, b;
    a.c[0] = judged(sc::Verdict::Pass, 52, 0, 170, 1);   // AcceptTime, 17 ms
    b.c[0] = judged(sc::Verdict::Pass, 52, 0, 171, 1);
    const auto wa = write_v({}, a, nullptr), wb = write_v({}, b, nullptr);
    CHECK_EQ(wb.size(), wa.size() + 2);
    CHECK_EQ(wa[rec::kCellsAt + 2] >> 6, 1);
    CHECK_COND(rec::cell(wa.data(), wa.size(), 0) == a.c[0]);
    CHECK_COND(rec::cell(wb.data(), wb.size(), 0) == b.c[0]);
    // every entry in its check's unit: unique per check, and found again
    for (const rec::CommonLimit& l : rec::kCommonLimits) {
        Cells c;
        const auto id = static_cast<std::size_t>(l.check);
        c.c[id] = judged(sc::Verdict::Pass, 1, l.lo, l.hi, 1);
        const auto w = write_v({}, c, nullptr);
        CHECK_COND(rec::cell(w.data(), w.size(), id) == c.c[id]);
        CHECK_COND(w.size() == rec::kCellsAt + 5);   // code, fails, fields, value: the limit is in the fields byte
        for (const rec::CommonLimit& o : rec::kCommonLimits)
            if (&o != &l && o.check == l.check) CHECK_COND(o.lo != l.lo || o.hi != l.hi);
    }
}

// Not a version 7 record: short, cut in a cell, a byte left over, an out-of-range verdict, skip, flag or limit index.
void refusals() {
    Cells cs;
    cs.c[0] = judged(sc::Verdict::Pass, 52, 0, 300, 1);
    cs.c[3] = judged(sc::Verdict::Fail, 9, -1, 1, 2);
    sc::Matrix mx = list_matrix();
    mx.add(Check::AcceptTime, 1, false);
    const auto w = write_v({}, cs, &mx);
    {   // every cut is refused, inside a cell's fields too
        rec::Index x;
        for (std::size_t n = 0; n < w.size(); ++n) CHECK_COND(!rec::parse(w.data(), n, x));
    }
    rec::Index x;
    CHECK_COND(rec::parse(w.data(), w.size(), x));
    for (std::size_t n = 0; n < w.size(); ++n) CHECK_COND(!rec::parse(w.data(), n, x));
    auto more = w;
    more.push_back(0);
    CHECK_COND(!rec::parse(more.data(), more.size(), x));
    auto bad = w;
    bad[rec::kCellsAt] = 7;   // verdict 7
    CHECK_COND(!rec::parse(bad.data(), bad.size(), x));
    bad = w;
    bad[10] |= 4;   // an unknown flag
    CHECK_COND(!rec::parse(bad.data(), bad.size(), x));
    bad = w;
    bad[1] = 9;   // an end past kEndMax
    CHECK_COND(!rec::parse(bad.data(), bad.size(), x));
    CHECK_COND(!wire_valid(bad.data(), bad.size()));
    bad = w;
    bad[rec::kCellsAt + 2] |= 0xC0;   // the third common limit of AcceptTime: it has one
    CHECK_COND(!rec::parse(bad.data(), bad.size(), x));
    // the 1.4 readers' view of version 7: never mistaken for an older record (its first byte is no End)
    static_assert(rec::kVer > kEndMax);
}

// The sizes: a dense run (every check measured, two-byte values, a full list) fits a two-part link; the worst a writer could make.
void sizes() {
    Cells dense;
    sc::Matrix mx;
    for (std::size_t c = 0; c < 7; ++c) mx.kinds |= std::uint32_t(c < 6 ? sc::kColKindFix : sc::kColKindPps) << (2 * c);
    mx.kinds |= std::uint32_t(sc::kColKindFix) << 14 | std::uint32_t(sc::kColKindFix) << 16 | std::uint32_t(sc::kColKindAvs) << 18 |
                std::uint32_t(sc::kColKindAvs) << 20;
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        const Check c = Check(id);
        const unsigned k = rec::common_limit(c, 1) ? 1 : 0;
        const rec::CommonLimit* l = k ? rec::common_limit(c, 1) : nullptr;
        dense.c[id] = judged(sc::Verdict::Fail, 1000, l ? l->lo : -1000, l ? l->hi : 1000, 2000, 0x15, 90);   // n and fails 2 B each
        dense.fails[id] = 200;
        for (std::size_t col = 0; col < sc::kCols; ++col)
            if (mx.has(c, col)) mx.add(c, std::uint8_t(col + 1), false);
    }
    const auto d = write_v({}, dense, &mx);
    std::printf("  v7 dense: %zu B (head %zu, matrix %zu)\n", d.size(), rec::kCellsAt, d.size() - [&] { rec::Index x; rec::parse(d.data(), d.size(), x); return x.matrix_at; }());
    // One link code up to the analysis checks (P15..E65); since them (and the probes) a dense run takes two (the two-part link, ROADMAP brief 3).
    CHECK_COND(d.size() <= k2::qrshare::link::kMaxPartsRecord);
    CHECK_COND(d.size() <= kToolRecBytes);   // the card keeps it whole (report_card::kMaxSpecStore)

    Cells worst;
    sc::Matrix wm;
    for (std::size_t col = 0; col < sc::kCols; ++col) {   // each column the kind most rows take
        std::size_t best = 0, most = 0;
        for (std::uint8_t k = 1; k <= 3; ++k) {
            std::size_t rows = 0;
            for (const sc::CheckDef& def : sc::kDefs) rows += (def.cols & sc::col_bit(k, col)) != 0;
            if (rows > most) { most = rows; best = k; }
        }
        wm.kinds |= std::uint32_t(best) << (2 * col);
    }
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        worst.c[id] = judged(sc::Verdict::Fail, -32766, -32766, 32766, 65535, 255, 255);
        worst.fails[id] = 65535;
    }
    const auto x = write_v({}, worst, &wm, std::span<const std::uint8_t>(std::array<std::uint8_t, rec::kProv>{}));
    std::printf("  v7 worst: %zu B with provenance (store cap %zu)\n", x.size(), kToolRecBytes);
    CHECK_COND(!x.empty());
    // a record past the store's bound is not written there: the store falls back to version 6
    std::array<std::uint8_t, kToolRecBytes> small{};
    CHECK_EQ(rec::write({}, cell_at, fails_at, &worst, &wm, {}, small), x.size() - rec::kProv <= small.size() ? x.size() - rec::kProv : 0u);
}

// A real run (tests/fixtures/pdspec/psc3_fh22_140w.hex: a 140 W charger, 48 checks, 1.4.2) as a version 7 record without its matrix
// (the blob keeps none): the typical size, and how many of its limits the common table names.
void real_run_size() {
    std::vector<std::uint8_t> b;
    if (std::FILE* f = std::fopen("tests/fixtures/pdspec/psc3_fh22_140w.hex", "r")) {
        char hx[3] = {};
        while (std::fscanf(f, "%2s", hx) == 1) b.push_back(std::uint8_t(std::strtoul(hx, nullptr, 16)));
        std::fclose(f);
    }
    CHECK_EQ(b.size(), std::size_t(1626));
    if (b.size() < sc::kBlobHeader + sc::kChecksV48 * sc::kAggBytes) return;
    Cells cs;
    unsigned indexed = 0, own = 0;
    const auto i32 = [&](std::size_t at) { return std::int32_t(b[at] | b[at + 1] << 8 | b[at + 2] << 16 | std::uint32_t(b[at + 3]) << 24); };
    for (std::size_t k = 0; k < sc::kChecksV48; ++k) {
        const std::size_t o = sc::kBlobHeader + k * sc::kAggBytes;
        const sc::Unit u = sc::kDefs[k].unit;
        const std::uint16_t n = std::uint16_t(b[o + 4] | b[o + 5] << 8), fails = std::uint16_t(b[o + 6] | b[o + 7] << 8);
        Cell c = make_cell(sc::Verdict(b[o]), sc::Skip(b[o + 1]), fails, n ? quantize(u, i32(o + 8)) : std::int16_t{0});
        if (n) { c.lo = quantize_limit(u, i32(o + 12)); c.hi = quantize_limit(u, i32(o + 16)); c.n = n; c.a = b[o + 2]; c.b = b[o + 3]; }
        cs.c[k] = c;
        cs.fails[k] = fails;
        if (c.measured() && (c.lo || c.hi)) {
            bool common = false;
            for (unsigned j = 1; const rec::CommonLimit* l = rec::common_limit(sc::Check(k), j); ++j) common = common || (l->lo == c.lo && l->hi == c.hi);
            ++(common ? indexed : own);
        }
    }
    const auto w = write_v({}, cs, nullptr);
    std::printf("  v7 real run (FH22 140W, 48 checks, no matrix): %zu B, %u limits indexed, %u own\n", w.size(), indexed, own);
    for (std::size_t id = 0; id < sc::kChecks; ++id) CHECK_COND(rec::cell(w.data(), w.size(), id) == cs.c[id]);
    CHECK_COND(w.size() < 387);   // the same cells in the version 3 link record
}

// The common limits as the host decoders read them (tools/pdspec_limits.tsv): key, name, index, lo and hi in the cell's
// units (open = 32767). K2_WRITE_LIMITS=1 rewrites it.
// A newer writer's checks (ids 200 and 230, past this table and past 64): its 29 presence bytes, their cells before the matrix and their
// matrix rows at the end. This
// reader keeps every known cell and matrix cell and reads past the rest. tests/fixtures/pdspec/tool_v7_unknown.hex holds both
// records (this one, then the plain one) for the Python and JS readers (K2_WRITE_V7_UNKNOWN=1 rewrites it).
void unknown_ids() {
    static_assert(sc::kChecks <= 200, "id 200 is known now: pick higher ones");
    Cells cs;
    sc::Matrix mx = list_matrix();
    cs.c[std::size_t(Check::AcceptTime)] = judged(sc::Verdict::Pass, 52, 0, 170, 14);
    cs.c[std::size_t(Check::Accuracy)] = judged(sc::Verdict::Fail, -40, -25, 25, 4, 1, 2);
    cs.fails[std::size_t(Check::Accuracy)] = 1;
    cs.c[std::size_t(Check::HrRecover)] = judged(sc::Verdict::Pass, 700, 660, 1000, 1);
    for (std::size_t c = 0; c < 4; ++c) mx.add(Check::Accuracy, std::uint8_t(c + 1), c == 1);
    mx.add(Check::AcceptTime, 1, false); mx.add(Check::AcceptTime, 5, false);
    rec::Head h;
    h.end = End::Done; h.families = sc::kFamAll; h.rev = 0x32;
    const auto w = write_v(h, cs, &mx);
    rec::Index x;
    CHECK_COND(rec::parse(w.data(), w.size(), x) && x.matrix_at);
    // a writer with 232 ids: 29 presence bytes, ids 200 and 230 present (each a pass, 0 fails, value 2, limit 1), a matrix row each
    constexpr std::size_t kNid = 29;
    std::vector<std::uint8_t> u(w.begin(), w.begin() + std::ptrdiff_t(rec::kHead));
    u.push_back(std::uint8_t(kNid));
    std::vector<std::uint8_t> ids(kNid, 0);
    std::copy(w.begin() + std::ptrdiff_t(rec::kHead + 1), w.begin() + std::ptrdiff_t(rec::kHead + 1 + rec::kIdBytes), ids.begin());
    for (const std::size_t id : {200u, 230u}) ids[id / 8] |= std::uint8_t(1u << (id % 8));
    u.insert(u.end(), ids.begin(), ids.end());
    u.insert(u.end(), w.begin() + std::ptrdiff_t(rec::kHead + 1 + rec::kIdBytes), w.begin() + std::ptrdiff_t(x.matrix_at));   // kinds, cells
    for (int k = 0; k < 2; ++k)
        for (const std::uint8_t b : {std::uint8_t(0x01), std::uint8_t(0x00), std::uint8_t(0x41), std::uint8_t(0x04)}) u.push_back(b);
    u.insert(u.end(), w.begin() + std::ptrdiff_t(x.matrix_at), w.end());
    u.push_back(0x05); u.push_back(0x09);   // their matrix rows
    rec::Index y;
    CHECK_COND(rec::parse(u.data(), u.size(), y));
    CHECK_EQ(y.nid, kNid);
    CHECK_COND(y.has(200) && y.has(230) && !y.has(64) && !y.has(231));
    const Cell c230 = rec::cell(u.data(), u.size(), 230);   // the walk reaches an id past 64 (no limit: this table has no such check)
    CHECK_EQ(c230.code, 1); CHECK_EQ(c230.value, 2); CHECK_EQ(c230.hi, 0);
    std::vector<std::uint8_t> big = u;
    big[rec::kHead] = std::uint8_t(rec::kMaxIdBytes + 1);   // more presence bytes than any u8 id needs
    CHECK_COND(!rec::parse(big.data(), big.size(), y));
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        std::uint16_t fa = 0, fb = 0;
        const Cell a = rec::cell(w.data(), w.size(), id, &fa), b = rec::cell(u.data(), u.size(), id, &fb);
        CHECK_EQ(a.code, b.code); CHECK_EQ(a.value, b.value); CHECK_EQ(a.lo, b.lo); CHECK_EQ(a.hi, b.hi); CHECK_EQ(a.n, b.n); CHECK_EQ(fa, fb);
        for (std::size_t col = 0; col < sc::kCols; ++col)
            CHECK_EQ(int(rec::matrix_at(w.data(), w.size(), id, col)), int(rec::matrix_at(u.data(), u.size(), id, col)));
    }
    CHECK_EQ(int(rec::matrix_at(u.data(), u.size(), std::size_t(Check::Accuracy), 1)), int(sc::Mx::Fail));
    std::string out;
    for (const std::vector<std::uint8_t>* v : {static_cast<const std::vector<std::uint8_t>*>(&u), &w}) {
        for (const std::uint8_t b : *v) { char t[3]; std::snprintf(t, sizeof t, "%02x", b); out += t; }
        out += '\n';
    }
    const char* path = "tests/fixtures/pdspec/tool_v7_unknown.hex";
    if (std::getenv("K2_WRITE_V7_UNKNOWN")) {
        if (FILE* f = std::fopen(path, "wb")) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); }
        return;
    }
    std::string have;
    if (FILE* f = std::fopen(path, "rb")) {
        char buf[512];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) have.append(buf, n);
        std::fclose(f);
    }
    CHECK_COND(have == out);
}

void limit_table_fixture() {
    std::string out = "# key\tname\tk\tlo\thi (cell units; written by tests/test_spec_record.cpp)\n";
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        const Check c = Check(id);
        for (unsigned k = 1; const rec::CommonLimit* l = rec::common_limit(c, k); ++k) {
            char ref[4];
            sc::key_text(c, ref);
            char name[32], line[96];
            std::snprintf(line, sizeof line, "%s\t%s\t%u\t%d\t%d\n", ref, k2_strpack_unpack_c(sc::kDefs[id].key, name, sizeof name), k, l->lo, l->hi);
            out += line;
        }
    }
    const char* path = "tools/pdspec_limits.tsv";
    std::string have;
    if (FILE* f = std::fopen(path, "rb")) {
        char buf[512];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) have.append(buf, n);
        std::fclose(f);
    }
    // Append-only: every released (key, k) line is still in the table, unchanged. A moved figure keeps its old entry as literal numbers
    // and appends the new one; only then K2_WRITE_LIMITS=1 rewrites the fixture (the Python and JS decoders read it).
    std::size_t kept = 0, released = 0;
    for (std::size_t a = have.find('\n'); a != std::string::npos && a + 1 < have.size();) {
        const std::size_t b = have.find('\n', a + 1);
        const std::string line = have.substr(a + 1, b == std::string::npos ? std::string::npos : b - a);
        ++released;
        if (out.find(line) != std::string::npos) ++kept;
        else std::printf("  released limit changed: %s", line.c_str());
        a = b;
    }
    CHECK_EQ(kept, released);
    if (std::getenv("K2_WRITE_LIMITS")) {
        if (kept == released)
            if (FILE* f = std::fopen(path, "wb")) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); }
        return;
    }
    CHECK_COND(have == out);   // a new entry: rewrite the fixture (K2_WRITE_LIMITS=1)
}

// The probe lists (kFlagLists): after the cells, before the matrix, each field as pdspec::ProbeLists writes it (saturated where it says);
// the cells and the matrix read the same with or without them; a cut section or a short buffer refuses. The record and the expected
// decode go to tests/fixtures/pdspec/tool_v7_lists.hex for the host decoders, whose expected decode is tests/fixtures/pdspec_lists_decoded.json
// (K2_WRITE_V7_LISTS=1 rewrites the hex).
void probe_lists_section() {
    Cells cs;
    sc::Matrix mx = list_matrix();
    cs.c[std::size_t(Check::PpsToggle)] = judged(sc::Verdict::Fail, 10, 0, 3, 40, 0x05, 80);
    cs.c[std::size_t(Check::PpsBacklash)] = judged(sc::Verdict::Fail, 10, 0, 4, 30, 0x85, 79);
    cs.c[std::size_t(Check::AcceptTime)] = judged(sc::Verdict::Pass, 52, 0, 170, 14);
    mx.add(Check::PpsToggle, 5, true);
    mx.add(Check::PpsBacklash, 5, true);
    mx.add(Check::AcceptTime, 1, false);
    std::array<sc::Toggle, 3> t{};
    t[0] = {5, sc::kTgFine | sc::kTgRevisited, 3, 2, sc::TogglePhase::Toggling, 7980, 8020, 8000, 41, -23};
    t[1] = {5, sc::kTgRevisited, 1, 1, sc::TogglePhase::StuckHigh, 16040, 16040, 16040, 90, -20};
    t[2] = {6, sc::kTgAvs | sc::kTgZoomed, 20, 17, sc::TogglePhase::Quiet, 9000, 12000, 9500, 3000, -2000};   // past every field's range
    std::array<sc::UdSpan, 2> u{};
    u[0] = {5, 0, 3, 6500, 7900, 100};
    u[1] = {6, sc::kTgAvs, 1, 13900, 13900, -95};
    const sc::ProbeLists pl{t, 2, u, 1};
    CHECK_EQ(pl.size(), sc::kPlHead + 3 * sc::kPlToggle + 2 * sc::kPlSpan);
    rec::Head h;
    h.end = End::Done; h.families = sc::kFamAll;
    std::vector<std::uint8_t> w(2048);
    w.resize(rec::write(h, cell_at, fails_at, &cs, &mx, {}, w, &pl));
    const std::vector<std::uint8_t> plain = write_v(h, cs, &mx);
    CHECK_EQ(w.size(), plain.size() + pl.size());
    rec::Index x;
    CHECK_COND(rec::parse(w.data(), w.size(), x));
    CHECK_COND((x.flags & rec::kFlagLists) && x.lists_at != 0 && x.matrix_at == x.lists_at + pl.size());
    const std::uint8_t* b = w.data() + x.lists_at;
    CHECK_EQ(int(b[0]), int(pl.size() - 1));
    CHECK_EQ(int(b[1]), 3 | 2 << 4);
    CHECK_EQ(int(b[2]), 2); CHECK_EQ(int(b[3]), 1);
    for (std::size_t i = 0; i < pl.size(); ++i) CHECK_EQ(int(b[i]), int(pl.at(i)));
    // toggle 0: pos 5 | toggling << 4, flags, 7980, 8020, 8000, 40 mV (41 rounded), trend -20 (-23 toward zero), looks 3 | seen 2 << 4
    const std::uint8_t t0[11] = {0x15, sc::kTgFine | sc::kTgRevisited, 7980 & 0xFF, 7980 >> 8, 8020 & 0xFF, 8020 >> 8, 8000 & 0xFF, 8000 >> 8, 4,
                                 std::uint8_t(-2), 0x23};
    for (std::size_t i = 0; i < 11; ++i) CHECK_EQ(int(b[4 + i]), int(t0[i]));
    const std::uint8_t t2[11] = {0x46, sc::kTgAvs | sc::kTgZoomed, 9000 & 0xFF, 9000 >> 8, 12000 & 0xFF, 12000 >> 8, 9500 & 0xFF, 9500 >> 8, 255,
                                 std::uint8_t(-127), 0xFF};   // a 3 V window whole; size, trend and the counts saturated
    for (std::size_t i = 0; i < 11; ++i) CHECK_EQ(int(b[4 + 22 + i]), int(t2[i]));
    const std::uint8_t s1[7] = {0x16, 13900 & 0xFF, 13900 >> 8, 13900 & 0xFF, 13900 >> 8, std::uint8_t(-9), 1};
    for (std::size_t i = 0; i < 7; ++i) CHECK_EQ(int(b[4 + 33 + 7 + i]), int(s1[i]));
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        const Cell c1 = rec::cell(w.data(), w.size(), id), c2 = rec::cell(plain.data(), plain.size(), id);
        CHECK_COND(c1.code == c2.code && c1.value == c2.value && c1.n == c2.n);
        for (std::size_t col = 0; col < sc::kCols; ++col)
            CHECK_EQ(int(rec::matrix_at(w.data(), w.size(), id, col)), int(rec::matrix_at(plain.data(), plain.size(), id, col)));
    }
    // nothing to list: no section, no flag
    const sc::ProbeLists none{};
    std::vector<std::uint8_t> e(2048);
    e.resize(rec::write(h, cell_at, fails_at, &cs, &mx, {}, e, &none));
    CHECK_COND(e == plain);
    // a cut section: its len past the record, or counts past its len
    std::vector<std::uint8_t> cut = w;
    cut[x.lists_at] = 200;
    CHECK_COND(!rec::parse(cut.data(), cut.size(), x));
    cut = w;
    cut[x.lists_at + 1] = 0x2F;
    CHECK_COND(!rec::parse(cut.data(), cut.size(), x));
    // a buffer one byte short of the lists: 0, as for any record past its buffer
    std::vector<std::uint8_t> small(w.size() - 1);
    CHECK_EQ(rec::write(h, cell_at, fails_at, &cs, &mx, {}, small, &pl), std::size_t(0));
    std::string out;
    const auto hex = [&out](const std::uint8_t* p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) { char hx[3]; std::snprintf(hx, sizeof hx, "%02x", p[i]); out += hx; }
        out += '\n';
    };
    hex(w.data(), w.size());   // the record, then the lists alone (a blob's tail)
    hex(b, pl.size());
    const char* path = "tests/fixtures/pdspec/tool_v7_lists.hex";
    if (std::getenv("K2_WRITE_V7_LISTS")) {
        if (FILE* f = std::fopen(path, "wb")) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); }
        return;
    }
    std::string have;
    if (FILE* f = std::fopen(path, "rb")) {
        char buf[512];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) have.append(buf, n);
        std::fclose(f);
    }
    CHECK_COND(have == out);
}

// Deep + Spec: the sweep marks a Deep card reads from its section. The golden is a real engine run (default Zones fine pass, PPS at 5,
// EPR AVS at 9): both APDOs read pass from x45 / x15 / x35 / x40, a fixed column none; a failed range check fails the column, a skipped
// family reads skip, and a record without its matrix reads none (no data is never a pass).
void sweep_marks_of_a_section() {
    std::FILE* f = std::fopen("tests/fixtures/pdspec/tool_v7_gold.hex", "r");
    CHECK_COND(f != nullptr);
    std::vector<std::uint8_t> w;
    for (unsigned b = 0; f && std::fscanf(f, "%2x", &b) == 1;) w.push_back(std::uint8_t(b));
    if (f) std::fclose(f);
    CHECK_COND(w.size() > 100);
    CHECK_COND(rec::sweep_at(w.data(), w.size(), 4) == Mx::Pass);
    CHECK_COND(rec::sweep_at(w.data(), w.size(), 8) == Mx::Pass);
    CHECK_COND(rec::sweep_at(w.data(), w.size(), 0) == Mx::Na);
    CHECK_COND(rec::sweep_at(w.data(), w.size(), sc::kCols) == Mx::Na);
    Cells cs;   // the matrix reads a check the record holds a cell of
    cs.c[std::size_t(Check::PpsGain)] = judged(sc::Verdict::Pass, 1, -200, 200, 3);
    cs.c[std::size_t(Check::PpsRange)] = judged(sc::Verdict::Fail, 1500, 2090, 330, 1);
    cs.c[std::size_t(Check::AvsStep)] = judged(sc::Verdict::Pass, 100, 50, 150, 20);
    cs.c[std::size_t(Check::EAvsRange)] = make_cell(sc::Verdict::Skip, sc::Skip::Stopped, 0);
    sc::Matrix mx = list_matrix();   // PPS at 5, AVS at 6, EPR AVS at 8; a second PPS at 7
    mx.kinds |= std::uint32_t(sc::kColKindPps) << 12;
    mx.add(Check::PpsGain, 5, false); mx.add(Check::PpsRange, 5, true);
    mx.add(Check::AvsStep, 6, false);
    mx.skip_cols = 1u << 6;          // the second PPS APDO planned, never judged
    rec::Head h;
    h.end = End::Done; h.families = sc::kFamAll;
    const auto r = write_v(h, cs, &mx, {});
    CHECK_COND(!r.empty());
    CHECK_COND(rec::sweep_at(r.data(), r.size(), 4) == Mx::Fail);
    CHECK_COND(rec::sweep_at(r.data(), r.size(), 5) == Mx::Pass);
    CHECK_COND(rec::sweep_at(r.data(), r.size(), 6) == Mx::Skip);
    CHECK_COND(rec::sweep_at(r.data(), r.size(), 7) == Mx::Na);     // the EPR AVS APDO: no check of it in the record
    const auto bare = write_v(h, cs, nullptr, {});
    CHECK_COND(!bare.empty());
    CHECK_COND(rec::sweep_at(bare.data(), bare.size(), 4) == Mx::Na);
}

int main() {
    sweep_marks_of_a_section();
    inferred_check_never_fails_a_cell();
    round_trip();
    common_limits_ride_as_an_index();
    refusals();
    sizes();
    real_run_size();
    unknown_ids();
    limit_table_fixture();
    probe_lists_section();
    return test_report("test_spec_record");
}
