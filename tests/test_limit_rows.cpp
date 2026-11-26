// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Limit editor's model (k2/ui/limit_rows.hpp): badge rows, edit steps and the forged-offer summary.
#include <string>
#include <vector>

#include "k2/ui/limit_rows.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::limrows;

namespace {

constexpr std::uint32_t fixed(unsigned mv, unsigned ma) { return (mv / 50) << 10 | ma / 10; }
constexpr std::uint32_t pps(unsigned max_mv, unsigned min_mv, unsigned ma) {
    return 0xC0000000u | (max_mv / 100) << 17 | (min_mv / 100) << 8 | ma / 50;
}
constexpr std::uint32_t spr_avs(unsigned ma15, unsigned ma20) { return 0xE0000000u | ((ma15 / 10u) << 10) | (ma20 / 10u); }

// The bench charger of 2026-11-26: 5 / 9 / 12 / 15 V at 3 A, 20 V 5 A, PPS 3.3-11 V 5 A.
std::vector<pd::Pdo> caps100() {
    std::vector<pd::Pdo> p;
    for (std::uint32_t w : {fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                            pps(11000, 3300, 5000)})
        p.push_back(pd::decode_pdo(w));
    return p;
}

std::string cells(const Row &r) {   // "5V:3A:K 20V::O"
    std::string s;
    for (int i = 0; i < r.n; i++) {
        if (i) s += ' ';
        s += r.cells[i].label;
        s += ':';
        s += r.cells[i].cur;
        s += ':';
        s += "KOXDN"[static_cast<int>(r.cells[i].badge)];
    }
    return s;
}

std::string sum(const Offer &o, const Forged &f, bool peak) {
    char b[kSummaryMax + 1]{};
    return std::string(b, summary(o, f, peak, b));
}

void test_offer() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    CHECK_EQ(o.caps, true);
    CHECK_EQ(int(o.nfx), 5);
    CHECK_EQ(o.fx_mv[4], 20000u);
    CHECK_EQ(o.pps, true);
    CHECK_EQ(o.pps_lo, 3300u);
    CHECK_EQ(o.pps_hi, 11000u);
    CHECK_EQ(o.pps_ma, 5000u);
    CHECK_EQ(o.avs, false);
    const Offer d = offer_of({});
    CHECK_EQ(d.caps, false);
    CHECK_EQ(int(d.nfx), 5);
    CHECK_EQ(d.pps && d.avs, true);
}

// Hardware 2026-11-26: Fixed at 15 V ends the list before the 20 V object, so the PPS after it is not offered. The rows say so.
void test_fixed_cut_drops_pps() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    pd::LimConfig c{};
    c.fixed.max_mv = 15000;
    const Forged f = forge(p, c);
    CHECK_EQ(int(f.nfx), 4);
    CHECK_EQ(f.pps, false);
    CHECK_EQ(f.peak_mw, 45000u);
    CHECK_EQ(f.cut, true);
    CHECK_EQ(int(f.cut_by), int(Tech::Fixed));
    Row r;
    row_of(o, Tech::Fixed, c, f, r);
    CHECK_STR(cells(r).c_str(), "5V:3A:K 9V:3A:K 12V:3A:K 15V:3A:K 20V::O");
    row_of(o, Tech::Pps, c, f, r);
    CHECK_STR(cells(r).c_str(), "3.3-11V:cut by Fixed:D");
    row_of(o, Tech::Avs, c, f, r);
    CHECK_STR(cells(r).c_str(), "not offered::N");
    CHECK_STR(sum(o, f, false).c_str(), "4 PDO 45W");
    CHECK_STR(sum(o, f, true).c_str(), "4 PDO, 45W peak");
}

std::string pick(std::span<const pd::Pdo> p, const pd::LimConfig &c, bool keep) {
    char b[kChoiceMax + 1]{};
    return std::string(b, choice(p, c, keep, b));
}

