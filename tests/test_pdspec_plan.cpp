// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check plan (k2/pdspec/plan.hpp): the levels a list offers, the walk over every ordered pair of fixed levels, the PPS points.
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <span>
#include <string_view>
#include <vector>

#include "k2/pdspec/plan.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::pdspec;

namespace {

pd::Pdo fixed(std::uint16_t mv, bool epr_bit = false) {
    pd::Pdo d;
    d.type = pd::PdoType::Fixed;
    d.min_mv = d.max_mv = mv;
    d.max_ma = 3000;
    d.raw = (1u << 26) | (epr_bit ? 1u << 23 : 0u) | (std::uint32_t(mv / 50) << 10) | 300;
    return d;
}
pd::Pdo pps(std::uint16_t lo, std::uint16_t hi) {
    pd::Pdo d;
    d.type = pd::PdoType::Pps;
    d.min_mv = lo;
    d.max_mv = hi;
    d.max_ma = 3000;
    d.raw = 0xC0000000u;
    return d;
}
pd::Pdo avs(std::uint16_t hi) {   // SPR AVS: 9 V up to 15 or 20 V
    pd::Pdo d;
    d.type = pd::PdoType::Avs;
    d.min_mv = 9000;
    d.max_mv = hi;
    d.max_ma = 3250;
    d.raw = 0xD0000000u;
    return d;
}
pd::SourceCaps caps(std::initializer_list<pd::Pdo> l) {
    pd::SourceCaps c;
    c.valid = true;
    for (const auto& d : l) c.pdos[c.num_pdos++] = d;
    return c;
}

void walk_covers_every_ordered_pair_once() {
    for (std::uint8_t n = 2; n <= kMaxNodes; ++n) {
        const Walk w = make_walk(n);
        CHECK_EQ(int(w.len), n * (n - 1) + 1);
        CHECK_EQ(int(w.node[0]), 0);
        CHECK_EQ(int(w.node[w.len - 1]), 0);
        std::array<std::array<int, kMaxNodes>, kMaxNodes> seen{};
        for (std::size_t i = 0; i + 1 < w.len; ++i) {
            CHECK_COND(w.node[i] != w.node[i + 1]);
            seen[w.node[i]][w.node[i + 1]]++;
        }
        for (std::uint8_t a = 0; a < n; ++a)
            for (std::uint8_t b = 0; b < n; ++b) CHECK_EQ(seen[a][b], a == b ? 0 : 1);
    }
    CHECK_EQ(int(make_walk(1).len), 0);
}

void walk_of_four_levels() {
    // 5/9/15/20 V: 12 measured transitions, the first one leaves 5 V.
    const Walk w = make_walk(4);
    const std::array<int, 13> want{0, 1, 0, 2, 0, 3, 1, 2, 1, 3, 2, 3, 0};
    for (std::size_t i = 0; i < want.size(); ++i) CHECK_EQ(int(w.node[i]), want[i]);
}

void levels_of_a_typical_list() {
    // 5/9/15/20 V + PPS 3.3-21 V + a second PPS 3.3-11 V, a 36 V K2: four fixed nodes ascending, two APDOs, no EPR.
    const auto c = caps({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 21000), pps(3300, 11000)});
    const Levels L = scan(c, 36000, false);
    CHECK_EQ(int(L.n_fixed), 4);
    CHECK_EQ(int(L.fixed[0]), 1);
    CHECK_EQ(int(L.fixed[3]), 4);
    CHECK_EQ(int(L.top_spr), 4);
    CHECK_EQ(int(L.n_pps), 2);
    CHECK_EQ(int(L.pps[0]), 5);
    CHECK_EQ(int(L.n_prog), 2);
    CHECK_COND(!L.epr_offered);
    CHECK_EQ(int(L.epr), 0);
}

void levels_unsorted_and_capped() {
    // A list out of order (12 V after 15 V) and a 20 V level above a 15 V ceiling: sorted by voltage, the 20 V left out.
    const auto c = caps({fixed(5000), fixed(15000), fixed(12000), fixed(20000)});
    const Levels L = scan(c, 15000, false);
    CHECK_EQ(int(L.n_fixed), 3);
    CHECK_EQ(int(L.fixed[1]), 3);   // 12 V
    CHECK_EQ(int(L.fixed[2]), 2);   // 15 V
    CHECK_EQ(int(L.top_spr), 2);
}

void epr_needs_the_proof_and_the_ceiling() {
    pd::SourceCaps c = caps({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000)});
    c.pdos[7] = fixed(28000);
    c.pdos[8] = fixed(36000);
    c.pdos[9] = fixed(48000);
    c.num_pdos = 10;
    const Levels no_proof = scan(c, 36000, false);
    CHECK_COND(no_proof.epr_offered);
    CHECK_EQ(int(no_proof.epr), 0);
    CHECK_EQ(int(no_proof.n_fixed), 4);
    const Levels proof = scan(c, 36000, true);
    CHECK_EQ(int(proof.epr), 8);           // 28 V, the lowest EPR level
    CHECK_EQ(int(proof.n_fixed), 5);
    CHECK_EQ(int(proof.fixed[4]), 8);
    CHECK_EQ(int(proof.top_spr), 4);
}

// The EPR timeout's level from the EPR list (the live list is the SPR one): the lowest EPR fixed level at or below the cap, SPR
// positions and AVS objects never; none without a list.
void epr_ka_level_from_the_epr_list() {
    pd::SourceCaps el = caps({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(5000, 21000)});
    el.pdos[7] = fixed(36000);
    el.pdos[8] = fixed(28000);
    el.pdos[9] = avs(28000);
    el.num_pdos = 10;
    CHECK_EQ(int(epr_ka_level(&el, 36000)), 9);   // 28 V
    CHECK_EQ(int(epr_ka_level(&el, 27000)), 0);   // every EPR level over the cap
    CHECK_EQ(int(epr_ka_level(nullptr, 36000)), 0);
    el.pdos[8] = fixed(48000);
    CHECK_EQ(int(epr_ka_level(&el, 36000)), 8);   // 36 V
}

// The programmable windows: the SPR PPS APDOs (list order), then the SPR AVS APDO; each one from its minimum (the floor when it is
// higher) to its maximum (the ceiling when it is lower), on its own resolution.
void windows_of_a_list() {
    const auto c = caps({fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(20000), pps(3300, 21000), pps(3300, 11000)});
    const Levels L = scan(c, 36000, false);
    CHECK_EQ(int(L.n_prog), 3);
    CHECK_EQ(int(L.prog[0].pos), 6);
    CHECK_COND(L.prog[0].kind == ProgKind::Pps);
    CHECK_EQ(int(L.prog[0].lo), 3300);
    CHECK_EQ(int(L.prog[0].hi), 21000);
    CHECK_EQ(int(L.prog[1].pos), 7);
    CHECK_EQ(int(L.prog[1].hi), 11000);
    CHECK_EQ(int(L.prog[2].pos), 5);
    CHECK_COND(L.prog[2].kind == ProgKind::Avs);
    CHECK_EQ(int(L.prog[2].lo), 9000);
    CHECK_EQ(int(L.prog[2].hi), 20000);
    CHECK_EQ(int(L.n_pps), 2);
    CHECK_EQ(int(L.pps[0]), 6);
    CHECK_EQ(int(L.n_avs), 1);
    // A 12 V ceiling and a 5 V floor (a self-powered K2): both ends clamped, odd values rounded inwards to the resolution.
    const auto d = caps({fixed(5000), pps(3310, 21000), avs(15000)});
    const Levels M = scan(d, 12050, false, 5010);
    CHECK_EQ(int(M.prog[0].lo), 5020);
    CHECK_EQ(int(M.prog[0].hi), 12040);
    CHECK_EQ(int(M.prog[1].lo), 9000);
    CHECK_EQ(int(M.prog[1].hi), 12000);
    // A window narrower than kMinSpanMv is not swept.
    const Levels N = scan(caps({fixed(5000), pps(3300, 4000)}), 36000, false);
    CHECK_EQ(int(N.n_prog), 0);
    CHECK_EQ(int(N.n_pps), 0);
}

// EPR AVS (a Deep run hands the APDO over, with the cable proof): its window after the SPR ones, capped at the ceiling; with every slot taken
// the AVS windows keep theirs and the PPS ones give way from the end (the keep-alive list keeps every PPS APDO).
pd::Pdo epr_avs(std::uint16_t hi) {
    pd::Pdo d = avs(hi);
    d.min_mv = 15000;
    d.max_ma = 5000;
    return d;
}
void epr_avs_window() {
    pd::SourceCaps c = caps({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(3300, 21000)});
    c.pdos[7] = fixed(28000);
    c.pdos[8] = epr_avs(28000);
    c.num_pdos = 9;
    CHECK_EQ(int(scan(c, 36000, true).n_prog), 1);                                // the standalone run: SPR windows only
    CHECK_EQ(int(scan(c, 36000, false, kHostFloorMv, &c.pdos[8], 9).n_prog), 1);  // no cable proof
    const Levels L = scan(c, 36000, true, kHostFloorMv, &c.pdos[8], 9);
    CHECK_EQ(int(L.n_prog), 2);
    CHECK_EQ(int(L.prog[1].pos), 9);
    CHECK_COND(L.prog[1].kind == ProgKind::Avs);
    CHECK_EQ(int(L.prog[1].lo), 15000);
    CHECK_EQ(int(L.prog[1].hi), 28000);
    CHECK_EQ(int(L.n_avs), 0);   // the caps note counts the SPR list
    CHECK_EQ(int(L.epr), 8);
    c.pdos[8] = epr_avs(48000);
    const Levels M = scan(c, 36000, true, kHostFloorMv, &c.pdos[8], 9);
    CHECK_EQ(int(M.prog[1].hi), 36000);
    pd::SourceCaps f = caps({fixed(5000, true), fixed(20000), avs(20000), pps(3300, 11000), pps(3300, 16000), pps(3300, 21000)});
    f.pdos[7] = fixed(28000);
    f.pdos[8] = epr_avs(28000);
    f.num_pdos = 9;
    const Levels F = scan(f, 36000, true, kHostFloorMv, &f.pdos[8], 9);
    CHECK_EQ(int(F.n_prog), 4);
    CHECK_EQ(int(F.prog[0].pos), 4);
    CHECK_EQ(int(F.prog[1].pos), 5);
    CHECK_EQ(int(F.prog[2].pos), 3);
    CHECK_EQ(int(F.prog[3].pos), 9);
    CHECK_EQ(int(F.n_pps), 3);
    const Levels G = scan(f, 36000, true);   // without EPR AVS: as before, three PPS and the SPR AVS
    CHECK_EQ(int(G.n_prog), 4);
    CHECK_EQ(int(G.prog[2].pos), 6);
    CHECK_EQ(int(G.prog[3].pos), 3);
    // The run hands the APDO over by itself (the live list is the SPR one again once the run left EPR mode); a fixed PDO or an SPR
    // position is no EPR AVS window.
    const pd::SourceCaps spr = caps({fixed(5000, true), fixed(20000), pps(3300, 21000)});
    const pd::Pdo ea = epr_avs(28000);
    CHECK_EQ(int(scan(spr, 36000, true, kHostFloorMv, &ea, 9).n_prog), 2);
    CHECK_EQ(int(scan(spr, 36000, true, kHostFloorMv, &ea, 9).epr), 0);   // the EPR fixed walk node stays out
    const pd::Pdo fx = fixed(28000);
    CHECK_EQ(int(scan(spr, 36000, true, kHostFloorMv, &fx, 8).n_prog), 1);
    CHECK_EQ(int(scan(spr, 36000, true, kHostFloorMv, &ea, 3).n_prog), 1);
}

// The measured moves of one pass, in order.
std::vector<Move> moves(Sweep s) {
    std::vector<Move> v;
    Move m;
    while (s.next(m)) v.push_back(m);
    return v;
}
Prog window(std::int32_t lo, std::int32_t hi, ProgKind k = ProgKind::Pps) { return {1, k, lo, hi}; }

// SPT.6 E.2.k: per step size, up from Vmin while a whole step fits, then the rest up to Vmax; down the same way to Vmin.
void full_sweep_up_then_down() {
    const auto v = moves(make_sweep(window(3300, 11000), 1, Fine::Zones));   // 100 mV
    CHECK_EQ(int(v.size()), 154);
    CHECK_EQ(int(v[0].mv), 3400);
    CHECK_EQ(int(v[76].mv), 11000);
    CHECK_EQ(int(v[77].mv), 10900);
    CHECK_EQ(int(v[153].mv), 3300);
    for (const Move& m : v) CHECK_COND(m.measured);
    CHECK_EQ(int(measured_moves(make_sweep(window(3300, 11000), 1, Fine::Zones))), 154);
}

