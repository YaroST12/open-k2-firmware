// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The toggle detector (k2/pdspec/toggle.hpp) over a real 20 mV down-map (tests/fixtures/pdspec/pps_map_down.txt) and over made-up runs:
// cuts, landings, short runs, a meter drift that must not trip it.
#include <cstdio>
#include <vector>

#include "k2/pdspec/toggle.hpp"
#include "test_util.h"

using namespace k2::pdspec;

namespace {

struct Row { int req, out, spread; };

std::vector<Row> load_map() {
    std::vector<Row> v;
    std::FILE* f = std::fopen("tests/fixtures/pdspec/pps_map_down.txt", "r");
    CHECK_COND(f != nullptr);
    if (!f) return v;
    char line[160];
    while (std::fgets(line, sizeof line, f)) {
        Row r{};
        if (line[0] != '#' && std::sscanf(line, "%d %d %d", &r.req, &r.out, &r.spread) == 3) v.push_back(r);
    }
    std::fclose(f);
    return v;
}

// Feeds rows as one run (the first is a landing), popping after every push and draining at the end.
std::vector<ToggleOut> run(const std::vector<Row>& rows, bool landing = true, int* judged = nullptr) {
    ToggleDetector d;
    std::vector<ToggleOut> hits;
    int n = 0;
    ToggleOut o;
    d.cut(landing);
    for (const Row& r : rows) {
        d.push({r.req, r.out, r.spread, 0});
        while (d.pop(o)) { ++n; if (o.hit) hits.push_back(o); }
    }
    d.cut(false);
    while (d.pop(o)) { ++n; if (o.hit) hits.push_back(o); }
    if (judged) *judged = n;
    return hits;
}

// The UGREEN 65W's APDO 6 down-map: 4 of 799 levels, nothing else (the prototype's finding, runs/2026-12-10-pps-map).
void real_map_four_hits() {
    const std::vector<Row> rows = load_map();
    CHECK_EQ(int(rows.size()), 800);
    int judged = 0;
    const auto hits = run(rows, true, &judged);
    CHECK_EQ(judged, 799);
    CHECK_EQ(int(hits.size()), 4);
    if (hits.size() != 4) return;
    CHECK_EQ(hits[0].req_mv, 16040);
    CHECK_COND(hits[0].dev_mv > 90 && hits[0].spread_mv < 10);   // held +100 mV, steady
    CHECK_EQ(hits[1].req_mv, 8020);
    CHECK_EQ(hits[2].req_mv, 8000);
    CHECK_EQ(hits[3].req_mv, 7980);
    for (int i = 1; i < 4; ++i) CHECK_COND(hits[std::size_t(i)].spread_mv > 30);   // toggling while read
    CHECK_COND(hits[0].size() > 90);
    // Without the landing left out the first level (+75 mV off its neighbours) is a fifth hit.
    CHECK_EQ(int(run(rows, false).size()), 5);
}

// A slow drift of the residual (the meter's gain: -40 mV at 5 V to -20 mV at 21 V) and +-12 mV scatter trip nothing.
void drift_and_scatter_are_quiet() {
    std::vector<Row> rows;
    for (int i = 0; i < 400; ++i) {
        const int req = 5000 + 20 * i;
        rows.push_back({req, req - 40 + (req - 5000) * 20 / 16000 + ((i * 7) % 25) - 12, (i * 3) % 20});
    }
    CHECK_EQ(int(run(rows, false).size()), 0);
}

// A level judged as soon as 7 follow it; a cut judges the rest with the neighbours they have; under 4 neighbours nothing is judged.
void streaming_and_cuts() {
    ToggleDetector d;
    ToggleOut o;
    for (int i = 0; i < 7; ++i) { d.push({5000 + 20 * i, 5000 + 20 * i, 0, 0}); CHECK_COND(!d.pop(o)); }
    d.push({5140, 5140, 0, 0});
    CHECK_COND(d.pop(o));
    CHECK_EQ(o.req_mv, 5000);
    CHECK_COND(!d.pop(o));
    d.cut(true);
    int n = 0;
    while (d.pop(o)) ++n;
    CHECK_EQ(n, 7);
    // A new run after the cut: the landing is left out, a run of 4 levels has 3 neighbours each: not judged.
    d.push({9000, 9100, 0, 0});
    for (int i = 0; i < 4; ++i) d.push({9020 + 20 * i, 9020 + 20 * i, 0, 0});
    d.cut(false);
    CHECK_COND(!d.pop(o));
    // A 5-level run: each has 4.
    for (int i = 0; i < 5; ++i) d.push({9020 + 20 * i, 9020 + 20 * i + (i == 2 ? 70 : 0), 0, 7});
    d.cut(false);
    n = 0;
    int hits = 0;
    while (d.pop(o)) { ++n; hits += o.hit; if (o.hit) { CHECK_EQ(o.req_mv, 9060); CHECK_EQ(o.dev_mv, 70); CHECK_EQ(int(o.a), 7); } }
    CHECK_EQ(n, 5);
    CHECK_EQ(hits, 1);
}

// The neighbour span (700 mV): a 500 mV pass leaves no level with 4 neighbours (not judged), so an offset band 2 V wide on it trips
// nothing; on a 100 mV pass the same band shows only at its edges, at half its size (under kToggleOffMv); a 100 mV toggle still hits.
void span_caps_the_window() {
    const auto band = [](int req) { return req >= 14000 && req <= 16000 ? 100 : 0; };
    std::vector<Row> coarse, fine;
    for (int req = 9000; req <= 20000; req += 500) coarse.push_back({req, req + 50 + band(req), 5});
    for (int req = 9000; req <= 20000; req += 100) fine.push_back({req, req + 50 + band(req), 5});
    int judged = -1;
    CHECK_EQ(int(run(coarse, false, &judged).size()), 0);
    CHECK_EQ(judged, 0);
    const auto hits = run(fine, false, &judged);
    CHECK_EQ(judged, int(fine.size()));
    CHECK_EQ(int(hits.size()), 0);
    fine[50].spread = 100;                       // 14.0 V toggles while read (AVS limit 60: the caller marks the kind)
    ToggleDetector d;
    ToggleOut o;
    int n = 0;
    for (const Row& r : fine) { d.push({r.req, r.out, r.spread, 0, true}); while (d.pop(o)) n += o.hit; }
    d.cut(false);
    while (d.pop(o)) n += o.hit;
    CHECK_EQ(n, 1);
    // the cell's value / limit: the clause nearer its limit
    ToggleOut c;
    c.dev_mv = -50; c.spread_mv = 15;
    CHECK_EQ(c.value(), 50); CHECK_EQ(c.limit(), kToggleOffMv);   // PPS: 50 - 60 > 15 - 30
    c.spread_mv = 28;
    CHECK_EQ(c.value(), 28); CHECK_EQ(c.limit(), 30);             // 28 - 30 > 50 - 60
    c.avs = true;
    CHECK_EQ(c.value(), 50); CHECK_EQ(c.limit(), 60);             // AVS: one 60 mV limit, the larger value
}

// The map: hits join into windows per APDO, the largest one names the level; a full map counts what it drops; the revisit's phase.
void map_joins_and_phases() {
    ToggleMap m;
    CHECK_COND(m.add(6, false, 8000, 40, 5, false, 100) != nullptr);   // a 100 mV pass hit
    m.add(6, false, 7980, 120, -10, true, 100);                        // zoom hits beside it
    m.add(6, false, 8020, 90, 0, true, 100);
    m.add(6, false, 16040, 95, -30, true, 100);
    m.add(5, false, 8000, 50, 0, true, 100);                           // another APDO: its own entry
    CHECK_EQ(m.size(), 3u);
    const Toggle& t = m.list()[0];
    CHECK_EQ(int(t.lo_mv), 7980);
    CHECK_EQ(int(t.hi_mv), 8020);
    CHECK_EQ(int(t.at_mv), 7980);
    CHECK_EQ(int(t.size_mv), 120);
    CHECK_EQ(int(t.trend_mv), -10);
    CHECK_EQ(int(t.looks), 3);
    CHECK_COND(t.flags & kTgFine);
    CHECK_EQ(int(m.list()[1].at_mv), 16040);
    for (int i = 0; i < 8; ++i) m.add(7, false, 5000 + 1000 * i, 50, 0, true, 100);   // an APDO keeps kMaxPerApdo
    CHECK_EQ(m.size(), 3 + kMaxPerApdo);
    CHECK_EQ(int(m.dropped()), 4);
    for (int i = 0; i < 4; ++i) m.add(8, false, 5000 + 1000 * i, 50, 0, true, 100);   // the run keeps kMaxToggles
    CHECK_EQ(m.size(), kMaxToggles);
    CHECK_EQ(int(m.dropped()), 7);
    // the up/down spans: one sign joins within the join distance, the other sign is its own span; the same caps
    SpanList u;
    u.add(6, false, 7900, 100, 100);
    u.add(6, false, 7800, 90, 100);
    u.add(6, false, 7700, -60, 100);
    u.add(6, false, 13900, 110, 100);
    CHECK_EQ(u.size(), 3u);
    CHECK_EQ(int(u.list()[0].lo_mv), 7800);
    CHECK_EQ(int(u.list()[0].hi_mv), 7900);
    CHECK_EQ(int(u.list()[0].worst_mv), 100);
    CHECK_EQ(int(u.list()[0].n), 2);
    CHECK_EQ(int(u.list()[1].worst_mv), -60);
    for (int i = 0; i < 4; ++i) u.add(6, false, 3000 + 1000 * i, 50, 100);
    CHECK_EQ(u.size(), kMaxPerApdo);
    CHECK_EQ(int(u.dropped()), 3);
    CHECK_EQ(int(ToggleMap::judge(8000, 8050, 110, -20, false)), int(TogglePhase::Toggling));
    CHECK_EQ(int(ToggleMap::judge(16040, 16100, 8, -30, false)), int(TogglePhase::StuckHigh));
    CHECK_EQ(int(ToggleMap::judge(9000, 8900, 8, -20, false)), int(TogglePhase::StuckLow));
    CHECK_EQ(int(ToggleMap::judge(9000, 8985, 8, -20, false)), int(TogglePhase::Quiet));
    // the split limits: a steady 40 mV off is quiet for both kinds; a 45 mV spread toggles on PPS, not on AVS
    CHECK_EQ(int(ToggleMap::judge(20240, 20258, 4, -22, false)), int(TogglePhase::Quiet));
    CHECK_EQ(int(ToggleMap::judge(10000, 10130, 4, 88, true)), int(TogglePhase::Quiet));
    CHECK_EQ(int(ToggleMap::judge(10000, 10160, 4, 88, true)), int(TogglePhase::StuckHigh));
    CHECK_EQ(int(ToggleMap::judge(9000, 9000, 45, 0, false)), int(TogglePhase::Toggling));
    CHECK_EQ(int(ToggleMap::judge(9000, 9000, 45, 0, true)), int(TogglePhase::Quiet));
}

}  // namespace

int main() {
    real_map_four_hits();
    drift_and_scatter_are_quiet();
    streaming_and_cuts();
    span_caps_the_window();
    map_joins_and_phases();
    std::printf("test_pdspec_toggle: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