// User 2026-11-26: the confirm asks per apply: drop the PPS, or keep 20 V at one current step so the PPS keeps its place.
void test_keep_cut_choice() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    pd::LimConfig c{};
    c.fixed.max_mv = 15000;
    CHECK_EQ(forge(p, c).can_keep, true);
    CHECK_STR(pick(p, c, false).c_str(), "drop PPS");
    CHECK_STR(pick(p, c, true).c_str(), "keep 20V 0.25A");
    c.keep_cut = true;
    const Forged f = forge(p, c);
    CHECK_EQ(f.can_keep, true);
    CHECK_EQ(int(f.nfx), 5);
    CHECK_EQ(f.pps, true);
    Row r;
    row_of(o, Tech::Fixed, c, f, r);
    CHECK_STR(cells(r).c_str(), "5V:3A:K 9V:3A:K 12V:3A:K 15V:3A:K 20V:0.25A:K");
    row_of(o, Tech::Pps, c, f, r);
    CHECK_STR(cells(r).c_str(), "3.3-11V:5A:K");
    CHECK_STR(sum(o, f, true).c_str(), "5 PDO+PPS, 55W peak");
    c = {};
    c.fixed.max_mv = 9000;   // 12, 15 and 20 V all kept low
    CHECK_STR(pick(p, c, true).c_str(), "keep 12-20V 0.25A");
    c.fixed.max_mv = 20000;  // nothing cut: no question
    CHECK_EQ(forge(p, c).can_keep, false);
}

void test_pps_cut_and_amps() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    pd::LimConfig c{};
    c.fixed.max_ma = 2000;
    c.pps.max_mv = 9000;
    c.pps.max_ma = 3250;
    const Forged f = forge(p, c);
    CHECK_EQ(int(f.nfx), 5);
    CHECK_EQ(f.pps, true);
    CHECK_EQ(f.peak_mw, 40000u);   // 20 V 2 A; PPS 9 V 3.25 A is 29.25 W
    Row r;
    row_of(o, Tech::Fixed, c, f, r);
    CHECK_STR(cells(r).c_str(), "5V:2A:K 9V:2A:K 12V:2A:K 15V:2A:K 20V:2A:K");
    row_of(o, Tech::Pps, c, f, r);
    CHECK_STR(cells(r).c_str(), "3.3-9V:3.25A:K 11V::O");
    CHECK_STR(sum(o, f, false).c_str(), "5 PDO+PPS 40W");
    c.pps.enabled = false;
    c.pps.max_mv = c.pps.max_ma = 0;
    const Forged g = forge(p, c);
    row_of(o, Tech::Pps, c, g, r);
    CHECK_STR(cells(r).c_str(), "3.3-11V::X");
    CHECK_STR(sum(o, g, true).c_str(), "5 PDO, 40W peak");
}

// The unlimited offer: 20 V 5 A and PPS 11 V 5 A.
void test_unlimited_peak() {
    const auto p = caps100();
    const Forged f = forge(p, pd::LimConfig{});
    CHECK_EQ(f.peak_mw, 100000u);
    CHECK_STR(sum(offer_of(p), f, false).c_str(), "5 PDO+PPS 100W");
    Row r;
    row_of(offer_of(p), Tech::Fixed, pd::LimConfig{}, f, r);
    CHECK_STR(cells(r).c_str(), "5V:3A:K 9V:3A:K 12V:3A:K 15V:3A:K 20V:5A:K");
}

void test_avs_rows() {
    std::vector<pd::Pdo> p = {pd::decode_pdo(fixed(5000, 3000)), pd::decode_pdo(fixed(20000, 5000)),
                              pd::decode_pdo(spr_avs(3000, 2250))};
    const Offer o = offer_of(p);
    CHECK_EQ(o.avs, true);
    pd::LimConfig c{};
    Row r;
    row_of(o, Tech::Avs, c, forge(p, c), r);
    CHECK_STR(cells(r).c_str(), "9-15V:3A:K 15-20V:2.25A:K");
    c.avs.max_mv = 15000;
    row_of(o, Tech::Avs, c, forge(p, c), r);
    CHECK_STR(cells(r).c_str(), "9-15V:3A:K 15-20V::O");
    c.avs = {false, 0, 0};
    row_of(o, Tech::Avs, c, forge(p, c), r);
    CHECK_STR(cells(r).c_str(), "9-15V::X 15-20V::X");
}