void a_step_that_does_not_fit_ends_on_the_rest() {
    const auto v = moves(make_sweep(window(3300, 11000), 2, Fine::Zones));   // 500 mV: 15 steps to 10.8 V, then 200 mV to 11 V
    CHECK_EQ(int(v.size()), 32);
    CHECK_EQ(int(v[14].mv), 10800);
    CHECK_EQ(int(v[15].mv), 11000);
    CHECK_EQ(int(v[16].mv), 10500);
    CHECK_EQ(int(v[30].mv), 3500);
    CHECK_EQ(int(v[31].mv), 3300);
}

void slams_are_two_moves() {
    const auto v = moves(make_sweep(window(3300, 11000), 3, Fine::Zones));
    CHECK_EQ(int(v.size()), 2);
    CHECK_EQ(int(v[0].mv), 11000);
    CHECK_EQ(int(v[1].mv), 3300);
    CHECK_COND(v[0].measured && v[1].measured);
}

// 20 mV (Fine::Zones): the window's start, middle and top 10-step windows, its top 2 V and +-200 mV around 9, 12, 15 and 20 V, joined
// where they touch, up in order and down in reverse; the moves between zones are not measured.
void twenty_mv_zones() {
    const auto v = moves(make_sweep(window(3300, 11000), 0, Fine::Zones));   // zones 3.3-3.5, 7.04-7.24, 8.8-11.0 V (9 V +-200 joins the top 2 V)
    CHECK_EQ(int(v.size()), 264);
    int measured = 0;
    for (const Move& m : v) measured += m.measured;
    CHECK_EQ(measured, 260);
    CHECK_EQ(int(v[0].mv), 3320);
    CHECK_EQ(int(v[9].mv), 3500);
    CHECK_COND(!v[10].measured);
    CHECK_EQ(int(v[10].mv), 7040);         // (3300 + 11000) / 2 - 100, down to 20 mV
    CHECK_EQ(int(v[11].mv), 7060);
    CHECK_COND(!v[21].measured);
    CHECK_EQ(int(v[21].mv), 8800);
    CHECK_EQ(int(v[131].mv), 11000);
    CHECK_EQ(int(v[132].mv), 10980);       // the top zone goes down at once
    CHECK_EQ(int(v[241].mv), 8800);
    CHECK_COND(!v[242].measured);
    CHECK_EQ(int(v[242].mv), 7240);        // up to the middle zone's top, not measured
    CHECK_EQ(int(v[263].mv), 3300);
    CHECK_COND(v[263].measured);
    // The full 20 mV sweep (the option), and a window too narrow for three windows: the whole range.
    CHECK_EQ(int(measured_moves(make_sweep(window(3300, 11000), 0, Fine::Full))), 770);
    CHECK_EQ(int(measured_moves(make_sweep(window(3300, 3800), 0, Fine::Zones))), 50);
    // 5-21 V: 5.0-5.2, 8.8-9.2, 11.8-12.2, 12.9-13.1 (the middle), 14.8-15.2, 19.0-21.0 V.
    const Zones z = fine_zones(window(5000, 21000), 5000, 21000, Fine::Zones, 20);
    CHECK_EQ(int(z.n), 6);
    const int want[6][2] = {{5000, 5200}, {8800, 9200}, {11800, 12200}, {12900, 13100}, {14800, 15200}, {19000, 21000}};
    for (std::size_t i = 0; i < 6 && i < z.n; ++i) { CHECK_EQ(int(z.a[i]), want[i][0]); CHECK_EQ(int(z.b[i]), want[i][1]); }
    CHECK_EQ(int(measured_moves(make_sweep(window(5000, 21000), 0, Fine::Zones))), 2 * (10 + 20 + 20 + 10 + 20 + 100));
}

// The phone preset: the default zones plus 20 mV at 6.6-11 V and 13.6-21 V (the bands swallow the zones inside them).
void phone_zones() {
    const auto v = moves(make_sweep(window(5000, 21000), 0, Fine::Phone));
    CHECK_EQ(int(v[0].mv), 5020);
    CHECK_COND(v[0].measured);
    const Zones w = fine_zones(window(5000, 21000), 5000, 21000, Fine::Phone, 20);
    const int want[5][2] = {{5000, 5200}, {6600, 11000}, {11800, 12200}, {12900, 13100}, {13600, 21000}};
    CHECK_EQ(int(w.n), 5);
    for (std::size_t i = 0; i < 5 && i < w.n; ++i) { CHECK_EQ(int(w.a[i]), want[i][0]); CHECK_EQ(int(w.b[i]), want[i][1]); }
    CHECK_EQ(int(measured_moves(make_sweep(window(5000, 21000), 0, Fine::Phone))), 2 * (10 + 220 + 20 + 10 + 370));
    const Zones z = fine_zones(window(3300, 11000), 5000, 11000, Fine::Phone, 20);
    CHECK_EQ(int(z.n), 2);
    CHECK_EQ(int(z.a[0]), 5000);
    CHECK_EQ(int(z.b[0]), 5200);
    CHECK_EQ(int(z.a[1]), 6600);
    CHECK_EQ(int(z.b[1]), 11000);
    CHECK_EQ(int(measured_moves(make_sweep(window(5000, 21000), 1, Fine::Phone))), 320);   // the 100 mV pass as always
}

// Zones join where they overlap or sit one step apart, stay apart otherwise, and clip to the window.
void zones_join() {
    Zones z;
    z.add(9000, 9200, 5000, 11000, 20);
    z.add(8000, 8200, 5000, 11000, 20);
    z.add(9220, 9400, 5000, 11000, 20);   // one step past the first: joins it
    CHECK_EQ(int(z.n), 2);
    CHECK_EQ(int(z.a[0]), 8000);
    CHECK_EQ(int(z.a[1]), 9000);
    CHECK_EQ(int(z.b[1]), 9400);
    z.add(8100, 9100, 5000, 11000, 20);   // bridges both
    CHECK_EQ(int(z.n), 1);
    CHECK_EQ(int(z.a[0]), 8000);
    CHECK_EQ(int(z.b[0]), 9400);
    z.add(10900, 12000, 5000, 11000, 20);   // clipped to 10.9-11.0 V
    CHECK_EQ(int(z.n), 2);
    CHECK_EQ(int(z.b[1]), 11000);
    z.add(4000, 5010, 5000, 11000, 20);   // 5.00-5.02 V after the clip: under two steps, nothing
    CHECK_EQ(int(z.n), 2);
}

// An APDO that starts under 5 V: its passes from 5 V up first, then the same under 5 V, then the slams over the whole window.
void sub_five_last() {
    const Prog p = window(3300, 11000);
    CHECK_COND(split5(p));
    CHECK_COND(!split5(window(5000, 11000)));
    CHECK_EQ(int(window_passes(p)), 7);
    CHECK_EQ(int(window_passes(window(5000, 11000))), 4);
    const PassStep s0 = pass_step(p, 0), s3 = pass_step(p, 3), s5 = pass_step(p, 5), s6 = pass_step(p, 6);
    CHECK_EQ(int(s0.cls), 0);
    CHECK_COND(s0.part == Part::Main);
    CHECK_EQ(int(s3.cls), 0);
    CHECK_COND(s3.part == Part::Sub);
    CHECK_EQ(int(s5.cls), 2);
    CHECK_EQ(int(s6.cls), int(kSlam));
    CHECK_COND(s6.part == Part::Whole);
    const auto up = moves(make_sweep(p, 1, Fine::Zones, Part::Main));
    CHECK_EQ(int(up.front().mv), 5100);
    CHECK_EQ(int(up.back().mv), 5000);
    const auto sub = moves(make_sweep(p, 1, Fine::Zones, Part::Sub));
    CHECK_EQ(int(sub.front().mv), 3400);
    CHECK_EQ(int(sub[16].mv), 5000);
    CHECK_EQ(int(sub.back().mv), 3300);
    const auto slam = moves(make_sweep(p, kSlam, Fine::Zones));
    CHECK_EQ(int(slam[0].mv), 11000);
    CHECK_EQ(int(slam[1].mv), 3300);
}

// SPR AVS: 100 mV resolution, step sizes 100, 500 and 1000 mV (vAvsSmallStep), then the slams.
void avs_steps() {
    CHECK_EQ(step_mv(ProgKind::Avs, 0), 100);
    CHECK_EQ(step_mv(ProgKind::Avs, 2), 1000);
    CHECK_EQ(step_mv(ProgKind::Pps, 0), 20);
    CHECK_EQ(int(measured_moves(make_sweep(window(9000, 20000, ProgKind::Avs), 0, Fine::Zones))), 220);   // no 20 mV windows for AVS
    CHECK_EQ(int(measured_moves(make_sweep(window(9000, 20000, ProgKind::Avs), 2, Fine::Zones))), 22);
}


// ---- the PDO order: lists from raw words, as the decoders build them ----
std::uint32_t wf(std::uint32_t mv, std::uint32_t ma, std::uint32_t flags = 0) { return flags | (mv / 50) << 10 | ma / 10; }
std::uint32_t wpps(std::uint32_t lo, std::uint32_t hi, std::uint32_t ma) { return 0xC0000000u | (hi / 100) << 17 | (lo / 100) << 8 | ma / 50; }
std::uint32_t wsavs(std::uint32_t ma15, std::uint32_t ma20) { return 0xE0000000u | (ma15 / 10) << 10 | ma20 / 10; }
std::uint32_t weavs(std::uint32_t lo, std::uint32_t hi, std::uint32_t w) { return 0xD0000000u | (hi / 100) << 17 | (lo / 100) << 8 | w; }
std::uint32_t wbat(std::uint32_t lo, std::uint32_t hi, std::uint32_t mw) { return 0x40000000u | (hi / 50) << 20 | (lo / 50) << 10 | mw / 250; }
std::uint32_t wvar(std::uint32_t lo, std::uint32_t hi, std::uint32_t ma) { return 0x80000000u | (hi / 50) << 20 | (lo / 50) << 10 | ma / 10; }
pd::SourceCaps spr(std::initializer_list<std::uint32_t> w) {
    std::array<std::uint8_t, 28> p{};
    std::size_t n = 0;
    for (const std::uint32_t v : w) { for (int b = 0; b < 4; ++b) p[4 * n + b] = std::uint8_t(v >> (8 * b)); ++n; }
    pd::SourceCaps c;
    pd::decode_source_caps(c, std::uint16_t(0x01A1 | n << 12), std::span<const std::uint8_t>(p.data(), 4 * n), 1);
    return c;
}
pd::SourceCaps epr(std::initializer_list<std::uint32_t> w) {   // the EPR engine's fill: every word decoded, zeros included
    pd::SourceCaps c;
    for (const std::uint32_t v : w) c.pdos[c.num_pdos++] = pd::decode_pdo(v);
    c.valid = c.epr = true;
    c.spec_rev = 2;
    return c;
}
std::string_view txt(const char* s) {   // K2_P-packed names: compare their text
    static char b[2][64];
    static unsigned i;
    return strpack::unpack(s, b[i++ & 1]);
}
pd::Revision rev(std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; }
// The verdict of one judged order measurement, as the result shows it.
Verdict order_verdict(const Order& o, const pd::Revision& r) {
    Agg a;
    a.add(def(Check::PdoOrder).kind, order_meas(o, r));
    return verdict(Check::PdoOrder, a);
}

