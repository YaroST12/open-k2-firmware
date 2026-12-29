// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec tool's result (include/k2/chargertest/spec_tool.hpp): the order covers every check once, the groups follow it, the cells
// come from the engine's aggregates and the wire form round-trips.
#include <cstdio>
#include <cstring>
#include <vector>

#include "k2/chargertest/spec_tool.hpp"
#include "test_util.h"

using namespace k2;
using specsec::Cell;   // the suite TU has more than one Cell
namespace sc = k2::pdspec;
using C = sc::Check;

namespace {

void order_covers_every_check_once() {
    std::array<int, sc::kChecks> seen{};
    for (C c : specsec::kToolOrder) ++seen[static_cast<std::size_t>(c)];
    for (int n : seen) CHECK_EQ(n, 1);
    // The Deep section's checks stay a subset (its wire is untouched).
    for (C c : specsec::kOrder) CHECK_COND(specsec::tool_index(c) < specsec::kToolCells);
    CHECK_EQ(int(specsec::kToolCells), int(sc::kChecks));
    CHECK_EQ(int(specsec::kToolCellsV5), 51);
    CHECK_EQ(int(specsec::kToolCellsV4), 48);
    CHECK_EQ(int(specsec::kToolCellsV1), 41);
}

void groups_follow_the_order() {
    CHECK_EQ(int(specsec::tool_group(0)), int(specsec::ToolGroup::Caps));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::PdpEpr))), int(specsec::ToolGroup::Caps));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::AcceptTime))), int(specsec::ToolGroup::Fixed));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::Accuracy))), int(specsec::ToolGroup::Fixed));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::PpsTrack))), int(specsec::ToolGroup::Pps));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::AvsMonotonic))), int(specsec::ToolGroup::Avs));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::PpsKeepAlive))), int(specsec::ToolGroup::Timeout));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::SourceReset))), int(specsec::ToolGroup::Reset));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::ReattachCaps))), int(specsec::ToolGroup::Reset));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::EAvsMonotonic))), int(specsec::ToolGroup::EprAvs));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::EAvsTrack))), int(specsec::ToolGroup::EprAvs));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::PpsStable))), int(specsec::ToolGroup::Stable));
    CHECK_EQ(int(specsec::tool_group(specsec::tool_index(C::EAvsStable))), int(specsec::ToolGroup::Stable));
    CHECK_EQ(int(specsec::tool_group(specsec::kToolCells)), int(specsec::ToolGroup::Count));
    CHECK_EQ(int(specsec::tool_group_first(specsec::ToolGroup::Pps)), 14);
}

// A cell agrees with the one the Deep section builds from the same aggregate.
void cells_come_from_the_aggregates() {
    std::array<sc::Agg, sc::kChecks> agg{};
    agg[static_cast<std::size_t>(C::AcceptTime)].add(sc::Kind::Max, {20000, 0, 0, 25000, 1, 2});
    agg[static_cast<std::size_t>(C::HrSafe0V)].add(sc::Kind::Max, {900000, 0, 0, 650000, 0, 0});
    agg[static_cast<std::size_t>(C::PpsKeepAlive)].skip = sc::Skip::NoPps;
    specsec::ToolResult r;
    specsec::fill_from_aggs(r, agg, specsec::End::Done, 0, true);
    CHECK_COND(r.shown());
    CHECK_COND(r.unconfirmed);
    const std::size_t a = specsec::tool_index(C::AcceptTime);
    CHECK_COND(r.cells[a] == specsec::cell_of(C::AcceptTime, agg[static_cast<std::size_t>(C::AcceptTime)]));
    CHECK_EQ(int(r.cells[a].verdict()), int(sc::Verdict::Pass));
    CHECK_EQ(int(r.cells[specsec::tool_index(C::HrSafe0V)].verdict()), int(sc::Verdict::Fail));
    CHECK_EQ(int(r.cells[specsec::tool_index(C::PpsKeepAlive)].verdict()), int(sc::Verdict::Skip));
    const auto t = r.tally();
    CHECK_EQ(int(t.pass), 1);
    CHECK_EQ(int(t.fail), 1);
    CHECK_COND(t.skip >= 1);
}

