// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The voltage fold / track break finding on an upward programmable sweep (k2/pd/prog_track.hpp): the thresholds and their
// edges, the DNL zero step, a noisy sample, and the recorded sweeps (FH22 folds and breaks, the IQ4 and UGREEN sweeps are clean).
#include "test_util.h"
#include "k2/pd/prog_track.hpp"
#include <cstdio>
#include <vector>

using namespace k2;
using pd::Track;

struct Pt { int req, settled; };

// A recorded sweep: "requested_mv,settled_mv" rows, '#' lines are the provenance header.
static std::vector<Pt> load(const char* path) {
    std::vector<Pt> v;
    std::FILE* f = std::fopen(path, "r");
    CHECK_COND(f != nullptr);
    if (!f) return v;
    char line[96];
    while (std::fgets(line, sizeof line, f)) {
        int r = 0, s = 0;
        if (std::sscanf(line, "%d,%d", &r, &s) == 2) v.push_back({r, s});
    }
    std::fclose(f);
    return v;
}
// The first finding of a run over the points, every `every`-th point (the 100 mV record read as a coarser class).
static pd::TrackScan scan(const std::vector<Pt>& pts, unsigned every = 1) {
    pd::TrackScan s;
    for (std::size_t i = 0; i < pts.size(); i += every) s.feed(pts[i].req, pts[i].settled);
    return s;
}