void pdo_order_sbs_avs_after_pps() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 26);
    // The 100 W charger of the report: 5/9/12/15 V 3 A, 20 V 5 A, PPS 5-11 V 5 A at 6, SPR AVS 9-20 V 3 A at 7.
    const auto sbs = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wsavs(3000, 3000)});
    const Order o = pdo_order(sbs);
    CHECK_EQ(o.bits, kOrdAvsPps);
    CHECK_EQ(int(o.pos), 7);
    CHECK_EQ(int(order_verdict(o, rev(3, 2))), int(Verdict::Fail));
    CHECK_EQ(int(order_verdict(o, rev(3, 3))), int(Verdict::Fail));
    CHECK_EQ(int(order_verdict(o, rev(3, 1))), int(Verdict::Unverified));   // a note, not a verdict
    CHECK_EQ(int(order_verdict(o, pd::Revision{})), int(Verdict::Unverified));
    const Meas m = order_meas(o, rev(3, 1));
    CHECK_EQ(int(m.b), 0x31);
    CHECK_EQ(m.hi, kOrdAvsPps);
    CHECK_EQ(order_meas(o, rev(3, 2)).hi, 0);
    CHECK_COND(txt(order_name(o.bits)) == "AVS after PPS");
    // The same list in the specification's order passes, whatever the revision.
    const auto good = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wsavs(3000, 3000), wpps(5000, 11000, 5000)});
    CHECK_EQ(pdo_order(good).bits, 0);
    CHECK_EQ(int(pdo_order(good).pos), 0);
    CHECK_EQ(int(order_verdict(pdo_order(good), rev(3, 2))), int(Verdict::Pass));
    CHECK_EQ(int(order_verdict(pdo_order(good), pd::Revision{})), int(Verdict::Pass));
    // The card form (positions only, avs_follows_pps) agrees with the list walk on every list here.
    const auto by_pos = [](const pd::SourceCaps& c) {
        unsigned pps = 0, avs = 0;
        for (std::size_t i = 0; i < c.num_pdos; ++i) {
            if (c.pdos[i].type == pd::PdoType::Pps && !pps) pps = unsigned(i + 1);
            if (c.pdos[i].type == pd::PdoType::Avs && (c.pdos[i].raw >> 28) == 0xE) avs = unsigned(i + 1);
        }
        return avs_follows_pps(pps, avs);
    };
    const auto mixed = spr({k5, wpps(5000, 11000, 5000), wsavs(3000, 3000), wpps(3300, 21000, 3000)});
    const auto no_avs = spr({k5, wf(9000, 3000), wpps(5000, 11000, 5000)});
    for (const pd::SourceCaps* l : {&sbs, &good, &mixed, &no_avs})
        CHECK_EQ(by_pos(*l), (pdo_order(*l).bits & kOrdAvsPps) != 0);
    CHECK_EQ(by_pos(mixed), true);
    CHECK_EQ(avs_follows_pps(0, 5), false);
    CHECK_EQ(avs_follows_pps(3, 0), false);
    // Battery and variable between fixed and the APDOs, each by minimum voltage.
    CHECK_EQ(pdo_order(spr({k5, wf(9000, 3000), wbat(5000, 12000, 20000), wbat(9000, 21000, 20000), wvar(5000, 12000, 2000),
                            wvar(5000, 15000, 2000), wpps(3300, 11000, 3000)})).bits, 0);
    // A note and a judged finding: the judged one names the cell and fails without a revision.
    const Order both = pdo_order(spr({k5, wf(12000, 3000), wf(9000, 3000), wpps(5000, 11000, 3000), wsavs(3000, 0)}));
    CHECK_EQ(both.bits, kOrdAvsPps | kOrdVolt);
    CHECK_EQ(int(both.pos), 3);
    CHECK_EQ(int(order_verdict(both, pd::Revision{})), int(Verdict::Fail));
    CHECK_COND(txt(order_name(both.bits)) == "voltage order");
}

void pdo_order_findings() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 26);
    // Fixed out of order.
    Order o = pdo_order(spr({k5, wf(15000, 3000), wf(9000, 3000), wf(20000, 3000)}));
    CHECK_EQ(o.bits, kOrdVolt);
    CHECK_EQ(int(o.pos), 3);
    CHECK_EQ(int(order_verdict(o, pd::Revision{})), int(Verdict::Fail));
    // vSafe5V not first: 9 V at 1, 5 V at 2.
    o = pdo_order(spr({wf(9000, 3000), k5, wf(12000, 3000)}));
    CHECK_COND((o.bits & kOrdFirst) != 0);
    CHECK_EQ(int(o.pos), 1);
    CHECK_COND(txt(order_name(o.bits)) == "5V not first");
    // PDO 1 an APDO.
    CHECK_COND((pdo_order(spr({wpps(3300, 11000, 3000)})).bits & kOrdFirst) != 0);
    // The same type and voltage twice: fixed (adjacent and apart), PPS.
    o = pdo_order(spr({k5, wf(9000, 2000), wf(9000, 3000)}));
    CHECK_EQ(o.bits, kOrdDup);
    CHECK_EQ(int(o.pos), 3);
    CHECK_EQ(pdo_order(spr({k5, wf(5000, 1500)})).bits, kOrdDup);
    CHECK_EQ(pdo_order(spr({k5, wf(9000, 3000), wpps(3300, 11000, 3000), wpps(3300, 11000, 5000)})).bits, kOrdDup);
    CHECK_EQ(pdo_order(spr({k5, wsavs(3000, 3000), wsavs(3000, 2000)})).bits, kOrdDup);   // one SPR AVS APDO only
    // PPS by maximum voltage: 3.3-21 V before 3.3-11 V.
    o = pdo_order(spr({k5, wf(9000, 3000), wpps(3300, 21000, 3000), wpps(3300, 11000, 5000)}));
    CHECK_EQ(o.bits, kOrdVolt);
    CHECK_EQ(int(o.pos), 4);
    // PPS sorted by maximum, not minimum: 5-11 V after 3.3-11 V's ... 3.3-16 V after 5-11 V is fine.
    CHECK_EQ(pdo_order(spr({k5, wpps(5000, 11000, 3000), wpps(3300, 16000, 3000)})).bits, 0);
    // A type out of the order: fixed after a PPS, variable before battery.
    o = pdo_order(spr({k5, wpps(3300, 11000, 3000), wf(9000, 3000)}));
    CHECK_EQ(o.bits, kOrdType);
    CHECK_EQ(int(o.pos), 3);
    CHECK_EQ(pdo_order(spr({k5, wvar(5000, 12000, 2000), wbat(5000, 12000, 20000)})).bits, kOrdType);
    // An EPR AVS APDO or a zero object in an SPR list.
    CHECK_EQ(pdo_order(spr({k5, weavs(15000, 28000, 140)})).bits, kOrdType);
    CHECK_EQ(pdo_order(spr({k5, 0u, wf(9000, 3000)})).bits, kOrdType);
    // Nothing judged on no list.
    CHECK_EQ(pdo_order(pd::SourceCaps{}).bits, 0);
}

void pdo_order_epr() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 26 | 1u << 23);
    const std::uint32_t eavs = weavs(15000, 28000, 140);
    // 5/9/15/20 V, zero-filled to 7, 28 V at 8, the EPR AVS at 9.
    const auto good = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), 0, 0, 0, wf(28000, 5000), eavs});
    CHECK_EQ(pdo_order(good).bits, 0);
    CHECK_EQ(pdo_order(epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), 0, 0, 0, wf(28000, 5000), wf(36000, 5000),
                            wf(48000, 5000), weavs(15000, 48000, 240)})).bits, 0);
    CHECK_EQ(pdo_order(epr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wsavs(3000, 3000),
                            wpps(5000, 21000, 5000), wf(28000, 5000), eavs})).bits, 0);   // 7 SPR objects: nothing to fill
    // The SPR part's own order counts in the EPR list as well.
    CHECK_EQ(pdo_order(epr({k5, wf(15000, 3000), wf(9000, 3000), 0, 0, 0, 0, wf(28000, 5000), eavs})).bits, kOrdVolt);
    // Not zero-filled: the EPR objects straight after the SPR part.
    Order o = pdo_order(epr({k5, wf(9000, 3000), wf(20000, 5000), wf(28000, 5000), eavs}));
    CHECK_EQ(o.bits, kOrdEpr);
    CHECK_EQ(int(o.pos), 4);
    // An object after the zero fill inside 1..7.
    CHECK_EQ(pdo_order(epr({k5, wf(9000, 3000), 0, wf(20000, 5000), 0, 0, 0, wf(28000, 5000), eavs})).bits, kOrdEpr);
    // EPR fixed out of order, the AVS before a fixed level, two EPR AVS, no EPR AVS, an SPR object from 8.
    o = pdo_order(epr({k5, wf(20000, 5000), 0, 0, 0, 0, 0, wf(36000, 5000), wf(28000, 5000), eavs}));
    CHECK_EQ(o.bits, kOrdEpr);
    CHECK_EQ(int(o.pos), 9);
    CHECK_EQ(pdo_order(epr({k5, wf(20000, 5000), 0, 0, 0, 0, 0, eavs, wf(28000, 5000)})).bits, kOrdEpr);
    CHECK_EQ(pdo_order(epr({k5, wf(20000, 5000), 0, 0, 0, 0, 0, wf(28000, 5000), eavs, eavs})).bits, kOrdEpr);
    CHECK_EQ(pdo_order(epr({k5, wf(20000, 5000), 0, 0, 0, 0, 0, wf(28000, 5000)})).bits, kOrdEpr);
    CHECK_EQ(pdo_order(epr({k5, wf(20000, 5000), 0, 0, 0, 0, 0, wpps(3300, 21000, 5000), eavs})).bits, kOrdEpr);
    // The EPR list beside a live SPR list (the informational EPR_Get_Source_Cap answer): both are checked.
    const auto spr_ok = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000)});
    CHECK_EQ(pdo_order(spr_ok, &good).bits, 0);
    const auto bad = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), wf(28000, 5000), eavs});
    CHECK_EQ(pdo_order(spr_ok, &bad).bits, kOrdEpr);
    // A partial EPR list (chunks missing) is not judged.
    auto part = bad;
    part.epr_partial = true;
    CHECK_EQ(pdo_order(spr_ok, &part).bits, 0);
}

// The family's measured moves: the time budget of a run is about this many capture windows.
void family_moves() {
    const Levels L = scan(caps({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000), pps(3300, 11000)}), 36000, false);
    // Split at 5 V: 20 mV zones 260 + 60, 100 mV 120 + 34, 500 mV 24 + 8, the slams 2. Full: the same moves as one window.
    CHECK_EQ(int(family_moves(L, Fine::Zones)), 260 + 60 + 120 + 34 + 24 + 8 + 2);
    CHECK_EQ(int(family_moves(L, Fine::Full)), 770 + 154 + 32 + 2);
}

}  // namespace


// ---- the caps power rules (USB PD R3.2 3.2.4, 3.2.5): lists from raw words ----
Verdict caps_verdict(const CapsRules& r, std::size_t i, const pd::Revision& v) {
    Agg a;
    const Check c = Check(std::size_t(Check::PdpFixed) + i);
    a.add(def(c).kind, caps_meas(r, i, v));
    return verdict(c, a);
}
void check_find(const CapsFind& f, std::int32_t bits, int a, int b) {
    CHECK_EQ(f.bits, bits);
    CHECK_EQ(int(f.a), a);
    CHECK_EQ(int(f.b), b);
    CHECK_EQ(int(f.skip), int(Skip::None));
}