void wire_round_trips() {
    std::array<sc::Agg, sc::kChecks> agg{};
    agg[static_cast<std::size_t>(C::RiseTime)].add(sc::Kind::Max, {180000, 0, 0, 275000, 3, 4});
    agg[static_cast<std::size_t>(C::Overshoot)].add(sc::Kind::Range, {21000, 0, -sc::kOpenLimit, 20500, 3, 4});
    agg[static_cast<std::size_t>(C::PpsStatus)].add(sc::Kind::Max, {sc::kNever, 0, 0, 0, 5, 0});
    agg[static_cast<std::size_t>(C::PpsStable)].add(sc::Kind::Max, {101, 0, 0, 50, 0x85, 80});   // a cell behind the trailer
    agg[static_cast<std::size_t>(C::EAvsStable)].add(sc::Kind::Max, {12, 0, 0, 250, 0x09, 210});
    specsec::ToolResult r, back;
    specsec::fill_from_aggs(r, agg, specsec::End::Cancelled, 9, false);
    specsec::ToolWire w{};
    const std::size_t wn = specsec::to_wire(r, w);
    CHECK_EQ(wn, specsec::kToolWireV5);   // no cell failed more than 255 times: no long counts
    CHECK_EQ(int(specsec::wire_version(w.data(), wn)), 5);
    CHECK_EQ(specsec::wire_cells(w.data(), wn), specsec::kToolCellsV5);
    CHECK_COND(specsec::from_wire(w.data(), wn, back));
    for (std::size_t i = specsec::kToolCellsV5; i < specsec::kToolCells; ++i) back.cells[i] = r.cells[i];   // not on this wire
    CHECK_COND(back.same(r));
    CHECK_EQ(int(back.cells[specsec::tool_index(C::PpsStable)].verdict()), int(sc::Verdict::Fail));
    CHECK_EQ(int(back.cells[specsec::tool_index(C::PpsStable)].value), 10);   // 10 mV units in a cell
    CHECK_EQ(int(back.cells[specsec::tool_index(C::EAvsStable)].b), 210);
    CHECK_EQ(int(back.why), 9);
    // The wire straight from the aggregates is the same bytes.
    specsec::ToolWire w2{};
    CHECK_EQ(specsec::wire_from_aggs(w2, agg, specsec::End::Cancelled, 9, false), wn);
    CHECK_COND(w2 == w);
    CHECK_COND(specsec::wire_valid(w.data(), wn));
    // Damage: a short record, an unknown end, an unknown verdict, an unknown flag.
    specsec::ToolResult keep = back;
    CHECK_COND(!specsec::from_wire(w.data(), wn - 1, keep));
    auto bad = w; bad[0] = 99;
    CHECK_COND(!specsec::from_wire(bad.data(), wn, keep));
    bad = w; bad[2] = 2;
    CHECK_COND(!specsec::from_wire(bad.data(), wn, keep));
    bad = w; bad[3] = 7;
    CHECK_COND(!specsec::from_wire(bad.data(), wn, keep));
    CHECK_COND(keep.same(back));
}

