// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Cable resistance in the four-wire load (k2/pd/cable_kelvin.hpp): recognition, settling, the split and the hold.
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "k2/pd/cable_kelvin.hpp"
#include "test_util.h"

using namespace k2::kelvin;

struct Case {
    std::string name;
    double v[6];
    int usable, total, vbus, gnd;
};

static std::vector<Case> cases() {
    std::vector<Case> out;
    std::ifstream f("tests/fixtures/cable_kelvin.txt");
    for (std::string line; std::getline(f, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream in(line);
        Case c;
        in >> c.name;
        for (double &v : c.v) in >> v;
        in >> c.usable >> c.total >> c.vbus >> c.gnd;
        CHECK_COND(!in.fail());
        out.push_back(c);
    }
    return out;
}

// The k-th whole-mV sample whose mean over a window is the fixture's fraction.
static Sample at(const Case &c, int k) {
    const double d = (k % 6 + 0.5) / 6.0;
    const auto r = [d](double v) { return static_cast<std::int32_t>(std::floor(v + d)); };
    return {r(c.v[0]), r(c.v[1]), r(c.v[2]), r(c.v[3]), {r(c.v[4]), r(c.v[5])}};
}

static const Case &named(const std::vector<Case> &all, const char *name) {
    for (const Case &c : all) if (c.name == name) return c;
    CHECK_COND(false);
    return all[0];
}

struct Rig {
    Meter m;
    std::uint32_t t = 1000;
    int k = 0;
    void run(const Case &c, int ms) { for (const std::uint32_t end = t + ms; t < end; t += 100) m.step(t, c.usable != 0, at(c, k++)); }
    Show show() const { return m.show(t); }
};

static void test_vectors(const std::vector<Case> &all) {
    CHECK_COND(all.size() > 20);
    for (const Case &c : all) {
        Rig r;
        r.run(c, 1000);
        const Result &g = r.m.result();
        const bool ok = r.show() == (c.total ? Show::Live : Show::None) && g.total == c.total && g.vbus == c.vbus && g.gnd == c.gnd;
        CHECK_COND(ok);
        if (!ok) printf("  %s: %d %u %u %u\n", c.name.c_str(), int(r.show()), g.total, g.vbus, g.gnd);
    }
}

static void test_settle_hold_swap(const std::vector<Case> &all) {
    const Case &a = named(all, "usb4_80g"), &b = named(all, "anker_240w_1m5"), &off = named(all, "idle_cable_in");
    Rig r;
    r.run(off, 500);
    CHECK_COND(r.show() == Show::None);
    r.run(a, 500);
    CHECK_COND(r.show() == Show::None);          // six steady samples first
    r.run(a, 100);
    CHECK_COND(r.show() == Show::Live);
    r.run(a, 10000);
    CHECK_COND(r.show() == Show::Live);          // held as long as the button
    r.run(off, 200);
    CHECK_COND(r.show() == Show::Last);
    CHECK_EQ(int(r.m.result().total), 58);
    r.run(b, 500);
    CHECK_COND(r.show() == Show::Last);          // the other cable: still the old value, marked, until its own is ready
    CHECK_EQ(int(r.m.result().total), 58);
    r.run(b, 200);
    CHECK_COND(r.show() == Show::Live);
    CHECK_EQ(int(r.m.result().total), 91);
    r.run(off, 7600);
    CHECK_COND(r.show() == Show::Last);
    r.run(off, 600);
    CHECK_COND(r.show() == Show::None);
}

// A cable changed under load with no gap: the first sample ends the live value.
static void test_step_under_load(const std::vector<Case> &all) {
    Rig r;
    r.run(named(all, "usb4_80g"), 1000);
    r.run(named(all, "anker_240w_1m5"), 200);
    CHECK_COND(r.show() == Show::Last);
}

// Even fed the 2.5 s mean current, a value never comes from the ramp.
static void test_ramp(const std::vector<Case> &all) {
    const Case &full = named(all, "anker_240w_1m5");
    Rig r;
    int lives = 0;
    for (int ms = 0; ms < 9000; ms += 200) {
        Case c = full;
        c.v[1] = full.v[1] * std::min(1.0, ms / 2500.0);
        r.run(c, 200);
        if (r.show() != Show::Live) continue;
        lives++;
        CHECK_COND(std::abs(int(r.m.result().total) - 91) <= 1);
    }
    CHECK_COND(lives > 20);
}

// One dropped sensor read ends the live value; calls closer than the sample period count once.
static void test_gates(const std::vector<Case> &all) {
    Rig r;
    const Case &a = named(all, "usb4_80g");
    r.run(a, 1000);
    Case gone = a;
    gone.usable = 0;
    r.run(gone, 200);
    CHECK_COND(r.show() == Show::Last);
    Meter fast;
    for (int i = 0; i < 200; i++) fast.step(1000 + i, true, at(a, i));
    CHECK_COND(fast.show(1200) == Show::None);
}

int main() {
    const std::vector<Case> all = cases();
    test_vectors(all);
    test_settle_hold_swap(all);
    test_step_under_load(all);
    test_ramp(all);
    test_gates(all);
    return test_report("test_cable_kelvin");
}