void caps_rules_sbs() {
    // The 100 W charger of the report: 5/9/12/15 V 3 A, 20 V 5 A, PPS 5-11 V 5 A, SPR AVS 9-20 V 3 A / 3 A; no SCEDB, cable unread.
    const auto sbs = spr({wf(5000, 3000, 1u << 26), wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000),
                          wpps(5000, 11000, 5000), wsavs(3000, 3000)});
    const CapsRules r = caps_rules({&sbs, nullptr, 0, 0, false});
    CHECK_EQ(int(r.pdp_w), 100);
    CHECK_COND(!r.pdp_ext);
    check_find(r.f[0], 8, 3, 12);     // 12 V: an optional fixed voltage above 9 V (3.2.5.1 item 1): out of spec, a note (user, 2026-11-29)
    check_find(r.f[1], 8, 7, 100);    // AVS 15-20 V 3 A, the 20 V fixed PDO says 5 A
    check_find(r.f[2], 32 | 256, 6, 9);   // a 9 V Prog at 100 W (Table 3.4 "-"): out of spec, a note; and no 20 V Prog (R3.0 Table 10-7)
    CHECK_EQ(int(r.f[3].skip), int(Skip::NoEpr));
    CHECK_COND(r.any());
    CHECK_COND(txt(caps_word(Check::PdpFixed, r.f[0].bits)->text) == "# out of spec");
    CHECK_COND(txt(caps_word(Check::PdpAvs, r.f[1].bits)->text) == "15-20V want #");
    CHECK_COND(txt(caps_word(Check::PdpPps, r.f[2].bits)->text) == "9V out of spec");
    CHECK_COND(caps_word(Check::PdpEpr, 0) == nullptr);
    // Revision gating like the PDO order: a fail from a reported R3.2 on, else a note.
    CHECK_EQ(int(caps_verdict(r, 1, rev(3, 2))), int(Verdict::Fail));
    for (std::size_t i = 0; i < 3; ++i) {
        // the out of spec offers are notes at every revision; the missing 20 V Prog fails from R3.0 (to R3.2)
        if (i != 1) CHECK_EQ(int(caps_verdict(r, i, rev(3, 2))), int(i == 2 ? Verdict::Fail : Verdict::Unverified));
        CHECK_EQ(int(caps_verdict(r, i, rev(3, 1))), int(i == 2 ? Verdict::Fail : Verdict::Unverified));
        CHECK_EQ(int(caps_verdict(r, i, pd::Revision{})), int(Verdict::Unverified));
    }
    CHECK_EQ(int(caps_verdict(r, 2, rev(3, 3))), int(Verdict::Fail));   // R3.3 still lists the 20 V Prog at 100 W
    const Meas m = caps_meas(r, 1, rev(3, 2));
    CHECK_EQ(m.lo, 100);
    CHECK_EQ(m.hi, 0);
    CHECK_EQ(caps_meas(r, 1, rev(3, 1)).hi, kCapsNote);
    CHECK_EQ(caps_meas(r, 0, rev(3, 2)).hi, 8 | 256 | 512);
    CHECK_EQ(caps_meas(r, 0, rev(3, 1)).hi, kCapsNote);
    CHECK_EQ(caps_meas(r, 0, pd::Revision{}).hi, kCapsNote);
    CHECK_EQ(caps_soft(Check::PdpFixed), 8 | 256 | 512);
    // Bits together: 2 | 8 and 4 fail on R3.2, both bits kept; below it only the R2.0 rules (1, 2) fail.
    for (const std::int32_t bits : {2 | 8, 4, 1 | 8}) {
        CapsRules x = r;
        x.f[0].bits = bits;
        CHECK_EQ(caps_meas(x, 0, rev(3, 2)).hi, 0);
        CHECK_EQ(int(caps_verdict(x, 0, rev(3, 2))), int(Verdict::Fail));
        CHECK_EQ(int(caps_verdict(x, 0, rev(3, 1))), int((bits & 3) ? Verdict::Fail : Verdict::Unverified));
        CHECK_EQ(int(caps_verdict(x, 0, pd::Revision{})), int(Verdict::Unverified));
        CHECK_EQ(caps_meas(x, 0, rev(3, 2)).value, bits);
    }
    CHECK_COND(txt(caps_word(Check::PdpFixed, 2 | 8)->text) == "needs #");
    CHECK_COND(txt(caps_word(Check::PdpFixed, 4)->text) == "# not allowed");   // old cards: bit 4 still reads as before
    // The same charger as the rules want it passes at any revision.
    const auto good = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), wsavs(3000, 5000), wpps(5000, 21000, 5000)});
    const CapsRules g = caps_rules({&good, nullptr, 100, 0, true});
    CHECK_COND(g.pdp_ext);
    CHECK_COND(!g.any());
    for (std::size_t i = 0; i < 3; ++i) CHECK_EQ(int(caps_verdict(g, i, rev(3, 2))), int(Verdict::Pass));
    CHECK_EQ(int(caps_verdict(g, 0, pd::Revision{})), int(Verdict::Pass));
    CHECK_EQ(caps_meas(g, 0, rev(3, 2)).lo, 0x100 | 100);
}

// The split of a caps value by revision family (caps_split) against every bit set and every revision the source can report. The split is
// the union of its words' families, so tests/fixtures/pdspec/caps_families.tsv, which the Python and JS decoders read, holds the sets
// that can tell two rules apart: every word, every pair of words, and all of them (with and without kCapsNoSce). K2_WRITE_CAPS_FIXTURE=1 rewrites it.
// Line: check index (0 = PdpFixed .. 3 = PdpEpr), bits, heard revision code, fail families mask, note families mask (bit i = R2.0 .. R3.3).
void caps_split_fixture() {
    std::string path = __FILE__;
    path = path.substr(0, path.rfind('/')) + "/fixtures/pdspec/caps_families.tsv";
    std::string out;
    const std::array<std::uint8_t, 6> heards{0, 0x20, 0x30, 0x31, 0x32, 0x33};
    for (std::size_t i = 0; i < kCapsChecks; ++i) {
        const Check c = Check(std::size_t(Check::PdpFixed) + i);
        std::int32_t all = 0;
        for (const CapsWord& w : kCapsWords) if (w.check == c) all |= w.bit;
        for (std::int32_t bits = 1; bits <= all; ++bits) {
            if (bits & ~all) continue;
            for (const std::uint8_t h : heards) {
                const CapsSplit s = caps_split(c, bits, h);
                if (std::popcount(std::uint32_t(bits)) <= 2 || (bits | kCapsNoSce) == (all | kCapsNoSce))
                    out += std::to_string(i) + "\t" + std::to_string(bits) + "\t" + std::to_string(h) + "\t" + std::to_string(s.fail) + "\t" + std::to_string(s.note) + "\n";
                CHECK_EQ(s.fail & s.note, 0);
                if (bits & kCapsNoSce) { CHECK_EQ(s.fail | s.note, 0); continue; }
                // The family rule agrees with the engine's own verdict: a judged fail exactly when the cell fails (hi = 0).
                CapsRules r;
                r.f[i].bits = bits;
                const pd::Revision rv = h ? rev(h >> 4, h & 15) : pd::Revision{};
                CHECK_EQ(caps_meas(r, i, rv).hi == 0, s.fail != 0);
                CHECK_EQ(s.fail != 0 || s.note != 0, true);
            }
        }
    }
    if (std::getenv("K2_WRITE_CAPS_FIXTURE")) { FILE* f = std::fopen(path.c_str(), "wb"); CHECK_COND(f); if (f) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); } return; }
    FILE* f = std::fopen(path.c_str(), "rb");
    CHECK_COND(f);
    std::string have;
    if (f) { char buf[4096]; std::size_t n; while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) have.append(buf, n); std::fclose(f); }
    CHECK_COND(have == out);   // a rule moved: rewrite the fixture (K2_WRITE_CAPS_FIXTURE=1) and the Python / JS twins follow
    // Spot checks by hand: the R3.2 findings of the PDO list fail from R3.2 and are a note below; the cable limit is an R2.0 fail anywhere.
    CHECK_EQ(int(caps_split(Check::PdpFixed, 2, 0x32).fail), 1);      // needs #: an R2.0 rule
    CHECK_EQ(int(caps_split(Check::PdpFixed, 2, 0x31).fail), 1);
    CHECK_EQ(int(caps_split(Check::PdpFixed, 2, 0).note), 1);         // none heard: a note
    CHECK_EQ(int(caps_split(Check::PdpFixed, 4, 0x31).note), 8);      // # not allowed: R3.2
    CHECK_EQ(int(caps_split(Check::PdpPps, 128, 0x31).fail), 2);      // Prog want: R3.0 to R3.1
    CHECK_EQ(int(caps_split(Check::PdpPps, 128, 0x32).note), 2);
    CHECK_EQ(int(caps_split(Check::PdpFixed, 32, 0).fail), 1);
    CHECK_EQ(int(caps_split(Check::PdpPps, 4, 0x32).note), 16);       // no SPR AVS is an R3.3 rule: a note on an R3.2 source
    CHECK_EQ(int(caps_split(Check::PdpPps, 4, 0x33).fail), 16);
    CHECK_EQ(int(caps_split(Check::PdpFixed, 8, 0x33).note), 8);      // an out of spec offer is a note at every revision
}

// The fixed set and PPS rules over a spread of SPR lists, PDPs, cables and heard revisions, locked to tests/fixtures/pdspec/caps_lists.tsv:
// the web (k2proto.js pdSpecCapsRules) judges a stored run's list again with it. K2_WRITE_CAPS_FIXTURE=1 rewrites it. Line: the raw words
// (hex, comma), SCEDB PDP W (0 = none), 5 A cable, heard, fixed bits / a / b, PPS bits / a / b, PPS skipped (no PPS).
void caps_lists_fixture() {
    std::string path = __FILE__;
    path = path.substr(0, path.rfind('/')) + "/fixtures/pdspec/caps_lists.tsv";
    const std::vector<std::vector<std::uint32_t>> fixed = {
        {wf(5000, 3000)}, {wf(5000, 3000), wf(9000, 3000)}, {wf(5000, 3000), wf(9000, 2220), wf(12000, 1670)},
        {wf(5000, 3000), wf(9000, 3000), wf(12000, 3000), wf(15000, 3000)}, {wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3000)},
        {wf(5000, 3000, 1u << 23), wf(9000, 3000), wf(15000, 3000), wf(20000, 5000)}, {wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 2000)},
        {wf(5000, 3000), wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 3250)}, {wf(5000, 2000), wf(20000, 5000)}};
    const std::vector<std::vector<std::uint32_t>> progs = {
        {}, {wpps(3300, 11000, 3000)}, {wpps(3300, 11000, 5000)}, {wpps(3300, 16000, 3000)}, {wpps(3300, 21000, 3000)}, {wpps(5000, 21000, 5000)},
        {wpps(3300, 11000, 3000), wpps(3300, 21000, 5000)}, {wpps(5000, 11000, 5000), wpps(5000, 21000, 5000)}, {wpps(3300, 11000, 2000)}};
    const std::array<std::uint8_t, 7> pdps{0, 15, 27, 45, 60, 65, 100};
    const std::array<std::uint8_t, 6> heards{0, 0x20, 0x30, 0x31, 0x32, 0x33};
    std::string out;
    char line[160];
    for (const auto& fx : fixed)
        for (const auto& pp : progs) {
            std::vector<std::uint32_t> w = fx;
            w.insert(w.end(), pp.begin(), pp.end());
            if (w.size() > 7) continue;
            std::array<std::uint8_t, 28> p{};
            for (std::size_t n = 0; n < w.size(); ++n) for (int b = 0; b < 4; ++b) p[4 * n + b] = std::uint8_t(w[n] >> (8 * b));
            pd::SourceCaps c;
            pd::decode_source_caps(c, std::uint16_t(0x01A1 | w.size() << 12), std::span<const std::uint8_t>(p.data(), 4 * w.size()), 1);
            std::string words;
            for (std::size_t n = 0; n < w.size(); ++n) { std::snprintf(line, sizeof line, "%s%08X", n ? "," : "", unsigned(w[n])); words += line; }
            for (const std::uint8_t pdp : pdps)
                for (const bool c5 : {false, true})
                    for (const std::uint8_t h : heards) {
                        CapsIn in{&c, nullptr, pdp, 0, c5};
                        if (h) in.rev = rev(h >> 4, h & 15);
                        const CapsRules r = caps_rules(in);
                        std::snprintf(line, sizeof line, "\t%u\t%d\t%u\t%d\t%u\t%u\t%d\t%u\t%u\t%d\n", unsigned(pdp), int(c5), unsigned(h),
                                      int(r.f[0].bits), unsigned(r.f[0].a), unsigned(r.f[0].b), int(r.f[2].bits), unsigned(r.f[2].a),
                                      unsigned(r.f[2].b), int(r.f[2].skip == Skip::NoPps));
                        out += words + line;
                    }
        }
    if (std::getenv("K2_WRITE_CAPS_FIXTURE")) { FILE* f = std::fopen(path.c_str(), "wb"); CHECK_COND(f); if (f) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); } return; }
    FILE* f = std::fopen(path.c_str(), "rb");
    CHECK_COND(f);
    std::string have;
    if (f) { char buf[4096]; std::size_t n; while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) have.append(buf, n); std::fclose(f); }
    CHECK_COND(have == out);   // a rule moved: rewrite the fixture (K2_WRITE_CAPS_FIXTURE=1); k2proto.js pdSpecCapsRules follows
}

void caps_rules_bench() {
    // UGREEN X865 (2026-11-28 list, SCEDB PDP 65 W): fixed 5/9/15/20 V 3 A, PPS 5-11 V and 5-21 V 3 A, SPR AVS 0xE004B12C.
    const auto ug = spr({wf(5000, 3000, 1u << 26), wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000),
                         wpps(5000, 21000, 3000), 0xE004B12Cu});
    CapsRules r = caps_rules({&ug, nullptr, 65, 0, false});
    CHECK_EQ(int(r.pdp_w), 65);
    check_find(r.f[0], 0, 0, 0);
    check_find(r.f[1], 0, 0, 0);
    check_find(r.f[2], 32, 5, 9);     // 60 < PDP < 100 W: the 20 V Prog only; 5-21 V 3 A is inside 3 A .. 3.25 A without a 5 A cable
    // Anker IQ3 60 W: fixed 5/9/15/20 V 3 A, PPS 3.3-16 V 3 A.
    const auto iq3 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(3300, 16000, 3000)});
    r = caps_rules({&iq3, nullptr, 0, 0, false});
    CHECK_EQ(int(r.pdp_w), 60);
    check_find(r.f[0], 0, 0, 0);
    CHECK_EQ(int(r.f[1].skip), int(Skip::NoAvs));
    check_find(r.f[2], 1 | 256, 5, 15);   // at 60 W only the 20 V Prog: the 15 V one is barred, the 20 V one missing
    // A PPS current: 20 V Prog at 65 W with a 5 A cable is RoundDown(65 / 20) = 3.25 A exactly.
    const auto p65 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wpps(5000, 21000, 3000)});
    check_find(caps_rules({&p65, nullptr, 0, 0, true}).f[2], 2, 5, 65);
    check_find(caps_rules({&p65, nullptr, 0, 0, false}).f[2], 0, 0, 0);
    // 30 W: 9 V Prog at least 3 A, above only with a 5 A cable; 15 V Prog RoundDown(30 / 15) = 2 A.
    const auto p30 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 2000), wpps(5000, 11000, 3300), wpps(5000, 16000, 2000)});
    check_find(caps_rules({&p30, nullptr, 0, 0, false}).f[2], 2, 4, 60);
    check_find(caps_rules({&p30, nullptr, 0, 0, true}).f[2], 0, 0, 0);
}