// A count past 255 survives the wire (the long count rides in the tail); a record of the old forms still reads, its counts saturated.
void long_fail_counts_survive_the_wire() {
    std::array<sc::Agg, sc::kChecks> agg{};
    const auto at = [&](C c) -> sc::Agg& { return agg[static_cast<std::size_t>(c)]; };
    for (unsigned i = 0; i < 624; ++i) at(C::AcceptTime).add(sc::Kind::Max, {900000, 0, 0, 25000, 1, 2});   // 624 fails
    for (unsigned i = 0; i < 255; ++i) at(C::RiseTime).add(sc::Kind::Max, {900000, 0, 0, 25000, 1, 2});     // exactly the byte's top
    for (unsigned i = 0; i < 256; ++i) at(C::FallTime).add(sc::Kind::Max, {900000, 0, 0, 25000, 1, 2});     // the first long one
    at(C::Accuracy).add(sc::Kind::Max, {1000, 0, 0, 25000, 1, 2});
    specsec::ToolMeta m{};
    m.families = pdspec::kFamAll;
    specsec::ToolWire w{};
    const std::size_t n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false, m);
    CHECK_EQ(n, specsec::kToolWireV5 + 4);   // two long counts: 624 and 256
    CHECK_COND(specsec::wire_valid(w.data(), n));
    CHECK_EQ(specsec::get_fails(w.data(), n, specsec::tool_index(C::AcceptTime)), 624u);
    CHECK_EQ(specsec::get_fails(w.data(), n, specsec::tool_index(C::RiseTime)), 255u);
    CHECK_EQ(specsec::get_fails(w.data(), n, specsec::tool_index(C::FallTime)), 256u);
    CHECK_EQ(specsec::get_fails(w.data(), n, specsec::tool_index(C::Accuracy)), 0u);
    CHECK_EQ(int(specsec::get_cell(w.data(), n, specsec::tool_index(C::AcceptTime)).fails), 255);   // a Cell saturates
    specsec::ToolResult back, again;
    CHECK_COND(specsec::from_wire(w.data(), n, back));
    CHECK_EQ(int(back.meta.ver), 3);
    CHECK_EQ(int(back.cells[specsec::tool_index(C::AcceptTime)].fails), 255);   // a ToolResult's cells saturate: the wire holds the count
    specsec::ToolWire w2{};
    CHECK_EQ(specsec::to_wire(back, w2), specsec::kToolWireV5);
    CHECK_COND(specsec::from_wire(w2.data(), specsec::kToolWireV5, again) && again.same(back));
    // The sequence number is the store's to set, in place.
    CHECK_EQ(int(specsec::get_seq(w.data(), n)), 0);
    specsec::put_seq(w.data(), n, 513);
    CHECK_EQ(int(specsec::get_seq(w.data(), n)), 513);
    CHECK_COND(specsec::from_wire(w.data(), n, back) && back.meta.seq == 513);
    // A damaged tail: a count that names no cell, a zero high byte, a length that does not match the count.
    auto bad = w;
    bad[specsec::ext_at(5)] = std::uint8_t(specsec::kToolCells);
    CHECK_COND(!specsec::wire_valid(bad.data(), n));
    bad = w; bad[specsec::ext_at(5) + 1] = 0;
    CHECK_COND(!specsec::wire_valid(bad.data(), n));
    CHECK_COND(!specsec::wire_valid(w.data(), n - 2));
    CHECK_COND(!specsec::wire_valid(w.data(), n + 1));
    // The old version 2 record (587 bytes: trailer version 2, nothing after it) reads on with the saturated byte.
    specsec::ToolWire v2 = w;
    v2[specsec::kToolWireV2 - specsec::kToolTrailer] = 2;
    CHECK_COND(specsec::wire_valid(v2.data(), specsec::kToolWireV2));
    specsec::ToolResult old;
    CHECK_COND(specsec::from_wire(v2.data(), specsec::kToolWireV2, old));
    CHECK_EQ(int(old.meta.ver), 2);
    CHECK_EQ(specsec::get_fails(v2.data(), specsec::kToolWireV2, specsec::tool_index(C::AcceptTime)), 112u);   // the byte only: an older record never had more
}

// More long counts than the tail holds: the rest saturate at 255 and the record stays valid.
void long_counts_past_the_room_saturate() {
    std::array<sc::Agg, sc::kChecks> agg{};
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        sc::Agg& a = agg[static_cast<std::size_t>(specsec::kToolOrder[i])];
        a.add(sc::Kind::Max, {900000, 0, 0, 25000, 1, 2});
        a.fails = 1000;
    }
    specsec::ToolWire w{};
    const std::size_t n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    CHECK_EQ(n, specsec::kToolWireBytes - specsec::kToolProv);   // the longest v5 record (v6 adds the provenance)
    CHECK_COND(specsec::wire_valid(w.data(), n));
    std::size_t big = 0, sat = 0;
    for (std::size_t i = 0; i < specsec::kToolCellsV5; ++i) {
        const unsigned f = specsec::get_fails(w.data(), n, i);
        big += f == 1000; sat += f == 255;
    }
    CHECK_EQ(big, specsec::kToolExtMax);
    CHECK_EQ(sat, specsec::kToolCellsV5 - specsec::kToolExtMax);
}