// A clean step goes up by about the request. Equal and small negatives are the DNL -1 LSB case (a 20 mV request may give 0 mV);
// the fold margin is "more than 50 mV below the previous settled", so 50 itself passes and 51 does not.
static void test_fold_edges() {
    CHECK_EQ(int(pd::track_step(7000, 6997, 7020, 7017)), int(Track::None));    // +20, tracking
    CHECK_EQ(int(pd::track_step(7000, 6997, 7020, 6997)), int(Track::None));    // 0 mV: DNL -1 LSB
    CHECK_EQ(int(pd::track_step(7000, 6997, 7020, 6977)), int(Track::None));    // -20 mV: a zero step plus -1 LSB
    CHECK_EQ(int(pd::track_step(7000, 6997, 7020, 6947)), int(Track::None));    // -50 mV exactly: the margin, not past it
    CHECK_EQ(int(pd::track_step(7000, 6997, 7020, 6946)), int(Track::Fold));    // -51 mV
    CHECK_EQ(int(pd::track_step(19900, 19815, 20000, 19400)), int(Track::Fold));
}
// A noisy single sample (the monitor reaches +-13 mV; the settled value is a tail mean, so less): two of them in opposite
// directions are -26 mV at the worst, well inside the margin.
static void test_noise_is_not_a_fold() {
    CHECK_EQ(int(pd::track_step(7000, 7013, 7020, 7007)), int(Track::None));    // -6 mV
    CHECK_EQ(int(pd::track_step(7000, 7013, 7020, 6987)), int(Track::None));    // -26 mV between samples
    CHECK_EQ(int(pd::track_step(7000, 7013, 7020, 6987 - 20)), int(Track::None));   // a zero step as well: -46 mV
}
// The break: the offset (request - settled) grows by more than 150 mV between neighbours without a fold. At the 20 and 100 mV
// classes a fall-behind that big is already a fold, so a break needs 500 mV and up (a flat step is one). An offset that
// shrinks (the output catching up, a first point still settling) is never a finding.
static void test_break_edges() {
    CHECK_EQ(int(pd::track_step(10000, 9950, 10500, 10450)), int(Track::None));   // 500 up, tracking
    CHECK_EQ(int(pd::track_step(10000, 9950, 10500, 10300)), int(Track::None));   // 350 up: the offset moved by exactly 150
    CHECK_EQ(int(pd::track_step(10000, 9950, 10500, 10299)), int(Track::Break));  // 349 up: 151
    CHECK_EQ(int(pd::track_step(10000, 9950, 10500, 9950)), int(Track::Break));   // flat for a 500 mV request
    CHECK_EQ(int(pd::track_step(10000, 9950, 10100, 9951)), int(Track::None));    // 100 mV request, +1: offset grew by 99
    CHECK_EQ(int(pd::track_step(10000, 9950, 10100, 9900)), int(Track::None));    // -50: the fold margin edge, offset grew by 150
    CHECK_EQ(int(pd::track_step(10000, 9950, 10100, 10201)), int(Track::None));   // 251 up: it caught up, not a finding
    CHECK_EQ(int(pd::track_step(3300, 2900, 3400, 3340)), int(Track::None));      // a low first point 400 mV short, then tracking
}
// The scored-check form (PD Spec): behind > limit(step) is exactly "a finding", over every step size and move.
static void test_behind_and_limit_agree_with_track_step() {
    CHECK_EQ(pd::track_limit(20), 70);
    CHECK_EQ(pd::track_limit(100), 150);
    CHECK_EQ(pd::track_limit(500), 150);
    CHECK_EQ(pd::track_behind(19980, 19900, 20000, 19419), 501);   // the FH22 20 mV step: -481 mV
    CHECK_EQ(pd::track_behind(7000, 6997, 7020, 7017), 0);          // tracking
    CHECK_EQ(pd::track_behind(7000, 6997, 7100, 7500), -403);       // the output caught up
    CHECK_EQ(pd::track_behind(7000, 7003, 7100, 7500), -400);       // from a point above its request: judged from the request
    for (int step : {20, 40, 100, 500, 1000, 2000})
        for (int delta = -2600; delta <= 2600; ++delta) {
            const bool finding = pd::track_behind(10000, 9950, 10000 + step, 9950 + delta) > pd::track_limit(step);
            CHECK_EQ(finding, pd::track_step(10000, 9950, 10000 + step, 9950 + delta) != Track::None);
        }
}
// A point that sat ABOVE its request (an overshoot read before it settled) is no baseline: the next step is judged from that
// request, so coming back to the request is tracking (UGREEN 65W 2026-12-09: the 10.02 V point read >= 10.083 V, the 10.04 V one
// 10.032 V). A real fall below the request still folds, and a source tracking high still folds when it drops far.
static void test_a_fall_from_an_overshoot_is_judged_from_the_request() {
    for (int over = 51; over <= 300; ++over) {
        CHECK_EQ(int(pd::track_step(10020, 10020 + over, 10040, 10032)), int(Track::None));   // back 8 mV below the request
        CHECK_EQ(pd::track_behind(10020, 10020 + over, 10040, 10032), 8);                      // the offset grew from 0 to 8
    }
    CHECK_EQ(int(pd::track_step(16040, 16093, 16060, 16042)), int(Track::None));   // the 5-21 V APDO's 16 V point
    CHECK_EQ(int(pd::track_step(10020, 10090, 10040, 9970)), int(Track::None));    // 50 mV below the previous request: the margin
    CHECK_EQ(int(pd::track_step(10020, 10090, 10040, 9969)), int(Track::Fold));    // 51 below it
    CHECK_EQ(int(pd::track_step(19900, 19940, 20000, 19420)), int(Track::Fold));   // tracks 40 mV high, then folds to fixed 20 V
}
// A finding stands only while the output stays behind: a later point whose offset (request - settled) is back within the fold
// margin of the offset before the finding (an overshoot's counted as 0) withdraws it, and the scan goes on for a later one.
static void test_a_finding_the_output_recovers_from_is_withdrawn() {
    pd::TrackScan s;   // tracking 10 mV low, a one-point dip of 200 mV at 10.3 V, tracking again
    s.feed(10100, 10090); s.feed(10200, 10190); s.feed(10300, 10100);
    CHECK_EQ(int(s.kind()), int(Track::Fold));       // the fall itself is a finding
    s.feed(10400, 10390);
    CHECK_COND(!s.found());                           // offset 10 again: withdrawn
    s.feed(10500, 10490); s.feed(10600, 10200); s.feed(10700, 10200); s.feed(10800, 10200);
    CHECK_EQ(int(s.kind()), int(Track::Fold));       // a later fold that stays down is found and held
    CHECK_EQ(s.req_mv(), 10600); CHECK_EQ(s.from_mv(), 10490); CHECK_EQ(s.to_mv(), 10200);
    // the edge: back within 50 mV of the offset before (10) withdraws, 51 does not
    pd::TrackScan e;
    e.feed(10100, 10090); e.feed(10200, 9800); e.feed(10300, 10240);
    CHECK_COND(!e.found());                           // offset 60 = 10 + 50
    e.clear(); e.feed(10100, 10090); e.feed(10200, 9800); e.feed(10300, 10239);
    CHECK_COND(e.found());                            // offset 61
    // a fall to a level that then tracks 400 mV low is not a recovery: the level rises again, the offset does not
    pd::TrackScan l;
    l.feed(10000, 9990); l.feed(10100, 9700);
    for (int r = 10200; r <= 11000; r += 100) l.feed(r, r - 400);
    CHECK_EQ(int(l.kind()), int(Track::Fold)); CHECK_EQ(l.req_mv(), 10100);
    // a break (a plateau) the output catches up from is withdrawn the same way
    pd::TrackScan b;
    b.feed(10000, 9990); b.feed(10500, 9990);
    CHECK_EQ(int(b.kind()), int(Track::Break));
    b.feed(11000, 10990);
    CHECK_COND(!b.found());
}
// A dip (user decision 2026-12-10): a withdrawn FOLD whose level sat more than kTrackDipMv (100 mV) below its base. dipped() is
// true for the one feed() that withdrew it; req_mv() / to_mv() name it. A shallower withdrawn fold and a withdrawn break are none.
static void test_a_withdrawn_deep_fold_is_a_dip() {
    auto dip_of = [](int lv) {   // tracking 10 mV low, one point at lv for the 10.3 V request, tracking again
        pd::TrackScan s;
        s.feed(10100, 10090); s.feed(10200, 10190); s.feed(10300, lv);
        CHECK_COND(!s.dipped());
        s.feed(10400, 10390);
        const bool d = s.dipped();
        s.feed(10500, 10490);
        CHECK_COND(!s.dipped());   // one feed only
        return d;
    };
    CHECK_COND(!dip_of(10090));   // 100 mV below the base (10190): the margin, not past it
    CHECK_COND(dip_of(10089));    // 101
    CHECK_COND(!dip_of(10130));   // a withdrawn fold of 60 mV: neither fold nor dip
    pd::TrackScan s;
    s.feed(10100, 10090); s.feed(10200, 10190); s.feed(10300, 9500); s.feed(10400, 10390);
    CHECK_COND(s.dipped()); CHECK_EQ(s.req_mv(), 10300); CHECK_EQ(s.to_mv(), 9500);
    pd::TrackScan b;   // a break caught up from: no fall, no dip
    b.feed(10000, 9990); b.feed(10500, 9990); b.feed(11000, 10990);
    CHECK_COND(!b.dipped());
    pd::TrackScan f;   // a fold that stands: no dip
    f.feed(10100, 10090); f.feed(10200, 9500); f.feed(10300, 9500);
    CHECK_COND(f.found()); CHECK_COND(!f.dipped());
}
// UGREEN Nexode Air 65W, 2026-12-09 (runs/2026-12-09-ugreen65-ct-chain/run2): 20 mV sweeps that track within -12..+8 mV except
// one overshoot point read before it settled. Measured: the requests, 10.032 V at 10.04 V and 16.042 V at 16.06 V (the logged
// "fold" and its level), the 100 mV cells (card 13: -11..0 mV on 5-11 V, -32..+8 on 5-21 V), the tops (10.993 V at 11 V,
// 20.975 V at 21 V). Assumed: the overshoot point's level (only bounded below: >= 10.083 V and >= 16.093 V, the rule fired) and
// that the points between track at -8 mV. Neither sweep names a finding.
static std::vector<Pt> ugreen_20mv(int lo, int hi, int over_at, int over_mv, int fall_at, int fall_level) {
    std::vector<Pt> v;
    for (int r = lo; r <= hi; r += 20) v.push_back({r, r == over_at ? r + over_mv : r == fall_at ? fall_level : r - 8});
    return v;
}
static void test_ugreen_overshoot_is_not_a_fold() {
    for (int over : {63, 70, 96, 150}) {
        CHECK_COND(!scan(ugreen_20mv(9500, 11000, 10020, over, 10040, 10032)).found());
        CHECK_COND(!scan(ugreen_20mv(12500, 19000, 16040, over, 16060, 16042)).found());
        pd::TrackScan s;   // nor a dip at any point
        for (const auto& p : ugreen_20mv(9500, 11000, 10020, over, 10040, 10032)) { s.feed(p.req, p.settled); CHECK_COND(!s.dipped()); }
    }
}

