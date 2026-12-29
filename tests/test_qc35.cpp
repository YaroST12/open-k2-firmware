// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the QC3+ / QC3.5 tier query (k2/fastcharge/qc35.hpp) as fc::Engine::probe_qc35 runs it: a charger that answers, and
// plain QC3 chargers, good and bad, that must never read as one.
#include <string>

#include "fc_fake.hpp"
#include "k2/fastcharge/qc35.hpp"
#include "test_tier.hpp"
#include "test_util.h"

using namespace k2;
using fc::Engine;
using fc::Fail;
using fc::Proto;
using fc::State;

namespace {

struct Charger : FakeCharger {
    // A QC3.5 charger: names `tier_mv` on the query, then takes 20 mV steps. 0 = plain QC3.
    int tier_mv = 0;
    std::uint32_t loss = 0;      // != 0: the seed of a charger that misses pulses
    int loss_up = 0, loss_down = 0;   // out of 8
    std::string heard;
    bool armed = false;
    int peak = 0, longest_us = 0, logged = 0, tier = 0, step = 0;
    bool ok = false;
    bool lost(int of8) { loss = loss * 1103515245u + 12345u; return int((loss >> 16) % 8u) < of8; }
    void play(std::span<const fc::Step> steps) override {
        int us = 0;
        for (const auto& s : steps) us += int(s.us);
        longest_us = std::max(longest_us, us);
        for (const auto& s : steps) {
            const bool up = s.dp == Drive::V3p3 && s.dm == Drive::V3p3, down = s.dp == Drive::V0p6 && s.dm == Drive::V0p6;
            if (armed && (up || down)) heard += up ? '+' : '-';
            const bool fine = armed && tier_mv && heard.size() > 6;
            const int was = qc3_step_mv;
            if (fine) qc3_step_mv = 20;
            if (armed && tier_mv && heard.size() <= 6) qc3_step_mv = 0;
            if ((up && lost(loss_up)) || (down && lost(loss_down))) qc3_step_mv = 0;
            FakeCharger::play({&s, 1});
            qc3_step_mv = was;
            if (armed && tier_mv && heard == "+-+-+-") vbus_pending = tier_mv;
        }
    }
    void log_qc35(int w, int mv, bool good) override { logged++; tier = w; step = mv; ok = good; }
    int vbus_mv() override { const int v = FakeCharger::vbus_mv(); peak = std::max(peak, v); return v; }
};

void run(Charger& c, Engine& e, int ms) {
    c.run(e, ms);
}
// A QC3 session at 6 V, then the query, run to its end.
Fail probe(Charger& c, Engine& e, Proto p = Proto::Qc3) {
    CHECK_EQ(int(e.start(p, 6000, true)), int(Fail::None));
    run(c, e, 8000);
    c.armed = true;
    const Fail f = e.probe_qc35();
    if (f == Fail::None) run(c, e, 9000);
    return f;
}
void check_left_at_5v(Charger& c, Engine& e) {
    CHECK_EQ(int(e.state() == State::Active || e.state() == State::Negotiating), 0);
    CHECK_EQ(c.vbus_mv(), 5000);
    CHECK_EQ(c.dp == fc::Drive::V3p3 || c.dm == fc::Drive::V3p3, false);
    CHECK_EQ(c.continuous, false);
}

void test_tiers() {
    CHECK_EQ(qc35::tier_w(6600), 0);
    CHECK_EQ(qc35::tier_w(7000), 18);
    CHECK_EQ(qc35::tier_w(7500), 0);
    CHECK_EQ(qc35::tier_w(8000), 27);
    CHECK_EQ(qc35::tier_w(9000), 40);
    CHECK_EQ(qc35::tier_w(9950), 0);
    CHECK_EQ(qc35::fine_steps(7000, 7000), false);
    CHECK_EQ(qc35::fine_steps(7000, 7040), true);
    CHECK_EQ(qc35::fine_steps(7000, 7100), false);
    CHECK_EQ(qc35::fine_steps(7000, 7200), false);
}

void test_a_qc35_charger() {
    for (const auto& [mv, w] : {std::pair{7000, 18}, {8000, 27}, {9000, 40}}) {
        for (const int delay : {20, 200}) {
            Charger c;
            c.tier_mv = mv; c.qc3_delay_ms = delay; c.noise_mv = 10;
            Engine e(c);
            CHECK_EQ(int(probe(c, e)), int(Fail::None));
            CHECK_STR(c.heard.c_str(), "+-+-+-++--++");
            CHECK_EQ(c.logged, 1);
            CHECK_EQ(c.ok, true);
            CHECK_EQ(c.tier, w);
            CHECK_EQ(c.longest_us <= 20000, true);
            c.noise_mv = 0;
            check_left_at_5v(c, e);
        }
    }
}

// Plain QC3 chargers with 200 mV steps: perfect, deaf to some up or down pulses, slow, swinging between two levels, noisy, and one
// that answers nothing. None is a QC3.5, none passes 12 V, every one ends at 5 V.
void test_plain_qc3_is_never_qc35() {
    int found = 0, runs = 0, named = 0, peak = 0;
    const std::uint32_t seeds = full_gate() ? 60 : 12;   // 12: every level of the swinging shape once
    for (std::uint32_t seed = 1; seed <= seeds; seed++)
        for (int up = 0; up <= 8; up += 2)
            for (int down = 0; down <= 8; down += 2)
                for (const int shape : {0, 1, 2}) {
                    Charger c;
                    c.noise_mv = 10; c.noise_seed = seed;
                    c.qc3_delay_ms = shape == 1 ? 200 : 20;
                    c.slew_mv_per_s = shape == 1 ? 1000 : 0;
                    if (shape == 2) { c.toggle_at_mv = 6000 + int(seed % 12) * 200; c.toggle_t0 = seed * 37; }
                    Engine e(c);
                    if (e.start(Proto::Qc3, seed % 2 ? 6200 : 6000, true) != Fail::None) { found += 1000; continue; }
                    run(c, e, 6000);
                    c.loss = seed; c.loss_up = up; c.loss_down = down;
                    c.armed = true;
                    if (e.probe_qc35() != Fail::None) continue;   // a swing out of the window
                    runs++;
                    c.peak = 0;
                    run(c, e, 7000);
                    found += c.ok;
                    named += c.tier != 0;
                    peak = std::max(peak, c.peak);
                    c.noise_mv = 0;
                    if (c.logged != 1 || c.vbus_mv() != 5000 || c.continuous) found += 1000;
                }
    CHECK_EQ(runs > int(seeds) * 17, true);
    CHECK_EQ(named > 0, true);   // lost pulses do reach a tier's level: the 20 mV proof is what tells them apart
    CHECK_EQ(found, 0);
    CHECK_EQ(peak < 11000, true);
}

void test_when_it_is_refused() {
    Charger c;
    c.tier_mv = 9000;
    Engine e(c);
    CHECK_EQ(int(e.probe_qc35()), int(Fail::Unsupported));                 // no session
    CHECK_EQ(int(e.start(Proto::Qc3, 6000, true)), int(Fail::None));
    CHECK_EQ(int(e.probe_qc35()), int(Fail::Unsupported));                 // still in its handshake
    run(c, e, 8000);
    c.inline_now = link::Reason::PdContract;
    CHECK_EQ(int(e.probe_qc35()), int(Fail::Inline));                      // a sink behind the K2
    c.inline_now = link::Reason::None;
    c.hv_lock = true;
    CHECK_EQ(int(e.probe_qc35()), int(Fail::OverLimit));
    c.hv_lock = false;
    c.ceiling = 9000;
    CHECK_EQ(int(e.probe_qc35()), int(Fail::OverLimit));
    c.ceiling = 36000;
    CHECK_EQ(c.heard.empty(), true);
    const int up = c.pulses_up, down = c.pulses_down;
    CHECK_EQ(int(e.state()), int(State::Active));                          // a refusal changes nothing
    c.armed = true;
    CHECK_EQ(int(e.probe_qc35()), int(Fail::None));
    run(c, e, 5);
    CHECK_EQ(c.pulses_up > up && c.pulses_down > down, true);
    c.inline_now = link::Reason::PdContract;                                     // plugged in meanwhile: not one pulse more
    run(c, e, 1);
    const std::size_t n = c.heard.size();
    run(c, e, 3000);
    CHECK_EQ(c.heard.size(), n);
    check_left_at_5v(c, e);
    Charger h;                                                             // too high a level to ask at
    Engine g(h);
    CHECK_EQ(int(g.start(Proto::Qc3, 9000, true)), int(Fail::None));
    run(h, g, 8000);
    CHECK_EQ(int(g.probe_qc35()), int(Fail::Unsupported));
    CHECK_EQ(int(g.state()), int(State::Active));
}

// A new level asked while the query runs is refused as busy, not taken and dropped: the query ends as it would, at 5 V.
void test_a_level_asked_meanwhile_is_busy() {
    for (const int target : {5000, 9000, 12000})
        for (const int at : {5, 700, 1500}) {
            Charger c;
            c.tier_mv = 9000;
            Engine e(c);
            CHECK_EQ(int(e.start(Proto::Qc3, 6000, true)), int(Fail::None));
            run(c, e, 8000);
            c.armed = true;
            CHECK_EQ(int(e.probe_qc35()), int(Fail::None));
            run(c, e, at);
            CHECK_EQ(int(e.set_target(target, true)), int(Fail::Busy));
            run(c, e, 9000);
            CHECK_EQ(c.logged, 1);
            CHECK_EQ(c.ok, true);
            check_left_at_5v(c, e);
        }
}

// Nothing but probe_qc35() starts it: a QC3 and a QC3+ session that rest at 6 V never send the query's down pulses.
void test_no_session_runs_it_unasked() {
    for (const Proto p : {Proto::Qc3, Proto::Qc3Plus}) {
        Charger c;
        c.tier_mv = 9000;
        Engine e(c);
        CHECK_EQ(int(e.start(p, 6000, true)), int(Fail::None));
        run(c, e, 12000);
        c.armed = true;
        run(c, e, 20000);
        CHECK_STR(c.heard.c_str(), "");
        CHECK_EQ(c.logged, 0);
    }
}

}  // namespace

int main() {
    test_tiers();
    test_a_qc35_charger();
    test_plain_qc3_is_never_qc35();
    test_when_it_is_refused();
    test_a_level_asked_meanwhile_is_busy();
    test_no_session_runs_it_unasked();
    return test_report("test_qc35");
}