// The 1.4 records as the 1.4.2 code (ee84fee9) wrote them: tests/fixtures/pdspec/tool_v3_gold.hex (48 cells, one long count, sequence 7)
// and tool_v4_gold.hex (the same with a provenance record of 0xA0, 0xA1, ...), made from old_aggs() below. They still read, cell for cell,
// with the stable cells pending; and the provenance moves to a version 6 record when one is written again.
std::array<sc::Agg, sc::kChecks> old_aggs() {
    std::array<sc::Agg, sc::kChecks> a{};
    for (std::size_t k = 0; k < sc::kChecksV48; ++k) {
        const sc::Kind kind = sc::kDefs[k].kind;
        if (k % 7 == 3) { a[k].skip = sc::Skip(1 + k % 13); continue; }
        for (int i = 0; i < int(1 + k % 4); ++i)
            a[k].add(kind, {int(100 + 37 * k + 11 * i), 0, int(k % 5 == 0 ? 50 : 0), int(400 + 9 * k), std::uint8_t(k), std::uint8_t(i + 1)});
        if (k == 5) for (int i = 0; i < 300; ++i) a[k].add(kind, {900000, 0, 0, 1000, 5, 9});
    }
    return a;
}
std::vector<std::uint8_t> hex_file(const char* path) {
    std::vector<std::uint8_t> b;
    std::FILE* f = std::fopen(path, "r");
    CHECK_COND(f != nullptr);
    if (!f) return b;
    unsigned v = 0;
    while (std::fscanf(f, "%2x", &v) == 1) b.push_back(std::uint8_t(v));
    std::fclose(f);
    return b;
}
void old_records_still_read() {
    const auto agg = old_aggs();
    specsec::ToolResult want;
    specsec::fill_from_aggs(want, agg, specsec::End::Done, 0, false);
    for (const char* path : {"tests/fixtures/pdspec/tool_v3_gold.hex", "tests/fixtures/pdspec/tool_v4_gold.hex"}) {
        const std::vector<std::uint8_t> w = hex_file(path);
        const bool v4 = std::strstr(path, "v4") != nullptr;
        CHECK_EQ(w.size(), specsec::kToolWireV3 + 2 + (v4 ? specsec::kToolProv : 0));
        CHECK_EQ(int(specsec::wire_version(w.data(), w.size())), v4 ? 4 : 3);
        CHECK_EQ(specsec::wire_cells(w.data(), w.size()), specsec::kToolCellsV4);
        specsec::ToolResult r;
        CHECK_COND(specsec::from_wire(w.data(), w.size(), r));
        // (the caps cells as stored: from_wire judges them again at the claim, rejudge)
        for (std::size_t i = 0; i < specsec::kToolCellsV4; ++i) {
            specsec::Cell want_i = want.cells[i];
            // A record written before the marginal reading (2026-12-19) keeps the Fail it stored: readers never re-judge a stored code.
            const C c = specsec::kToolOrder[i];
            if (sc::marginal(c, agg[std::size_t(c)])) want_i.code = std::uint8_t((want_i.code & ~7u) | unsigned(sc::Verdict::Fail));
            CHECK_COND((i < specsec::kToolCaps ? specsec::get_cell(w.data(), i) : r.cells[i]) == want_i);
        }
        for (std::size_t i = specsec::kToolCellsV4; i < specsec::kToolCells; ++i) CHECK_COND(r.cells[i].verdict() == sc::Verdict::Pending);
        CHECK_EQ(specsec::get_fails(w.data(), w.size(), specsec::tool_index(C(5))), unsigned(agg[5].fails));   // the long count, from the old tail
        CHECK_COND(agg[5].fails > 255);
        CHECK_EQ(specsec::get_fails(w.data(), w.size(), specsec::tool_index(C::PpsStable)), 0u);
        CHECK_EQ(int(specsec::get_seq(w.data(), w.size())), 7);
        CHECK_EQ(int(r.meta.cable_id), 4);
        CHECK_EQ(int(r.meta.rev), 0x32);
        CHECK_EQ(specsec::wire_prov(w.data(), w.size()).size(), v4 ? specsec::kToolProv : 0u);
        if (v4) CHECK_EQ(int(specsec::wire_prov(w.data(), w.size())[29]), 0xA0 + 29);
    }
    // Written again (the store re-saves a section): version 5, then 6 with the provenance.
    std::array<std::uint8_t, specsec::kToolProv> prov{};
    specsec::ToolWire w{};
    const std::size_t n = specsec::put_prov(w, specsec::to_wire(want, w), prov);
    CHECK_EQ(int(specsec::wire_version(w.data(), n)), 6);
    CHECK_EQ(n, specsec::kToolWireV5 + specsec::kToolProv);   // a ToolResult's counts saturate at 255: no long count
    CHECK_EQ(specsec::wire_prov(w.data(), n).size(), specsec::kToolProv);
}

}  // namespace