void caps_rules_fixed_set() {
    // Table 3.3 (Max PDP 80 W from the SCEDB, Present PDP lower): each row passes.
    const auto t65 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wsavs(3000, 3250)});
    const auto t40 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 2670), wf(20000, 2000), wsavs(2670, 2000)});
    const auto t20 = spr({wf(5000, 3000), wf(9000, 2220), wf(15000, 1330), wf(20000, 1000), wsavs(1330, 1000)});
    const auto t15 = spr({wf(5000, 3000), wf(9000, 1670), wf(15000, 1000), wf(20000, 750), wsavs(1000, 750)});
    for (const auto* c : {&t65, &t40, &t20, &t15}) {
        const CapsRules r = caps_rules({c, nullptr, 80, 0, true});
        check_find(r.f[0], 0, 0, 0);
        check_find(r.f[1], 0, 0, 0);
    }
    // Max PDP 40 W, Present 20 W: no 20 V, the AVS stops at 15 V.
    const auto m40 = spr({wf(5000, 3000), wf(9000, 2220), wf(15000, 1330), wsavs(1330, 0)});
    CapsRules r = caps_rules({&m40, nullptr, 40, 0, false});
    check_find(r.f[0], 0, 0, 0);
    check_find(r.f[1], 0, 0, 0);
    // ... and a 20 V fixed or a 20 V AVS there is not allowed.
    const auto m40b = spr({wf(5000, 3000), wf(9000, 2220), wf(15000, 1330), wf(20000, 1000), wsavs(1330, 1000)});
    r = caps_rules({&m40b, nullptr, 40, 0, false});
    check_find(r.f[0], 4, 4, 20);
    check_find(r.f[1], 2, 5, 15);
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 2))), int(Verdict::Fail));   // a Table 3.1 voltage stays a fail
    // 45 W (SCEDB) with a 20 V fixed PDO: Table 3.1 "-", a fail on R3.2.
    const auto w45 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 2250)});
    r = caps_rules({&w45, nullptr, 45, 0, false});
    check_find(r.f[0], 4, 4, 20);
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 2))), int(Verdict::Fail));
    // A current under min(3 A, Present PDP / V): 15 V 2 A beside 20 V 3.25 A.
    const auto low = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 2000), wf(20000, 3250)});
    check_find(caps_rules({&low, nullptr, 0, 0, false}).f[0], 2, 3, 60);
    // A voltage the SCEDB PDP requires is missing (65 W, no 20 V); a missing one names no PDO and comes first.
    const auto miss = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000)});
    check_find(caps_rules({&miss, nullptr, 65, 0, false}).f[0], 1, 0, 20);
    check_find(caps_rules({&miss, nullptr, 0, 0, false}).f[0], 0, 0, 0);   // from the caps: 45 W, complete
    const auto m45 = spr({wf(5000, 3000), wf(9000, 3000), wf(20000, 2250)});
    check_find(caps_rules({&m45, nullptr, 0, 0, false}).f[0], 1 | 4, 0, 15);
    // At a Present PDP up to 15 W only 5 V is required (Table 3.2 note 3); an optional 7 V up to the top required voltage is allowed.
    const auto p15 = spr({wf(5000, 3000)});
    check_find(caps_rules({&p15, nullptr, 45, 0, false}).f[0], 0, 0, 0);
    const auto opt = spr({wf(5000, 3000), wf(7000, 3000), wf(9000, 3000)});
    check_find(caps_rules({&opt, nullptr, 0, 0, false}).f[0], 0, 0, 0);
    // The SPR AVS without a 15 V fixed PDO, and its 9-15 V current against that PDO.
    const auto a1 = spr({wf(5000, 3000), wf(9000, 3000), wf(20000, 3000), wsavs(3000, 3000)});
    check_find(caps_rules({&a1, nullptr, 0, 0, false}).f[1], 1, 4, 0);
    const auto a2 = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wsavs(2000, 3000)});
    check_find(caps_rules({&a2, nullptr, 0, 0, false}).f[1], 4, 5, 60);
}

void caps_rules_epr() {
    // A 140 W EPR charger: 5/9/12/15 V 3 A, 20 V 5 A, PPS 5-11 V and 5-21 V 5 A; EPR 28 V 5 A, EPR AVS 15-28 V 140 W. SCEDB 100 / 140 W.
    const std::uint32_t k5 = wf(5000, 3000, 1u << 23);   // EPR Capable
    const auto s = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wpps(5000, 21000, 5000)});
    const auto e = epr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wpps(5000, 21000, 5000),
                        wf(28000, 5000), weavs(15000, 28000, 140)});
    CapsRules r = caps_rules({&s, &e, 100, 140, true});
    check_find(r.f[0], 8, 3, 12);     // no optional fixed voltage on an EPR source (3.2.5.1 item 5): out of spec, a note
    CHECK_EQ(int(r.f[1].skip), int(Skip::NoAvs));
    check_find(r.f[2], 32, 6, 9);
    check_find(r.f[3], 0, 0, 0);
    // The live list in EPR mode serves as the EPR list.
    check_find(caps_rules({&e, nullptr, 0, 0, true}).f[3], 0, 0, 0);
    // An EPR source in SPR mode may offer 20 V under 5 A (3.2.5.3 item 3); in EPR mode at 100 W and up it offers 5 A.
    const auto s3 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000)});
    const auto e3 = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), 0, 0, 0, wf(28000, 5000), weavs(15000, 28000, 140)});
    r = caps_rules({&s3, &e3, 0, 0, true});
    check_find(r.f[0], 0, 0, 0);
    check_find(r.f[3], 2, 4, 100);
    // A PPS source keeps the 20 V Prog in EPR mode.
    const auto e4 = epr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), 0,
                         wf(28000, 5000), weavs(15000, 28000, 140)});
    check_find(caps_rules({&s, &e4, 100, 140, true}).f[3], 4, 0, 0);
    // The EPR AVS PDP against the top fixed PDO: 28 V 5 A wants at least 140 W; 28 V 4.64 A wants 130 W.
    const auto e5 = epr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wpps(5000, 21000, 5000),
                         wf(28000, 5000), weavs(15000, 28000, 100)});
    check_find(caps_rules({&s, &e5, 100, 140, true}).f[3], 8, 9, 140);
    const auto e6 = epr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wpps(5000, 21000, 5000),
                         wf(28000, 4640), weavs(15000, 28000, 130)});
    check_find(caps_rules({&s, &e6, 100, 130, true}).f[3], 0, 0, 0);
    // No caps: every family skipped as no data.
    CHECK_EQ(int(caps_rules({}).f[0].skip), int(Skip::NoData));
}

// USB PD R3.3: each caps rule fails from its own revision; R3.3 adds PPS-needs-AVS and relaxes Table 3.2 / 3.4 / 3.5 and 6.5.18.
void caps_rules_r33() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 26);
    CapsIn in;
    const auto with = [&in](const pd::SourceCaps& c, pd::Revision v, bool skedb = false, std::uint8_t pdp = 0, bool cable5 = false) {
        in = CapsIn{&c, nullptr, pdp, 0, cable5, v, skedb};
        return caps_rules(in);
    };
    // 65 W, PPS 3.3-21 V and no SPR AVS (3.2.5.2 item 2).
    const auto p65 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wpps(3300, 21000, 3250)});
    for (const pd::Revision v : {pd::Revision{}, rev(3, 1), rev(3, 2)}) CHECK_EQ(with(p65, v, true).f[2].bits, 0);   // the caps note's job
    CapsRules r = with(p65, rev(3, 3), true);
    check_find(r.f[2], 4, 0, 0);   // after the K2's SKEDB: a fail on R3.3, a note when judged against R3.2
    CHECK_COND(txt(caps_word(Check::PdpPps, 4)->text) == "no SPR AVS");
    CHECK_EQ(int(caps_verdict(r, 2, rev(3, 3))), int(Verdict::Fail));
    CHECK_EQ(caps_meas(r, 2, rev(3, 2)).hi, kCapsNote);
    CHECK_EQ(int(caps_verdict(r, 2, rev(3, 2))), int(Verdict::Unverified));
    r = with(p65, rev(3, 3), false);
    check_find(r.f[2], 8, 0, 0);   // before it the AVS may be deferred (3.2.4 item 3a): a note at every revision
    CHECK_COND(txt(caps_word(Check::PdpPps, 8)->text) == "no AVS yet");
    CHECK_EQ(caps_soft(Check::PdpPps), 8 | 32 | 512);
    CHECK_EQ(caps_meas(r, 2, rev(3, 3)).hi, 8 | 32 | 512);
    CHECK_EQ(int(caps_verdict(r, 2, rev(3, 3))), int(Verdict::Unverified));
    // A judged R3.2 bit beside it still fails on R3.2 (4 | 2: the R3.3 bit is a note there, the R3.2 one is not).
    r.f[2].bits = 2 | 4;
    CHECK_EQ(int(caps_verdict(r, 2, rev(3, 2))), int(Verdict::Fail));
    r.f[2].bits = 4;
    CHECK_EQ(int(caps_verdict(r, 2, rev(4, 0))), int(Verdict::Fail));
    // With the SPR AVS APDO: nothing.
    const auto a65 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wsavs(3000, 3250), wpps(3300, 21000, 3250)});
    CHECK_EQ(with(a65, rev(3, 3), true).f[2].bits, 0);
    // The 100 W charger's 9 V Prog: Table 3.4 bars it on R3.2; R3.3 Table 3.5 allows it on a port whose Guaranteed PDP is lower.
    const auto sbs = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000), wpps(5000, 11000, 5000), wsavs(3000, 3000)});
    CHECK_EQ(with(sbs, rev(3, 2)).f[2].bits, 32 | 256);   // and no 20 V Prog (Table 3.4)
    CHECK_EQ(with(sbs, rev(3, 3)).f[2].bits, 256);   // the 9 V Prog allowed; the 20 V Prog both tables list is missing
    CHECK_EQ(with(sbs, pd::Revision{}).f[2].bits, 32 | 256);   // no Revision: the strict set (a note anyway)
    // 45 W with a 9 V Prog: R3.3 moved the row to 27 < x <= 45 W.
    const auto p45 = spr({k5, wf(9000, 3000), wf(15000, 3000), wsavs(3000, 0), wpps(5000, 11000, 3000)});
    CHECK_EQ(with(p45, rev(3, 2)).f[2].bits, 32 | 256);   // and no 15 V Prog (Table 3.4: 45 W)
    CHECK_EQ(with(p45, rev(3, 3)).f[2].bits, 256);   // allowed; the 15 V Prog both R3.3 tables list at 27-45 W is missing
    // Table 3.2 note 4 (R3.3): at a Present PDP of 15-27 W the 15 V fixed PDO is required of an EPS only.
    const auto m45 = spr({k5, wf(9000, 2220)});
    CHECK_EQ(with(m45, rev(3, 2), false, 45).f[0].bits, 1);
    CHECK_EQ(with(m45, rev(3, 3), false, 45).f[0].bits, 0);
    // R3.3 Table 3.2: a >45 W non-EPS source throttled to <= 27 W Present PDP may omit 20 V fixed and advertise 15 V SPR AVS.
    const auto t65 = spr({k5, wf(9000, 3000), wf(15000, 1800), wsavs(1800, 0)});
    check_find(with(t65, rev(3, 2), false, 65).f[1], 2, 4, 20);
    check_find(with(t65, rev(3, 3), false, 65).f[1], 0, 0, 0);
    CHECK_EQ(with(t65, rev(3, 3), false, 65).f[0].bits, 0);
    // Advertising 20 V SPR AVS without 20 V fixed at <= 27 W still fails on R3.3 (wants 15 V max).
    const auto t65_bad = spr({k5, wf(9000, 3000), wf(15000, 1800), wsavs(1800, 1350)});
    check_find(with(t65_bad, rev(3, 3), false, 65).f[1], 2, 4, 15);
    // R3.3 Table 3.4 note 1: the PPS current from the Reported PDP (65 W of fixed PDOs, 67 W SCEDB, 5 A cable): either basis passes.
    const auto r65 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wsavs(3000, 3250), wpps(3300, 21000, 3250)});
    check_find(with(r65, rev(3, 2), true, 67, true).f[2], 2, 6, 67);
    CHECK_EQ(with(r65, rev(3, 3), true, 67, true).f[2].bits, 0);
    // R3.3 Table 3.5's dividing rows: a managed 40 W port at a Present PDP of 20 W, 9 V Prog at Reported PDP / 9 (19 W: 2.1 A).
    const auto g45 = spr({k5, wf(9000, 2220), wsavs(0, 0), wpps(5000, 11000, 2200)});
    CHECK_EQ(with(g45, rev(3, 2), false, 40).f[2].bits, 2 | 256);   // Table 3.4: at least 3 A at 27-45 W, and the 15 V Prog
    CHECK_EQ(with(g45, rev(3, 3), false, 40).f[2].bits, 256);   // the current passes; no 15 V Prog (20 W / 15 V: 1.33 A, not barred)
    // An optional 12 V on an EPR-capable source (R3.1 10.2.3.1, R3.2 3.2.5.1 item 5): a note below R3.2, a fail from it.
    const auto e12 = spr({wf(5000, 3000, 1u << 23), wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000)});
    r = with(e12, rev(3, 1));
    check_find(r.f[0], 8, 3, 12);
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 1))), int(Verdict::Unverified));
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 3))), int(Verdict::Unverified));   // out of spec at every revision: a note
}