// Only an upward request is judged.
static void test_downward_is_skipped() {
    CHECK_EQ(int(pd::track_step(20000, 19400, 19900, 19815)), int(Track::None));
    CHECK_EQ(int(pd::track_step(20000, 19400, 20000, 19000)), int(Track::None));   // the same request again
}

static void test_scan_keeps_the_first() {
    pd::TrackScan s;
    CHECK_COND(!s.found());
    s.feed(100, 100);                       // the first point only primes
    s.feed(200, 200);
    CHECK_COND(!s.found());
    s.feed(300, 100);                       // a fold: 200 -> 100
    s.feed(400, 120);                       // stays down
    s.feed(500, 50);                        // a second one is not reported
    CHECK_COND(s.found());
    CHECK_EQ(int(s.kind()), int(Track::Fold));
    CHECK_EQ(s.req_mv(), 300);
    CHECK_EQ(s.from_mv(), 200);
    CHECK_EQ(s.to_mv(), 100);
    CHECK_EQ(s.step_mv(), 100);
    s.clear();
    CHECK_COND(!s.found());
    s.feed(500, 500);                       // after clear() the next point primes again: no finding from 100 -> 500 history
    CHECK_COND(!s.found());
}

// FH22 (recorded 2026-11-15): tracks within 95 mV below to 19.9 V, then every request >= 20.0 V folds to 19.4 V.
static void test_fh22_pps_100mv_folds_at_20v() {
    const auto pts = load("tests/fixtures/sweep/fh22_pps_5000_21000.csv");
    CHECK_EQ(int(pts.size()), 161);
    const auto s = scan(pts);
    CHECK_COND(s.found());
    CHECK_EQ(int(s.kind()), int(Track::Fold));
    CHECK_EQ(s.req_mv(), 20000);
    CHECK_EQ(s.from_mv(), 19815);
    CHECK_EQ(s.to_mv(), 19400);
    CHECK_EQ(s.step_mv(), 100);
    // The same sweep up to 19.9 V alone is clean.
    const std::vector<Pt> below(pts.begin(), pts.begin() + 150);
    CHECK_EQ(below.back().req, 19900);
    CHECK_COND(!scan(below).found());
}
// The 20 mV class: the logged worst step of the PD Spec run, -481 mV between 19.98 V (settled 19.90 V) and 20.00 V (19.419 V).
static void test_fh22_pps_20mv_fold() {
    const std::vector<Pt> pts = {{19900, 19820}, {19920, 19840}, {19940, 19860}, {19960, 19880}, {19980, 19900}, {20000, 19419}, {20020, 19422}};
    const auto s = scan(pts);
    CHECK_EQ(int(s.kind()), int(Track::Fold));
    CHECK_EQ(s.req_mv(), 20000);
    CHECK_EQ(s.from_mv(), 19900);
    CHECK_EQ(s.to_mv(), 19419);
    CHECK_EQ(s.step_mv(), 20);
}
// The coarse classes read from the same record: at 500 and 1000 mV the folded level is not below the previous one by 50 mV
// (19.41 V -> 19.40 V, 18.9 V -> 19.4 V), but the offset jumps: a break at 20.0 V.
static void test_fh22_pps_coarse_classes_break_at_20v() {
    const auto pts = load("tests/fixtures/sweep/fh22_pps_5000_21000.csv");
    const auto s5 = scan(pts, 5);     // 5.0 5.5 ... 20.0
    CHECK_EQ(int(s5.kind()), int(Track::Break));
    CHECK_EQ(s5.req_mv(), 20000);
    CHECK_EQ(s5.from_mv(), 19410);
    CHECK_EQ(s5.to_mv(), 19400);
    CHECK_EQ(s5.step_mv(), 500);
    const auto s10 = scan(pts, 10);   // 5.0 6.0 ... 21.0
    CHECK_EQ(int(s10.kind()), int(Track::Break));
    CHECK_EQ(s10.req_mv(), 20000);
    CHECK_EQ(s10.step_mv(), 1000);
}
// The FH22 AVS sweep folds the same way at its last point: 20.0 V is the fixed-20 V setpoint (19.42 V). The points below it are clean.
static void test_fh22_avs_folds_at_20v() {
    const auto fh = load("tests/fixtures/sweep/fh22_avs_9000_20000.csv");
    CHECK_EQ(int(fh.size()), 111);
    const auto s = scan(fh);
    CHECK_EQ(int(s.kind()), int(Track::Fold));
    CHECK_EQ(s.req_mv(), 20000);
    CHECK_EQ(s.from_mv(), 19810);
    CHECK_EQ(s.to_mv(), 19423);
    CHECK_COND(!scan(std::vector<Pt>(fh.begin(), fh.end() - 1)).found());
}
// A clean source never flags, at any step class: the UGREEN AVS sweep (9-20 V, within 70 mV of the request throughout).
static void test_clean_sweeps_do_not_flag() {
    const auto ug = load("tests/fixtures/sweep/ugreen_avs_9000_20000.csv");
    CHECK_EQ(int(ug.size()), 111);
    CHECK_COND(!scan(ug).found());
    CHECK_COND(!scan(ug, 5).found());
    CHECK_COND(!scan(ug, 10).found());
}

int main() {
    test_fold_edges();
    test_noise_is_not_a_fold();
    test_break_edges();
    test_downward_is_skipped();
    test_behind_and_limit_agree_with_track_step();
    test_scan_keeps_the_first();
    test_a_fall_from_an_overshoot_is_judged_from_the_request();
    test_a_finding_the_output_recovers_from_is_withdrawn();
    test_ugreen_overshoot_is_not_a_fold();
    test_a_withdrawn_deep_fold_is_a_dip();
    test_fh22_pps_100mv_folds_at_20v();
    test_fh22_pps_20mv_fold();
    test_fh22_pps_coarse_classes_break_at_20v();
    test_fh22_avs_folds_at_20v();
    test_clean_sweeps_do_not_flag();
    return test_report("test_prog_track");
}