void test_no_caps() {
    const Offer o = offer_of({});
    pd::LimConfig c{};
    const Forged f = forge({}, c);
    Row r;
    row_of(o, Tech::Fixed, c, f, r);
    CHECK_STR(cells(r).c_str(), "5V:no caps:K 9V:no caps:K 12V:no caps:K 15V:no caps:K 20V:no caps:K");
    c.fixed.max_mv = 12000;
    c.fixed.max_ma = 1500;
    row_of(o, Tech::Fixed, c, f, r);
    CHECK_STR(cells(r).c_str(), "5V:1.5A:K 9V:1.5A:K 12V:1.5A:K 15V::O 20V::O");
    CHECK_STR(sum(o, f, false).c_str(), "no caps");
}

void test_volt_steps() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    CHECK_EQ(volt_count(o, Tech::Fixed), 5);   // 5 9 12 15 Max(20): no Off
    CHECK_EQ(volt_at(o, Tech::Fixed, 0), 5000);
    CHECK_EQ(volt_at(o, Tech::Fixed, 4), 0);
    CHECK_EQ(volt_top(o, Tech::Fixed), 20000u);
    CHECK_EQ(volt_count(o, Tech::Pps), 17);   // Off, 3.5 .. 10.5 V, Max (11 V)
    CHECK_EQ(volt_at(o, Tech::Pps, 0), -1);
    CHECK_EQ(volt_at(o, Tech::Pps, 1), 3500);
    CHECK_EQ(volt_at(o, Tech::Pps, 15), 10500);
    CHECK_EQ(volt_at(o, Tech::Pps, 16), 0);
    CHECK_EQ(volt_index(o, Tech::Pps, pd::LimTech{true, 9000, 0}), 12);
    CHECK_EQ(volt_index(o, Tech::Pps, pd::LimTech{false, 0, 0}), 0);
    CHECK_EQ(volt_index(o, Tech::Fixed, pd::LimTech{}), 4);
    CHECK_EQ(volt_count(o, Tech::Avs), 3);
    CHECK_EQ(volt_at(o, Tech::Avs, 1), 15000);
}

void test_amp_steps() {
    const auto p = caps100();
    const Offer o = offer_of(p);
    CHECK_EQ(amp_offer(p, o, Tech::Fixed, 15000), 3000u);
    CHECK_EQ(amp_offer(p, o, Tech::Fixed, 0), 5000u);
    CHECK_EQ(amp_offer(p, o, Tech::Pps, 9000), 5000u);
    CHECK_EQ(amp_count(3000), 13);   // 0.25 .. 3 A, Max
    CHECK_EQ(amp_at(3000, 0), 250u);
    CHECK_EQ(amp_at(3000, 11), 3000u);
    CHECK_EQ(amp_at(3000, 12), 0u);
    CHECK_EQ(amp_index(3000, 1500), 5);
    CHECK_EQ(amp_index(3000, 0), 12);
    CHECK_EQ(amp_index(3000, 4000), 12);   // above the offer: Max
    CHECK_EQ(amp_count(3250), 14);   // 0.25 .. 3.0 A, 3.25 A, Max
    CHECK_EQ(amp_at(3250, 12), 3250u);
}

void test_text() {
    char b[8];
    CHECK_STR(std::string(b, put_volts(b, 3300)).c_str(), "3.3V");
    CHECK_STR(std::string(b, put_volts(b, 20000)).c_str(), "20V");
    CHECK_STR(std::string(b, put_amps(b, 3250)).c_str(), "3.25A");
    CHECK_STR(std::string(b, put_amps(b, 1500)).c_str(), "1.5A");
}

}  // namespace

int main() {
    test_offer();
    test_fixed_cut_drops_pps();
    test_keep_cut_choice();
    test_pps_cut_and_amps();
    test_unlimited_peak();
    test_avs_rows();
    test_no_caps();
    test_volt_steps();
    test_amp_steps();
    test_text();
    return test_report("test_limit_rows");
}