// R3.3 6.5.18: an EPR source with no EPR object (20 V only, 3.2.5.3) needs no padding and no EPR AVS; with an EPR PDO the AVS stays due.
void pdo_order_epr_r33() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 23);
    const auto bare = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000)});
    CHECK_EQ(pdo_order(bare).bits, kOrdEpr);
    CHECK_EQ(pdo_order(bare, nullptr, true).bits, 0);
    const auto no_avs = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), 0, 0, 0, wf(28000, 5000)});
    CHECK_EQ(pdo_order(no_avs, nullptr, true).bits, kOrdEpr);
    CHECK_COND(rev_at_least(rev(3, 3), 0x33) && rev_at_least(rev(4, 0), 0x33) && !rev_at_least(rev(3, 2), 0x33) &&
               !rev_at_least(pd::Revision{}, 0x32));
}

// A charger whose every offer stops at 3 A on a cable that cannot carry 5 A (no e-marker read, or one that says 3 A): its PDP is 100 W, but
// the Present PDP on a 3 A cable is 60 W (USB PD R3.2 3.2.2 item 2a, 3.2.3 item 4a), so the 20 V 5 A and the EPR AVS wants are not due. Only
// a 5 A cable (cable5) brings them back. "No e-marker" and "3 A e-marker" both reach caps_rules as cable5 = false. The 9 V Prog bar (Table 3.4, keyed on the Max PDP) is the revision's, not the cable's.
void caps_rules_cable3a() {
    const std::uint32_t k5 = wf(5000, 3000, 1u << 23);
    const auto s = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000), wpps(5000, 21000, 3000)});
    // The EPR list as a source on a 3 A cable can send it: the SPR objects, zero fill to 7, a 28 V at 3 A and an EPR AVS of 100 W.
    const auto e = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000), wpps(5000, 21000, 3000), 0,
                        wf(28000, 3000), weavs(15000, 28000, 100)});
    CapsIn in{&s, &e, 100, 0, false, rev(3, 2), true};
    for (const bool c5 : {false, true}) {
        in.cable5 = c5;
        const CapsRules r = caps_rules(in);
        CHECK_EQ(int(r.pdp_w), 100);
        // 9 V Prog out of spec either way (the revision's rule); the 20 V Prog's 5 A only on a 5 A cable, and the lowest bit (the fail) names its APDO
        if (c5) check_find(r.f[2], 32 | 2 | 128, 6, 100);   // and the 9 V Prog at 3 A, which R3.0 / R3.1 wanted at the cable's 5 A
        else check_find(r.f[2], 32, 5, 9);
        if (c5) check_find(r.f[3], 2 | 8, 4, 100);                      // 20 V fixed wants 5 A; the AVS PDP over the 3 A top fixed (28 V 3 A = 84 W)
        else check_find(r.f[3], 0, 0, 0);
        CHECK_EQ(int(caps_verdict(r, 3, rev(3, 2))), int(c5 ? Verdict::Fail : Verdict::Pass));
    }
    // An offer above 3 A somewhere (a PPS Prog at 5 A) means the source saw a 5 A cable: the 20 V 3 A fails with no ceiling.
    const auto s5 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000), wpps(5000, 21000, 5000)});
    const auto e5 = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000), wpps(5000, 21000, 5000), 0,
                         wf(28000, 5000), weavs(15000, 28000, 140)});
    in = CapsIn{&s5, &e5, 100, 0, false, rev(3, 2), true};
    check_find(caps_rules(in).f[3], 2, 4, 100);
    // An EPR 28 V at 5 A beside the 3 A SPR objects is not a 5 A cable's offer here: the EPR rows judge it, the ceiling stands.
    const auto e6 = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(5000, 11000, 3000), wpps(5000, 21000, 3000), 0,
                         wf(28000, 5000), weavs(15000, 28000, 140)});
    in = CapsIn{&s, &e6, 100, 0, false, rev(3, 2), true};
    check_find(caps_rules(in).f[3], 0, 0, 0);
}

// Gap 5: when a check's sel mask excludes a lower finding bit, hit() must ignore that bit so f.a/f.b latch from the selected bit
// rather than carrying stale PDO/value from the masked-out bit.
void caps_rules_masked_sel() {
    const std::uint32_t k5 = wf(5000, 3000);
    // PDO 3 = 12 V optional (bit 8, a=3, b=12); PDO 5 = 20 V 5 A over a 3 A presented cable (bit 32, a=5, b=100).
    // PDO 6 = 9 V PPS at 3 A (bit 32, a=6, b=9); PDO 7 = 20 V PPS at 5 A over 3 A cable (bit 64, a=7, b=100).
    const auto c = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 5000),
                        wpps(5000, 11000, 3000), wpps(5000, 21000, 5000)});
    CapsIn in{&c, nullptr, 100, 0, false, rev(3, 2), true};
    in.cable_id = 1;
    in.cable_ma = 3000;
    const CapsRules all = caps_rules(in);
    // The tool's runs (a cable chosen) name the fail at the claim: the over-cable PDOs, not the soft out-of-spec ones; lo keeps the bit.
    check_find(all.f[0], 8 | 32, 5, 100);
    check_find(all.f[2], 32 | 64, 7, 100);
    CHECK_EQ(caps_meas(all, 0, rev(3, 2)).lo >> kCapsNamedShift, 6);   // bit 32: index 5, + 1
    CHECK_EQ(caps_meas(all, 0, rev(3, 2)).lo & 0xFF, 100);
    CHECK_EQ(caps_named_bit(Check::PdpFixed, 8 | 32, caps_named_lo(32)), 32);
    CHECK_EQ(caps_named_bit(Check::PdpFixed, 8 | 32, 0), 8);   // a run stored before it: the lowest bit
    CHECK_EQ(caps_named_bit(Check::PdpFixed, 8, caps_named_lo(32)), 8);   // a bit not in the value: the lowest
    CHECK_EQ(caps_named_lo(1), 1 << kCapsNamedShift);
    CHECK_EQ(caps_named_lo(512), 10 << kCapsNamedShift);
    CHECK_COND(txt(caps_word(Check::PdpFixed, 8 | 32, caps_named_lo(32))->text) == "# over cable");
    // The charger test's Deep stage (no cable chosen) keeps the lowest bit's a / b and no flag: its card forms carry no lo.
    in.cable_id = 0;
    const CapsRules ct = caps_rules(in);
    check_find(ct.f[0], 8, 3, 12);
    CHECK_EQ(caps_meas(ct, 0, rev(3, 2)).lo >> kCapsNamedShift, 0);
    in.cable_id = 1;
    // An EPR list read in SPR mode (EPR_Get_Source_Cap) grants nothing: no fail over the 3 A cable, only the "EPR, 3A cable" note. The same
    // list live (EPR mode entered over it) fails.
    auto spr_epr = c, live = c;
    spr_epr.pdos[0].raw |= 1u << 23;
    live = spr_epr;
    live.epr = true;
    live.num_pdos = 8;
    live.pdos[7] = pd::decode_pdo(wf(28000, 5000));
    CapsIn epr = in;
    epr.caps = &spr_epr; epr.epr = &live;
    CHECK_EQ(caps_rules(epr).f[3].bits & (32 | 64), 32);
    epr.caps = &live; epr.epr = nullptr;
    CHECK_EQ(caps_rules(epr).f[3].bits & (32 | 64), 32 | 64);
    // Mask to R2.0 cable-limit bits only: f.a/f.b must name the over-cable PDOs (5 and 7, 100 = 5.0 A), not the masked R3.2 bits.
    in.sel = {32, 32, 64, 64};
    const CapsRules masked = caps_rules(in);
    check_find(masked.f[0], 32, 5, 100);
    check_find(masked.f[2], 64, 7, 100);
}