// A stored run follows the rule tables (docs/features/PD_SPEC_RULES.md): its caps cells are judged again from their bits and the revision the
// PdoOrder cell heard. "needs #" (fixed current) was an R3.2 rule when the run was kept, a note on an R3.1 source; it is an R2.0 rule now.
void a_stored_caps_cell_is_judged_again() {
    using namespace k2::specsec;
    for (const std::uint8_t heard : {std::uint8_t{0x31}, std::uint8_t{0}}) {
        ToolResult r;
        r.end = End::Done;
        Cell& o = r.cells[tool_index(C::PdoOrder)];
        o = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, 0);
        o.n = 1; o.b = heard;
        Cell& f = r.cells[tool_index(C::PdpFixed)];
        f = make_cell(sc::Verdict::Unverified, sc::Skip::None, 0, 2);
        f.n = 1; f.lo = 0x100 | 65; f.hi = sc::kCapsNote;
        ToolWire w{};
        const std::size_t n = to_wire(r, w);
        ToolResult back;
        CHECK_COND(from_wire(w.data(), n, back));
        const Cell& g = back.cells[tool_index(C::PdpFixed)];
        CHECK_EQ(int(g.verdict()), int(heard ? sc::Verdict::Fail : sc::Verdict::Unverified));
        CHECK_EQ(int(g.fails), heard ? 1 : 0);
        CHECK_EQ(int(back.tally().fail), heard ? 1 : 0);
        CHECK_EQ(int(back.cells[tool_index(C::PdoOrder)].verdict()), int(sc::Verdict::Pass));
    }
}

// The header is the claim when no Revision answer came (docs/features/PD_SPEC_RULES.md "The claim"): the trailer's revision byte on a record
// from before the claim (its strict bits, claim_loose, stay notes), the order cell's lo on one since.
void a_stored_record_is_judged_at_the_header_claim() {
    using namespace k2::specsec;
    struct Case { std::int16_t lo; std::uint8_t meta; std::int16_t bits; sc::Verdict want; };
    for (const Case k : {Case{0, 0x30, 2, sc::Verdict::Fail}, Case{0, 0x30, 1, sc::Verdict::Unverified}, Case{0x30, 0x30, 1, sc::Verdict::Fail},
                         Case{0, 0x20, 2, sc::Verdict::Fail}, Case{0, 0, 2, sc::Verdict::Unverified}}) {
        ToolResult r;
        r.end = End::Done;
        r.meta.rev = k.meta;
        Cell& o = r.cells[tool_index(C::PdoOrder)];
        o = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, 0);
        o.n = 1; o.lo = k.lo;
        Cell& f = r.cells[tool_index(C::PdpFixed)];
        f = make_cell(sc::Verdict::Unverified, sc::Skip::None, 0, k.bits);
        f.n = 1; f.lo = 0x100 | 65; f.hi = sc::kCapsNote;
        ToolWire w{};
        const std::size_t n = to_wire(r, w);
        const sc::Claim c = claim_of(w.data(), n);
        CHECK_EQ(int(c.code), int(k.meta >= 0x30 ? 0x30 : k.meta));
        CHECK_COND(c.legacy == (k.meta && !k.lo));
        ToolResult back;
        CHECK_COND(from_wire(w.data(), n, back));
        CHECK_EQ(int(back.cells[tool_index(C::PdpFixed)].verdict()), int(k.want));
    }
}

