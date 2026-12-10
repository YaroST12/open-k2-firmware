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
    for (int i = 0; i < 5; ++i) d.push({9020 + 20 * i, 9020 + 20 * i + (i == 2 ? 60 : 0), 0, 7});
    d.cut(false);
    n = 0;
    int hits = 0;
    while (d.pop(o)) { ++n; hits += o.hit; if (o.hit) { CHECK_EQ(o.req_mv, 9060); CHECK_EQ(o.dev_mv, 60); CHECK_EQ(int(o.a), 7); } }
    CHECK_EQ(n, 5);
    CHECK_EQ(hits, 1);
}

}  // namespace

int main() {
    real_map_four_hits();
    drift_and_scatter_are_quiet();
    streaming_and_cuts();
    std::printf("test_pdspec_toggle: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