// Cable Off with no cable read on this attach (CapsIn::cable_unread): an offer over 3 A is the "# no e-marker" note, never "over cable",
// and no 3 A cable is assumed where it would fail an offer (the PPS upper bound); the EPR flag behind it says nothing.
void caps_rules_cable_unread() {
    const std::uint32_t k5 = wf(5000, 3000);
    // The 67 W charger with captive cables: 20 V 3.35 A, PPS 5-11 V 5 A.
    const auto c67 = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 3350), wpps(5000, 11000, 5000), wpps(5000, 21000, 3200)});
    CapsIn in{&c67, nullptr, 67, 0, false, rev(3, 1), true};
    in.cable_id = kCableOff;
    in.cable_unread = true;
    CapsRules r = caps_rules(in);
    CHECK_EQ(r.f[0].bits & (32 | 256), 256);
    CHECK_EQ(r.f[2].bits & (64 | 512), 512);
    for (const std::uint8_t h : {std::uint8_t(0), std::uint8_t(0x31), std::uint8_t(0x32), std::uint8_t(0x33)}) {
        CHECK_EQ(word_fail_bits(Check::PdpFixed, r.f[0].bits, h) & 256, 0);
        CHECK_EQ(word_fail_bits(Check::PdpPps, r.f[2].bits, h) & 512, 0);
    }
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 1))), int(Verdict::Unverified));
    CHECK_COND(txt(caps_word(Check::PdpFixed, 256)->text) == "cable not read");
    // the note names the cell, ahead of the soft out-of-spec findings (12 V, 9 V Prog): visible
    CHECK_EQ(caps_named_bit(Check::PdpFixed, r.f[0].bits, caps_meas(r, 0, rev(3, 1)).lo), 256);
    CHECK_EQ(caps_named_bit(Check::PdpPps, r.f[2].bits, caps_meas(r, 2, rev(3, 1)).lo), 512);
    CHECK_EQ(int(r.f[0].a), 5);
    // The same list with a 3 A cable read: the hard bits as before.
    in.cable_unread = false;
    in.cable_ma = 3000;
    r = caps_rules(in);
    CHECK_EQ(r.f[0].bits & (32 | 256), 32);
    CHECK_EQ(r.f[2].bits & (64 | 512), 64);
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 1))), int(Verdict::Fail));
    CHECK_EQ(caps_named_bit(Check::PdpFixed, r.f[0].bits, caps_meas(r, 0, rev(3, 1)).lo), 32);
    // The strip's list (65 W, PPS 5-11 V 5 A, no 20 V Prog) at R3.1: a fail at the claim names the cell ahead of the note.
    const auto s65 = spr({k5, wf(9000, 3000), wf(12000, 3000), wf(15000, 3000), wf(20000, 3250), wpps(5000, 11000, 5000)});
    CapsIn st{&s65, nullptr, 65, 0, false, rev(3, 1), true};
    st.cable_id = kCableOff;
    st.cable_unread = true;
    r = caps_rules(st);
    CHECK_EQ(r.f[2].bits, 32 | 256 | 512);
    CHECK_EQ(caps_named_bit(Check::PdpPps, r.f[2].bits, caps_meas(r, 2, rev(3, 1)).lo), 256);
    CHECK_EQ(int(r.f[2].b), 20);   // "no 20V Prog"
    CHECK_EQ(caps_named_bit(Check::PdpFixed, r.f[0].bits, caps_meas(r, 0, rev(3, 1)).lo), 256);   // 12 V out of spec + cable not read
    // A 15 V Prog at 3.3 A on a 50 W PDP (Table 3.4: at least 3 A, more with a 5 A cable, at most PDP / V): a read 3 A cable fails it
    // ("needs 3A"), a cable not read does not (the source saw the cable): the note says it is over 3 A.
    const auto c50 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 2500), wpps(5000, 16000, 3300)});
    CapsIn p{&c50, nullptr, 50, 0, false, rev(3, 2), true};
    p.cable_id = kCableOff;
    p.cable_ma = 3000;
    CHECK_EQ(caps_rules(p).f[2].bits & (2 | 64 | 512), 2 | 64);
    p.cable_unread = true;
    CHECK_EQ(caps_rules(p).f[2].bits & (2 | 64 | 512), 512);
    // EPR Capable behind a cable not read: no "EPR, 3A cable" note (the source saw the real cable).
    const auto ce = spr({wf(5000, 3000, 1u << 23), wf(9000, 3000), wf(15000, 3000), wf(20000, 5000)});
    const auto ee = epr({wf(5000, 3000, 1u << 23), wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), 0, 0, 0, wf(28000, 5000)});
    CapsIn e{&ce, &ee, 100, 140, false, rev(3, 2), true};
    e.cable_id = kCableOff;
    e.cable_unread = true;
    r = caps_rules(e);
    CHECK_EQ(r.f[3].bits & 32, 0);
    CHECK_EQ(r.f[3].bits & 256, 256);
    CHECK_EQ(r.f[0].bits & 256, 256);
    // The session's cable state: Off / refused with 0 / 0 is unread, a read or assumed 3 A is not.
    CHECK_COND((Cable{kCableOff, 0, 0}).unread());
    CHECK_COND((Cable{kCableRefused, 0, 0}).unread());
    CHECK_COND(!(Cable{kCableOff, 5000, 20000}).unread());
    CHECK_COND(!(Cable{kCable3A, 0, 0}).unread());
    // End to end on the 67 W captive list (engine.cpp feeds CapsIn from the session's Cable): no cable read is the note, a read
    // 3 A e-marker under Off and the 3 A pick (assumed 3 A / 20 V) keep the "over cable" fail.
    struct Case { Cable cable; bool fail; };
    for (const Case &k : {Case{{kCableOff, 0, 0}, false}, Case{{kCableRefused, 0, 0}, false}, Case{{kCableOff, 3000, 20000}, true},
                          Case{{kCable3A, 3000, 20000}, true}}) {
        CapsIn ci{&c67, nullptr, 67, 0, false, rev(3, 1), true};
        ci.cable_id = k.cable.id;
        ci.cable_ma = k.cable.max_ma;
        ci.cable_unread = k.cable.unread();
        const CapsRules cr = caps_rules(ci);
        CHECK_EQ(cr.f[0].bits & (32 | 256), k.fail ? 32 : 256);
        CHECK_EQ(cr.f[2].bits & (64 | 512), k.fail ? 64 : 512);
        CHECK_EQ(int(caps_verdict(cr, 0, rev(3, 1))), int(k.fail ? Verdict::Fail : Verdict::Unverified));
    }
}

// The charger never asked the presented cable (CapsIn::cable_unasked, user 2026-12-29): a caution for one that is EPR capable, over 60 W
// or offers more than 3 A, nothing for a simple one. A note at every revision, and it names a cell whatever else that cell holds.
void caps_rules_cable_unasked() {
    const std::uint32_t k5 = wf(5000, 3000), e5 = wf(5000, 3000, 1u << 23);
    const auto run = [](const pd::SourceCaps& c, std::uint8_t w, bool unasked = true, pd::Revision rv = rev(3, 2)) {
        CapsIn in{&c, nullptr, w, 0, false, rv, true};
        in.cable_id = kCableRefused;
        in.cable_unread = true;
        in.cable_unasked = unasked;
        return caps_rules(in);
    };
    const auto asked = [](const CapsRules& r) { return (r.f[0].bits & kCapsUnasked ? 1 : 0) | (r.f[3].bits & kCapsUnasked ? 2 : 0); };
    const auto s60 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000), wpps(3300, 21000, 3000)});   // 21 V 3 A of PPS is no 63 W
    CHECK_EQ(asked(run(s60, 60)), 0);
    CHECK_EQ(asked(run(s60, 0)), 0);       // no SCEDB: 60 W by its PDOs
    CHECK_EQ(asked(run(s60, 65)), 1);      // over 60 W by its SCEDB
    const auto s45 = spr({k5, wf(9000, 3000), wf(15000, 3000), wpps(3300, 11000, 4050)});
    CHECK_EQ(asked(run(s45, 45)), 1);      // a PPS offer above 3 A
    const auto s20 = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3250)});
    CHECK_EQ(asked(run(s20, 65)), 1);
    const auto ep = spr({e5, wf(9000, 3000), wf(15000, 3000), wf(20000, 3000)});
    CHECK_EQ(asked(run(ep, 60)), 1);       // EPR capable
    CHECK_EQ(asked(run(ep, 60, false)), 0);
    CHECK_EQ(asked(run(s20, 65, false)), 0);
    for (const pd::Revision rv : {rev(2, 0), rev(3, 0), rev(3, 1), rev(3, 2), rev(3, 3), pd::Revision{}}) {
        const CapsRules r = run(s20, 65, true, rv), q = run(s20, 65, false, rv);
        for (std::size_t i = 0; i < kCapsChecks; ++i)   // never a fail, never a point
            CHECK_EQ(int(caps_verdict(r, i, rv) == Verdict::Fail), int(caps_verdict(q, i, rv) == Verdict::Fail));
        CHECK_EQ(int(caps_verdict(r, 0, rv)), int(Verdict::Unverified));
        CHECK_EQ(caps_named_bit(Check::PdpFixed, r.f[0].bits, caps_meas(r, 0, rv).lo), kCapsUnasked);   // ahead of "cable not read"
    }
    CHECK_COND(txt(caps_word(Check::PdpFixed, kCapsUnasked)->text) == "cable never asked");
    CHECK_COND(txt(caps_word(Check::PdpEpr, kCapsUnasked)->text) == "cable never asked");
    // A fixed set that fails keeps its fail; the caution takes the EPR row, which has nothing to judge without an EPR list.
    const auto bad = spr({k5, wf(15000, 3000), wf(20000, 3250)});   // no 9 V
    const CapsRules r = run(bad, 65);
    CHECK_EQ(int(caps_verdict(r, 0, rev(3, 2))), int(Verdict::Fail));
    CHECK_EQ(asked(r), 2);
    CHECK_EQ(int(r.f[3].skip), int(Skip::None));
    CHECK_EQ(int(caps_verdict(r, 3, rev(3, 2))), int(Verdict::Unverified));
}

// Each rule against the revision heard (docs/features/PD_SPEC_RULES.md): a fail from its first revision (to its last), a note below it, a note
// with no Revision answer; a pass when the list keeps the rule.
void caps_rules_by_revision() {
    const auto v = [](const CapsRules& r, std::size_t i, std::uint8_t h) { return int(caps_verdict(r, i, h ? rev(h >> 4, h & 15) : pd::Revision{})); };
    const int F = int(Verdict::Fail), N = int(Verdict::Unverified), P = int(Verdict::Pass);
    // Fixed over the PDP (R2.0 10.2.3): 9 V 3 A at an SCEDB PDP of 20 W; RoundUp(20 / 9) to 10 mA = 2.23 A passes, 2.24 A does not.
    const auto o20 = spr({wf(5000, 3000), wf(9000, 3000)});
    CapsRules r = caps_rules({&o20, nullptr, 20, 0, false});
    check_find(r.f[0], 64, 2, 45);
    CHECK_COND(txt(caps_word(Check::PdpFixed, 64)->text) == "# over PDP");
    CHECK_EQ(v(r, 0, 0x30), F); CHECK_EQ(v(r, 0, 0x32), F); CHECK_EQ(v(r, 0, 0), N);
    const auto e20 = spr({wf(5000, 3000), wf(9000, 2230)});
    CHECK_EQ(caps_rules({&e20, nullptr, 20, 0, false}).f[0].bits, 0);
    const auto x20 = spr({wf(5000, 3000), wf(9000, 2240)});
    CHECK_EQ(caps_rules({&x20, nullptr, 20, 0, false}).f[0].bits, 64);
    CHECK_EQ(caps_rules({&o20, nullptr, 0, 0, false}).f[0].bits, 0);   // no SCEDB: the PDOs' own PDP, never exceeded
    // More power than a higher fixed PDO (R3.2 3.2.1 item 2): 9 V 3 A (27 W) under 12 V 2 A (24 W); 12 V is an optional voltage (a note).
    const auto wn = spr({wf(5000, 3000), wf(9000, 3000), wf(12000, 2000), wf(15000, 3000), wf(20000, 3000)});
    r = caps_rules({&wn, nullptr, 60, 0, false});
    check_find(r.f[0], 8 | 128, 3, 12);
    CHECK_EQ(v(r, 0, 0x32), F); CHECK_EQ(v(r, 0, 0x31), N); CHECK_EQ(v(r, 0, 0), N);
    // A barred Prog before R3.2 (R3.0 / R3.1 10.2): RoundDown(PDP / V), at most the cable's. 65 W, 5 A cable: the 9 V Prog wants 5 A.
    const auto pw = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wpps(5000, 11000, 3000), wpps(5000, 21000, 3250)});
    r = caps_rules({&pw, nullptr, 65, 0, true});
    check_find(r.f[2], 32 | 128, 5, 9);
    CHECK_COND(txt(caps_word(Check::PdpPps, 128)->text) == "Prog want #");
    CHECK_EQ(v(r, 2, 0x30), F); CHECK_EQ(v(r, 2, 0x31), F); CHECK_EQ(v(r, 2, 0x32), N); CHECK_EQ(v(r, 2, 0), N);
    CHECK_EQ(caps_rules({&pw, nullptr, 65, 0, false}).f[2].bits, 32);   // no 5 A cable: 3 A is RoundDown capped at 3 A
    // A Prog the PDP's row lists is missing (R3.0 Table 10-7 .. R3.2 Table 3.4): 65 W with the 9 V Prog only.
    const auto np = spr({wf(5000, 3000), wf(9000, 3000), wf(15000, 3000), wf(20000, 3250), wpps(5000, 11000, 3000)});
    r = caps_rules({&np, nullptr, 65, 0, false});
    check_find(r.f[2], 32 | 256, 5, 9);
    CHECK_COND(txt(caps_word(Check::PdpPps, 256)->text) == "no # Prog");
    CHECK_EQ(v(r, 2, 0x30), F); CHECK_EQ(v(r, 2, 0x32), F); CHECK_EQ(v(r, 2, 0x33), F); CHECK_EQ(v(r, 2, 0), N);
    CapsIn in{&np, nullptr, 65, 0, false, rev(3, 3)};
    CHECK_EQ(caps_rules(in).f[2].bits, 8 | 256);   // R3.3: the 20 V Prog both Table 3.4 and 3.5 list; the 9 V one Table 3.5 allows
    CHECK_EQ(caps_rules({&pw, nullptr, 65, 0, false}).f[2].bits & 256, 0);   // with the 20 V Prog: none
    // An EPR level the Max PDP has no place for (R3.1 Table 10-9 note 4): 36 V on a 140 W port; fine at 160 W.
    const std::uint32_t k5 = wf(5000, 3000, 1u << 23);
    const auto s = spr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000)});
    const auto e36 = epr({k5, wf(9000, 3000), wf(15000, 3000), wf(20000, 5000), 0, 0, 0, wf(28000, 5000), wf(36000, 3890), weavs(15000, 36000, 140)});
    r = caps_rules({&s, &e36, 100, 140, true});
    check_find(r.f[3], 128, 9, 36);
    CHECK_COND(txt(caps_word(Check::PdpEpr, 128)->text) == "# EPR barred");
    CHECK_EQ(v(r, 3, 0x31), F); CHECK_EQ(v(r, 3, 0x30), N); CHECK_EQ(v(r, 3, 0), N);
    CHECK_EQ(caps_rules({&s, &e36, 100, 160, true}).f[3].bits, 0);
    CHECK_EQ(caps_rules({&s, &e36, 100, 0, true}).f[3].bits, 0);   // no SCEDB EPR PDP: not judged
    // The re-tags: needs # (R2.0) fails on an R3.0 source, # not allowed (R3.2) does not; the EPR rows are R3.1.
    r = CapsRules{};
    r.f[0].bits = 2;
    CHECK_EQ(v(r, 0, 0x30), F); CHECK_EQ(v(r, 0, 0), N);
    r.f[0].bits = 4;
    CHECK_EQ(v(r, 0, 0x31), N); CHECK_EQ(v(r, 0, 0x32), F);
    r.f[3].bits = 2;
    CHECK_EQ(v(r, 3, 0x30), N); CHECK_EQ(v(r, 3, 0x31), F);
    r.f[3].bits = 4;
    CHECK_EQ(v(r, 3, 0x31), N); CHECK_EQ(v(r, 3, 0x32), F);
    r.f[0].bits = 32;   // the cable: hard, a fail with no Revision too
    CHECK_EQ(v(r, 0, 0), F);
    r.f[0].bits = 0;
    CHECK_EQ(v(r, 0, 0x32), P);
    // A throttled port (Max PDP 65 W, Present 20 W): R3.2 Table 3.2 keeps 15 / 20 V due; before R3.2 the present PDP's set (5, 9 V).
    const auto th = spr({wf(5000, 3000), wf(9000, 2220)});
    in = CapsIn{&th, nullptr, 65, 0, false, rev(3, 1)};
    CHECK_EQ(caps_rules(in).f[0].bits, 0);
    in.rev = rev(3, 2);
    check_find(caps_rules(in).f[0], 1, 0, 15);
}