// tests/fixtures/pdspec/claim_sums.tsv: claim_sum over a spread of claims and Caps cells; k2proto.js pdSpecClaimSum and pdspec_blob.py
// claim_sum read the same lines. K2_WRITE_CAPS_FIXTURE=1 rewrites it. Line: b, lo, meta; per Caps cell (kToolOrder) verdict, skip,
// value; then code, from (0 none, 1 header, 2 revision), legacy, disagree, missed, first cell, first bit, caps judged, caps skip.
void claim_sum_fixture() {
    using namespace k2::specsec;
    std::string path = __FILE__;
    path = path.substr(0, path.rfind('/')) + "/fixtures/pdspec/claim_sums.tsv";
    struct Cl { std::uint8_t b; std::int16_t lo; std::uint8_t meta; };
    const Cl claims[] = {{0x32, 0x30, 0x32}, {0x31, 0x20, 0x31}, {0x33, 0, 0x33}, {0, 0x30, 0x30}, {0, 0, 0x30}, {0, 0, 0x20}, {0, 0, 0}};
    struct Pat { std::int16_t order, fixed, pps, avs, epr; };   // -1 = skipped (NoSce on fixed, NoPps / NoAvs / NoEpr on the rest)
    const Pat pats[] = {{0, 0, -1, -1, -1}, {32, 0, -1, -1, 1}, {2, 1 | 2 | 4, 256 | 32, -1, -1}, {0, -1, -1, -1, -1}, {1, 8, 2, 1, 128},
                        {16, 64, 4, 2, 8 | 2}, {0, 128, 4 | 8, -1, 32}, {4 | 8, 32, 128, 32, 64}};
    std::string out;
    char line[200];
    for (const Cl& k : claims)
        for (const Pat& p : pats) {
            std::array<Cell, kToolCaps> cells{};
            const std::int16_t v[kToolCaps] = {p.order, p.fixed, p.avs, p.pps, p.epr};   // kToolOrder
            std::snprintf(line, sizeof line, "%u\t%d\t%u", unsigned(k.b), int(k.lo), unsigned(k.meta));
            out += line;
            for (std::size_t i = 0; i < kToolCaps; ++i) {
                const C k = kToolOrder[i];
                const sc::Skip sk = k == C::PdpFixed ? sc::Skip::NoSce : k == C::PdpPps ? sc::Skip::NoPps : k == C::PdpAvs ? sc::Skip::NoAvs : sc::Skip::NoEpr;
                if (v[i] < 0) cells[i] = make_cell(sc::Verdict::Skip, sk, 0, 0);
                else { cells[i] = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, v[i]); cells[i].n = 1; }
                std::snprintf(line, sizeof line, "\t%u\t%u\t%d", unsigned(cells[i].verdict()), unsigned(cells[i].skip()), int(cells[i].value));
                out += line;
            }
            const bool epr = cells[tool_index(C::PdpEpr)].measured();   // an EPR list read: R3.1 at least
            const ClaimSum s = claim_sum(sc::claim_of(k.b, k.lo, k.meta, epr), cells.data());
            std::snprintf(line, sizeof line, "\t%u\t%u\t%d\t%d\t%u\t%u\t%d\t%u\t%u\n", unsigned(s.claim.code), unsigned(s.claim.from), int(s.claim.legacy),
                          int(s.claim.disagree()), unsigned(s.missed), unsigned(s.first), int(s.first_bit), unsigned(s.caps_judged), unsigned(s.caps_skip));
            out += line;
        }
    if (std::getenv("K2_WRITE_CAPS_FIXTURE")) { FILE* f = std::fopen(path.c_str(), "wb"); CHECK_COND(f); if (f) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); } return; }
    FILE* f = std::fopen(path.c_str(), "rb");
    CHECK_COND(f);
    std::string have;
    if (f) { char buf[4096]; std::size_t n; while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) have.append(buf, n); std::fclose(f); }
    CHECK_COND(have == out);   // a rule moved: rewrite the fixture (K2_WRITE_CAPS_FIXTURE=1); the JS and Python twins follow
    // Spot checks: a header claim of R3.0 misses the R2.0 order rule; the EPR layout (R3.1) is a note there, a fail on an R3.2 answer.
    std::array<Cell, kToolCaps> c{};
    c[0] = make_cell(sc::Verdict::Pass, sc::Skip::None, 0, 32 | 2); c[0].n = 1;
    for (std::size_t i = 1; i < kToolCaps; ++i) c[i] = make_cell(sc::Verdict::Skip, sc::Skip::NoSce, 0, 0);
    ClaimSum s = claim_sum(sc::claim_of(0, 0x30, 0x30), c.data());
    CHECK_EQ(int(s.missed), 1); CHECK_EQ(int(s.first_bit), 2); CHECK_EQ(int(s.caps_skip), int(sc::Skip::NoSce)); CHECK_EQ(int(s.caps_judged), 0);
    s = claim_sum(sc::claim_of(0x32, 0x30, 0x32), c.data());
    CHECK_EQ(int(s.missed), 2); CHECK_COND(s.verdict() == sc::Verdict::Fail);
    CHECK_COND(claim_sum(sc::claim_of(0, 0, 0), c.data()).verdict() == sc::Verdict::Skip);
}

