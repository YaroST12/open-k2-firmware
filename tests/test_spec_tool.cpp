// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec tool's result (include/k2/chargertest/spec_tool.hpp): the order covers every check once, the groups follow it, the cells
// come from the engine's aggregates and the wire form round-trips.
#include "k2/chargertest/spec_tool.hpp"
#include "test_util.h"

using namespace k2;
namespace sc = k2::pdspec;
using C = sc::Check;

namespace {

void order_covers_every_check_once() {
    std::array<int, sc::kChecks> seen{};
    for (C c : specsec::kToolOrder) ++seen[static_cast<std::size_t>(c)];
    for (int n : seen) CHECK_EQ(n, 1);
    // The Deep section's checks stay a subset (its wire is untouched).
    for (C c : specsec::kOrder) CHECK_COND(specsec::tool_index(c) < specsec::kToolCells);
    CHECK_EQ(int(specsec::kToolCells), 48);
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
    specsec::ToolResult r, back;
    specsec::fill_from_aggs(r, agg, specsec::End::Cancelled, 9, false);
    std::array<std::uint8_t, specsec::kToolWireBytes> w{};
    specsec::to_wire(r, w);
    CHECK_COND(specsec::from_wire(w.data(), w.size(), back));
    CHECK_COND(back.same(r));
    CHECK_EQ(int(back.why), 9);
    // The wire straight from the aggregates is the same bytes.
    std::array<std::uint8_t, specsec::kToolWireBytes> w2{};
    specsec::wire_from_aggs(w2, agg, specsec::End::Cancelled, 9, false);
    CHECK_COND(w2 == w);
    CHECK_COND(specsec::wire_valid(w.data(), w.size()));
    // Damage: a short record, an unknown end, an unknown verdict, an unknown flag.
    specsec::ToolResult keep = back;
    CHECK_COND(!specsec::from_wire(w.data(), w.size() - 1, keep));
    auto bad = w; bad[0] = 99;
    CHECK_COND(!specsec::from_wire(bad.data(), bad.size(), keep));
    bad = w; bad[2] = 2;
    CHECK_COND(!specsec::from_wire(bad.data(), bad.size(), keep));
    bad = w; bad[3] = 7;
    CHECK_COND(!specsec::from_wire(bad.data(), bad.size(), keep));
    CHECK_COND(keep.same(back));
}

}  // namespace

int main() {
    order_covers_every_check_once();
    groups_follow_the_order();
    cells_come_from_the_aggregates();
    wire_round_trips();
    return test_report("test_spec_tool");
}
