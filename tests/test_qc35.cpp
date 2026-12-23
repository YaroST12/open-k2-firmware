// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for Qualcomm QC3+ / QC3.5 (HVDCP 3.5) auth and power-tier query.
#include <cstdint>

#include "k2/fastcharge/fc_engine.hpp"
#include "k2/fastcharge/qc35.hpp"
#include "test_util.h"

using namespace k2;

static void test_windows_and_tiers() {
    CHECK_EQ(qc35::detect_window_ok(5499), false);
    CHECK_EQ(qc35::detect_window_ok(5500), true);
    CHECK_EQ(qc35::detect_window_ok(6400), true);
    CHECK_EQ(qc35::detect_window_ok(6401), false);

    CHECK_EQ(int(qc35::decode_power_tier(6649)), int(qc35::PowerTier::None));
    CHECK_EQ(int(qc35::decode_power_tier(6650)), int(qc35::PowerTier::W18));
    CHECK_EQ(int(qc35::decode_power_tier(7350)), int(qc35::PowerTier::W18));
    CHECK_EQ(int(qc35::decode_power_tier(7500)), int(qc35::PowerTier::None));
    CHECK_EQ(int(qc35::decode_power_tier(7600)), int(qc35::PowerTier::W27));
    CHECK_EQ(int(qc35::decode_power_tier(8400)), int(qc35::PowerTier::W27));
    CHECK_EQ(int(qc35::decode_power_tier(8550)), int(qc35::PowerTier::W40));
    CHECK_EQ(int(qc35::decode_power_tier(9900)), int(qc35::PowerTier::W40));
    CHECK_EQ(int(qc35::decode_power_tier(9901)), int(qc35::PowerTier::None));

    CHECK_EQ(qc35::verify_20mv_ok(7000, 7040), true);
    CHECK_EQ(qc35::verify_20mv_ok(7000, 7044), true);
    CHECK_EQ(qc35::verify_20mv_ok(7000, 7045), false);
    CHECK_EQ(qc35::verify_20mv_ok(7000, 7400), false);
    CHECK_EQ(qc35::verify_20mv_ok(7000, 0), false);
}

static void test_patterns() {
    fc::StepList<12> q;
    CHECK_EQ(qc35::append_pattern(q, qc35::kPatternQuery), 6);
    CHECK_EQ(q.n, std::size_t(12));
    CHECK_EQ(int(q.steps[0].dp), int(fc::Drive::V3p3));
    CHECK_EQ(int(q.steps[0].dm), int(fc::Drive::V3p3));
    CHECK_EQ(int(q.steps[1].dp), int(fc::Drive::V0p6));
    CHECK_EQ(int(q.steps[1].dm), int(fc::Drive::V3p3));
    CHECK_EQ(q.steps[1].us, qc35::kPulseGapUs);
    CHECK_EQ(int(q.steps[2].dp), int(fc::Drive::V0p6));
    CHECK_EQ(int(q.steps[2].dm), int(fc::Drive::V0p6));

    fc::StepList<12> e;
    CHECK_EQ(qc35::append_pattern(e, qc35::kPatternEnter20mV), 4);
    CHECK_EQ(e.n, std::size_t(8));

    fc::StepList<12> v;
    CHECK_EQ(qc35::append_pattern(v, qc35::kPatternVerify), 2);
    CHECK_EQ(v.n, std::size_t(4));
}

static void test_auth_machine_paths() {
    // Happy path: 18W, 27W, 40W tiers
    const struct { int mv; int w; } cases[] = {{7000, 18}, {8000, 27}, {9000, 40}};
    for (const auto& c : cases) {
        qc35::Auth a;
        a.start(0);
        CHECK_EQ(int(a.tick(0, 6000)), int(qc35::Auth::Action::SendQuery));
        CHECK_EQ(int(a.tick(0, 6000)), int(qc35::Auth::Action::None));
        CHECK_EQ(int(a.tick(200, c.mv)), int(qc35::Auth::Action::SendEnter));
        CHECK_EQ(int(a.tick(200, c.mv)), int(qc35::Auth::Action::None));
        CHECK_EQ(int(a.tick(400, 5000)), int(qc35::Auth::Action::SendVerify));
        CHECK_EQ(int(a.tick(400, 5000)), int(qc35::Auth::Action::None));
        CHECK_EQ(int(a.tick(600, 5040)), int(qc35::Auth::Action::None));
        CHECK_EQ(a.verified(), true);
        CHECK_EQ(int(a.power_w()), c.w);
    }

    // Bad window -> Force5V
    {
        qc35::Auth a;
        a.start(0);
        CHECK_EQ(int(a.tick(0, 5100)), int(qc35::Auth::Action::Force5V));
        CHECK_EQ(a.verified(), false);
    }
    // Bad tier -> Force5V
    {
        qc35::Auth a;
        a.start(0);
        CHECK_EQ(int(a.tick(0, 5900)), int(qc35::Auth::Action::SendQuery));
        (void)a.tick(0, 5900);
        CHECK_EQ(int(a.tick(200, 7500)), int(qc35::Auth::Action::Force5V));
        CHECK_EQ(a.verified(), false);
    }
    // QC3.0 +400 mV jump -> Force5V
    {
        qc35::Auth a;
        a.start(0);
        (void)a.tick(0, 6000);
        (void)a.tick(0, 6000);
        (void)a.tick(200, 7000);
        (void)a.tick(200, 7000);
        (void)a.tick(400, 5000);
        (void)a.tick(400, 5000);
        CHECK_EQ(int(a.tick(600, 5400)), int(qc35::Auth::Action::Force5V));
        CHECK_EQ(a.verified(), false);
    }
}

namespace {
struct FakeEnv final : fc::Env {
    std::uint32_t now = 0;
    int vbus = 6000;
    int plays = 0;
    std::size_t last_n = 0;
    std::uint32_t now_ms() override { return now; }
    int vbus_mv() override { return vbus; }
    int ceiling_mv() override { return 36000; }
    void play(std::span<const fc::Step> s) override {
        plays++;
        last_n = s.size();
    }
};
}  // namespace

static void test_fc_engine_hook() {
    FakeEnv env;
    fc::Engine eng(env);
    CHECK_EQ(int(eng.probe_qc35()), int(fc::Fail::None));
    eng.poll();
    CHECK_EQ(env.plays, 1);
    CHECK_EQ(env.last_n, std::size_t(12));  // +-+-+-

    env.now = 200;
    env.vbus = 8000;  // 27 W tier
    eng.poll();
    CHECK_EQ(env.plays, 2);
    CHECK_EQ(env.last_n, std::size_t(8));   // ++--

    env.now = 400;
    env.vbus = 5000;
    eng.poll();
    CHECK_EQ(env.plays, 3);
    CHECK_EQ(env.last_n, std::size_t(4));   // ++

    env.now = 600;
    env.vbus = 5040;  // +40 mV -> QC3.5 verified
    eng.poll();
    CHECK_EQ(int(eng.state()), int(fc::State::Active));
    CHECK_EQ(eng.caps().qc35_verified, true);
    CHECK_EQ(int(eng.caps().qc35_w), 27);
}

int main() {
    test_windows_and_tiers();
    test_patterns();
    test_auth_machine_paths();
    test_fc_engine_hook();
    return test_report("test_qc35");
}