// A run since the claim with no Revision answer: the engine's order meas keeps the header's claim in lo, through the aggregate, the
// cell and the wire, so the record reads it back as a header claim (not legacy) whatever its revision byte says.
void a_header_only_run_keeps_its_claim() {
    using namespace k2::specsec;
    for (const std::uint8_t spec_rev : {std::uint8_t{1}, std::uint8_t{2}}) {
        std::array<sc::Agg, sc::kChecks> agg{};
        sc::Order o;
        o.bits = sc::kOrdEpr;
        const std::uint8_t header = sc::header_claim(spec_rev);
        agg[static_cast<std::size_t>(C::PdoOrder)].add(sc::def(C::PdoOrder).kind, sc::order_meas(o, k2::pd::Revision{}, header));
        ToolResult r;
        fill_from_aggs(r, agg, End::Done, 0, false);
        r.meta.rev = 0x32;   // the byte disagrees: the cell's lo wins
        ToolWire w{};
        const std::size_t n = to_wire(r, w);
        const sc::Claim c = claim_of(w.data(), n);
        CHECK_EQ(int(c.code), int(header));
        CHECK_COND(c.from == sc::ClaimFrom::Header);
        CHECK_COND(!c.legacy);
        ToolResult back;
        CHECK_COND(from_wire(w.data(), n, back));
        CHECK_EQ(int(back.cells[0].lo), int(header));
        CHECK_EQ(int(claim_sum(c, back.cells.data()).missed), 0);   // the EPR layout is R3.1's: a note at a header claim
        CHECK_EQ(int(claim_sum(sc::claim_of(0x32, header, 0x32), back.cells.data()).missed), 1);   // a fail on an R3.2 answer
    }
}

// The stored record says which families its run judged (pdspec::fam_full): a card's full run is kept over a partial one. Version 1
// kept no mask, a record of older firmware has a mask of six bits.
void the_stored_families_read_from_every_version() {
    specsec::ToolResult r{};
    specsec::ToolWire w{};
    r.meta.families = 0x3F;
    std::size_t n = specsec::to_wire(r, w);
    CHECK_EQ(int(specsec::wire_families(w.data(), n)), 0x3F);
    CHECK_EQ(int(specsec::wire_families(w.data(), specsec::kToolWireV1)), 0);
    CHECK_EQ(int(sc::fam_full(specsec::wire_families(w.data(), specsec::kToolWireV1))), 1);
    CHECK_EQ(int(specsec::wire_families(w.data(), 3)), int(sc::kFamNew));   // not a record: no family
    r.meta.families = sc::kFamNew | sc::kFamPps;
    n = specsec::to_wire(r, w);
    CHECK_EQ(int(specsec::wire_families(w.data(), n)), int(sc::kFamNew | sc::kFamPps));
    CHECK_EQ(int(sc::fam_full(specsec::wire_families(w.data(), n))), 0);
    std::array<std::uint8_t, 1200> v7{};
    specsec::rec::Head h;
    h.families = sc::kFamAll;
    const auto cell = [](const void*, std::size_t) { return specsec::Cell{}; };
    const auto fails = [](const void*, std::size_t) { return std::uint16_t(0); };
    const std::size_t m = specsec::rec::write(h, cell, fails, nullptr, nullptr, {}, v7);
    CHECK_COND(m != 0);
    CHECK_EQ(int(specsec::wire_families(v7.data(), m)), int(sc::kFamAll));
}

int main() {
    the_stored_families_read_from_every_version();
    a_header_only_run_keeps_its_claim();
    claim_sum_fixture();
    a_stored_record_is_judged_at_the_header_claim();
    a_stored_caps_cell_is_judged_again();
    order_covers_every_check_once();
    groups_follow_the_order();
    cells_come_from_the_aggregates();
    wire_round_trips();
    long_fail_counts_survive_the_wire();
    long_counts_past_the_room_saturate();
    old_records_still_read();
    return test_report("test_spec_tool");
}