// The PDO order bits by revision (kOrdWords): R2.0 rules fail with no Revision answer too; the EPR layout is R3.1, AVS after PPS R3.2.
void pdo_order_by_revision() {
    const auto ov = [](std::int32_t bits, std::uint8_t h) { return int(word_verdict(Check::PdoOrder, bits, h)); };
    const int F = int(Verdict::Fail), N = int(Verdict::Unverified);
    const auto dup = spr({wf(5000, 3000), wf(9000, 3000), wf(9000, 2000)});
    const Order o = pdo_order(dup);
    CHECK_EQ(o.bits, kOrdDup);
    CHECK_EQ(int(order_verdict(o, pd::Revision{})), F);   // R2.0 6.4.1: a Shall of every revision
    CHECK_EQ(int(order_verdict(o, rev(3, 1))), F);
    CHECK_EQ(ov(kOrdEpr, 0), F); CHECK_EQ(ov(kOrdEpr, 0x30), N); CHECK_EQ(ov(kOrdEpr, 0x31), F);
    CHECK_EQ(ov(kOrdAvsPps, 0x31), N); CHECK_EQ(ov(kOrdAvsPps, 0x32), F);
    CHECK_EQ(ov(kOrdFirst | kOrdAvsPps, 0), F);
    CHECK_EQ(ov(0, 0x32), int(Verdict::Pass));
    CHECK_EQ(int(order_rev(kOrdEpr)), 0x31);
    CHECK_EQ(order_meas(Order{kOrdEpr | kOrdAvsPps, 9}, rev(3, 1)).hi, kOrdAvsPps);   // the bits that stay a note
}

// The fail mask of every word check at every revision heard, with and without kCapsNoSce, locked to
// tests/fixtures/pdspec/word_verdicts.tsv: k2proto.js pdSpecWordFails and tools/pdspec_blob.py word_fail_bits read the same lines.
// Line: check (0 = PdoOrder, 1 = PdpFixed .. 4 = PdpEpr), claimed revision code, no-SCE flag, legacy header claim, fail mask over every bit.
void word_verdict_fixture() {
    std::string path = __FILE__;
    path = path.substr(0, path.rfind('/')) + "/fixtures/pdspec/word_verdicts.tsv";
    std::string out;
    const std::array<std::uint8_t, 7> heards{0, 0x20, 0x30, 0x31, 0x32, 0x33, 0x40};
    for (std::size_t i = 0; i <= kCapsChecks; ++i) {
        const Check c = i ? Check(std::size_t(Check::PdpFixed) + i - 1) : Check::PdoOrder;
        std::int32_t all = 0;
        if (i) { for (const CapsWord& w : kCapsWords) if (w.check == c) all |= w.bit; }
        else { for (const OrdWord& w : kOrdWords) all |= w.bit; }
        for (const std::uint8_t h : heards)
            for (const int nosce : {0, 1})
            for (const int legacy : {0, 1}) {
                if (nosce && !i) continue;
                const std::int32_t bits = nosce ? all : all & ~kCapsNoSce;
                const std::int32_t m = word_fail_bits(c, bits, h, legacy);
                out += std::to_string(i) + "\t" + std::to_string(h) + "\t" + std::to_string(nosce) + "\t" + std::to_string(legacy) + "\t" + std::to_string(m) + "\n";
                if (legacy) { CHECK_EQ(m & ~word_fail_bits(c, bits, h), 0); continue; }   // a legacy claim only softens
                // One bit at a time judges the same (no bit depends on another but the no-SCE flag).
                for (std::int32_t b = 1; b <= all; b <<= 1)
                    if ((bits & b) && b != kCapsNoSce) CHECK_EQ(word_fail_bits(c, b | (nosce ? kCapsNoSce : 0), h), m & b);
                // The engine's own cell agrees (caps_meas / order_meas hi).
                if (i && !nosce) {
                    for (std::int32_t b = 1; b <= all; b <<= 1) {
                        if (!(bits & b)) continue;
                        CapsRules r;
                        r.f[i - 1].bits = b;
                        CHECK_EQ(int(caps_verdict(r, i - 1, h ? rev(h >> 4, h & 15) : pd::Revision{})), int(word_verdict(c, b, h)));
                    }
                }
            }
    }
    if (std::getenv("K2_WRITE_CAPS_FIXTURE")) { FILE* f = std::fopen(path.c_str(), "wb"); CHECK_COND(f); if (f) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); } return; }
    FILE* f = std::fopen(path.c_str(), "rb");
    CHECK_COND(f);
    std::string have;
    if (f) { char buf[4096]; std::size_t n; while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) have.append(buf, n); std::fclose(f); }
    CHECK_COND(have == out);   // a rule moved: rewrite the fixture (K2_WRITE_CAPS_FIXTURE=1) and the Python / JS twins follow
}

// The header is a claim too (2.0 claims R2.0, 3.x R3.0); the Revision answer raises it (docs/features/PD_SPEC_RULES.md "The claim").
void claim_from_header() {
    CHECK_EQ(int(header_claim(1)), 0x20); CHECK_EQ(int(header_claim(2)), 0x30); CHECK_EQ(int(header_claim(0)), 0);
    Claim c = claim_of(0x32, 0x30, 0x32);
    CHECK_EQ(int(c.code), 0x32); CHECK_COND(c.from == ClaimFrom::Revision); CHECK_COND(!c.legacy); CHECK_COND(!c.disagree());
    CHECK_COND(claim_of(0x31, 0x20, 0x31).disagree());   // a 2.0 header with a Revision answer: the answer, said so
    c = claim_of(0, 0x30, 0x30);
    CHECK_EQ(int(c.code), 0x30); CHECK_COND(c.from == ClaimFrom::Header); CHECK_COND(!c.legacy);
    c = claim_of(0, 0, 0x30);
    CHECK_COND(c.from == ClaimFrom::Header); CHECK_COND(c.legacy);   // stored before the claim
    c = claim_of(0, 0, 0);
    CHECK_COND(c.from == ClaimFrom::None); CHECK_EQ(int(c.code), 0);
    CHECK_EQ(int(claim_rev(rev(3, 2), 0x30).rev_minor), 2);
    const pd::Revision h = claim_rev(pd::Revision{}, 0x30);
    CHECK_COND(h.valid && h.rev_major == 3 && h.rev_minor == 0);
    CHECK_COND(!claim_rev(pd::Revision{}, 0).valid);
    // The order cell keeps the header's claim in lo and judges at it: the EPR layout (R3.1) is a note on a header-only claim.
    Order o;
    o.bits = kOrdEpr | kOrdVolt;
    const Meas m = order_meas(o, pd::Revision{}, 0x30);
    CHECK_EQ(m.lo, 0x30); CHECK_EQ(int(m.b), 0); CHECK_EQ(m.hi, kOrdEpr);
    CHECK_EQ(order_meas(o, pd::Revision{}).hi, 0);   // nothing known: the old fallback (R3.1) stands
    // An EPR list raises the claim to R3.1: lo keeps the header's claim | kClaimEpr, and the EPR layout fails there.
    const Meas me = order_meas(o, pd::Revision{}, 0x30, true);
    CHECK_EQ(me.lo, 0x130); CHECK_EQ(me.hi, 0);
    c = claim_of(0, me.lo, 0);
    CHECK_EQ(int(c.code), 0x31); CHECK_COND(c.from == ClaimFrom::Epr); CHECK_EQ(int(c.header), 0x30); CHECK_COND(!c.legacy);
    c = claim_of(0x30, 0x30, 0x30, true);   // an R3.0 answer with an EPR check measured
    CHECK_EQ(int(c.code), 0x31); CHECK_COND(c.from == ClaimFrom::Epr); CHECK_EQ(int(c.answer), 0x30);
    CHECK_EQ(int(claim_of(0x32, 0x130, 0).code), 0x32);   // an answer above R3.1 stands
    CHECK_EQ(int(claim_of(0, -50, 0x32).code), 0x30);       // a lo that is no claim: the byte decides (legacy)
    const pd::Revision re = claim_rev(pd::Revision{}, 0x30, true);
    CHECK_COND(re.valid && re.rev_major == 3 && re.rev_minor == 1);
    CHECK_EQ(int(claim_rev(rev(3, 2), 0x30, true).rev_minor), 2);
    // R3.0 V1.1: a Prog's current "3 A or PDP / V" passes a claim of R3.0; from R3.1 V2.0's RoundDown(PDP / V) alone.
    const auto p20 = spr({wf(5000, 3000), wf(9000, 2220), wpps(3300, 11000, 3000)});
    CapsIn in{&p20, nullptr, 20, 0, false, rev(3, 1)};
    CHECK_EQ(caps_rules(in).f[2].bits, 2);
    in.rev = rev(3, 0);
    CHECK_EQ(caps_rules(in).f[2].bits, 0);
    in.rev = claim_rev(pd::Revision{}, 0x30);
    CHECK_EQ(caps_rules(in).f[2].bits, 0);
    // A stored header-only run's strict bits (claim_loose) stay notes at the header claim; a new run's fail.
    CHECK_EQ(word_fail_bits(Check::PdpPps, 2, 0x30, true), 0);
    CHECK_EQ(word_fail_bits(Check::PdpPps, 2, 0x30), 2);
    CHECK_EQ(word_fail_bits(Check::PdpFixed, 2 | 1, 0x30, true), 2);
    // R3.3 Table 3.5 note 1: no Prog under 1 A at the Reported PDP is due (a 100 W port at 15 W: no 20 V Prog).
    const auto t15 = spr({wf(5000, 3000), wf(9000, 1670), wsavs(0, 0), wpps(3300, 11000, 1650)});
    in = CapsIn{&t15, nullptr, 100, 0, false, rev(3, 3)};
    CHECK_EQ(caps_rules(in).f[2].bits & 256, 0);
    in.rev = rev(3, 2);
    CHECK_EQ(caps_rules(in).f[2].bits & 256, 256);
}

int main() {
    claim_from_header();
    caps_split_fixture();
    word_verdict_fixture();
    caps_lists_fixture();
    caps_rules_by_revision();
    pdo_order_by_revision();
    caps_rules_cable3a();
    caps_rules_masked_sel();
    caps_rules_cable_unread();
    caps_rules_cable_unasked();
    walk_covers_every_ordered_pair_once();
    walk_of_four_levels();
    levels_of_a_typical_list();
    levels_unsorted_and_capped();
    epr_needs_the_proof_and_the_ceiling();
    epr_ka_level_from_the_epr_list();
    windows_of_a_list();
    full_sweep_up_then_down();
    a_step_that_does_not_fit_ends_on_the_rest();
    slams_are_two_moves();
    twenty_mv_zones();
    phone_zones();
    zones_join();
    sub_five_last();
    avs_steps();
    family_moves();
    epr_avs_window();
    pdo_order_sbs_avs_after_pps();
    pdo_order_findings();
    pdo_order_epr();
    caps_rules_sbs();
    caps_rules_r33();
    pdo_order_epr_r33();
    caps_rules_bench();
    caps_rules_fixed_set();
    caps_rules_epr();
    return test_report("test_pdspec_plan");
}
