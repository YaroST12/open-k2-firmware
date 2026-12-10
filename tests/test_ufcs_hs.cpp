// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The stepped UFCS handshake (k2/fastcharge/ufcs_hs.hpp) against modelled sources on a fake clock: every step stays short (no
// main-loop pass over 20 ms, runs/2026-12-10-loopstalls-hw/soak test 30 blocked 220 ms), real sources still pass, and the
// failures still fail after every attempt.
#include "k2/fastcharge/ufcs_hs.hpp"

#include <algorithm>
#include <cstdio>

using namespace k2;
using dpdm::Drive;

static int g_fail = 0, g_checks = 0;
#define CHECK_EQ(a, b) do { ++g_checks; const auto va_ = (a); const auto vb_ = (b); if (!(va_ == vb_)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, (long long)va_, (long long)vb_); } } while (0)

// What D+ does. Mirror: a BC1.2 DCP short (D+ = D-). Fourth: follows D- through the pulses, then pulls D+ high answer_us into
// the 4th signal (UGREEN X865, CUKTECH 10). Release: follows D-, answers answer_us after D- is released (Baseus FH22).
// StuckHigh: D+ high all along (test 30's retry: pre=1, fall=-1). Dead: D+ never moves.
enum class Src { Mirror, Fourth, Release, StuckHigh, Dead };

struct Pins final : ufcs::HsPins {
    Src src;
    std::uint32_t t = 1000, answer_us = 7000;
    Drive dm = Drive::HiZ, dpd = Drive::HiZ;
    int falls = 0;                 // D- falls since the last 0 V hold of both lines (the 4th signal is the second)
    std::uint32_t low_since = 0, fourth_at = 0, release_at = 0;
    explicit Pins(Src s) : src(s) {}
    void set_dp(Drive d) override { dpd = d; }
    void set_dm(Drive d) override {
        if (d == Drive::V0 && dm == Drive::V3p3 && ++falls == 2) fourth_at = t;
        if (d == Drive::V0 && dpd == Drive::V0) { falls = 0; fourth_at = release_at = 0; }
        if (d == Drive::HiZ && fourth_at && !release_at) release_at = t;
        dm = d;
    }
    bool dp() override {
        switch (src) {
        case Src::StuckHigh: return true;
        case Src::Dead: return false;
        case Src::Mirror: return dm == Drive::V3p3;
        case Src::Fourth:
            if (fourth_at && t >= fourth_at + answer_us) return true;
            return dm == Drive::V3p3;
        case Src::Release:
            if (release_at && t >= release_at + answer_us) return true;
            return dm == Drive::V3p3;
        }
        return false;
    }
    int wait_dp(bool level, std::uint32_t timeout_us) override {
        for (std::uint32_t w = 0; w <= timeout_us; w += 10, t += 10) if (dp() == level) return int(w);
        return -1;
    }
    void delay_us(std::uint32_t us) override { t += us; }
    std::uint32_t now_us() override { return t; }
};

struct Run { ufcs::HsStep end; std::uint32_t worst_us, total_us; int attempts; ufcs::HsAttempt last; };

// Step the handshake every poll_us (a main-loop pass) until it ends; the worst single step is what the loop would block.
static Run run(Pins& p, std::uint32_t poll_us) {
    ufcs::HsRun hs(p);
    const std::uint32_t t0 = p.t;
    hs.begin();
    Run r{ufcs::HsStep::Pending, 0, 0, 0, {}};
    for (int n = 0; n < 100000 && r.end == ufcs::HsStep::Pending; ++n) {
        const std::uint32_t a = p.t;
        r.end = hs.step();
        r.worst_us = std::max(r.worst_us, p.t - a);
        if (hs.take_attempt()) { ++r.attempts; r.last = hs.last(); }
        p.t += poll_us;
    }
    r.total_us = p.t - t0;
    CHECK_EQ(hs.running(), false);
    return r;
}

static void test_a_source_answering_in_the_fourth_signal_passes() {
    for (const std::uint32_t poll : {200u, 1000u, 3000u}) {
        Pins p(Src::Fourth);
        const Run r = run(p, poll);
        CHECK_EQ(int(r.end), int(ufcs::HsStep::Up));
        CHECK_EQ(r.attempts, 1);
        CHECK_EQ(r.last.ok, true);
        CHECK_EQ(r.last.pre, false);
        CHECK_EQ(r.last.t.final_us >= 7000 && r.last.t.final_us < 7000 + int(poll) + 100, true);
        CHECK_EQ(int(ufcs::classify(r.last.t)), int(ufcs::HsClass::Delayed));
        CHECK_EQ(r.last.release_late_us, -1);   // answered before the release
        CHECK_EQ(r.worst_us <= ufcs::kBurstMaxUs, true);
        CHECK_EQ(r.total_us >= ufcs::kHsLowUs + 2 * ufcs::kHsHighUs + ufcs::kHsLowPulseUs, true);   // the 50 ms low was kept
        CHECK_EQ(p.dm, Drive::HiZ);
    }
}

static void test_a_source_answering_after_the_release_passes() {
    for (const std::uint32_t poll : {200u, 1000u, 3000u}) {
        Pins p(Src::Release); p.answer_us = 1000;
        const Run r = run(p, poll);
        CHECK_EQ(int(r.end), int(ufcs::HsStep::Up));
        CHECK_EQ(r.attempts, 1);
        CHECK_EQ(r.last.t.final_us >= int(ufcs::kHsLowPulseUs) + 1000, true);
        CHECK_EQ(r.last.release_late_us >= 0 && r.last.release_late_us < int(poll) + 100, true);
        CHECK_EQ(r.worst_us <= ufcs::kBurstMaxUs, true);
    }
}

// The failures still fail, after every attempt, and no step of them comes near the old 61 ms per attempt.
static void test_failing_handshakes_never_block_a_pass_over_20_ms() {
    for (const Src s : {Src::StuckHigh, Src::Mirror, Src::Dead}) {
        for (const std::uint32_t poll : {200u, 1000u, 3000u}) {
            Pins p(s);
            const Run r = run(p, poll);
            CHECK_EQ(int(r.end), int(ufcs::HsStep::Failed));
            CHECK_EQ(r.attempts, ufcs::kHsAttempts);
            CHECK_EQ(r.last.ok, false);
            CHECK_EQ(r.worst_us <= 20'000u, true);
            CHECK_EQ(r.worst_us <= ufcs::kBurstMaxUs, true);
            CHECK_EQ(r.total_us >= std::uint32_t(ufcs::kHsAttempts) * ufcs::kHsLowUs + 2 * ufcs::kHsGapUs, true);
            CHECK_EQ(p.dm, Drive::HiZ);
            CHECK_EQ(p.dpd, Drive::HiZ);
            if (s == Src::StuckHigh) { CHECK_EQ(r.last.pre, true); CHECK_EQ(r.last.t.fall_us[0], -1); }
            if (s == Src::Mirror) CHECK_EQ(r.last.t.final_us, -1);   // a DCP short cannot answer a released D-
        }
    }
}

// cancel() ends a handshake in any phase (the engine's stop or abort); begin() starts a fresh one.
static void test_cancel_and_begin_again() {
    Pins p(Src::Fourth);
    ufcs::HsRun hs(p);
    hs.begin();
    CHECK_EQ(int(hs.step()), int(ufcs::HsStep::Pending));
    hs.cancel();
    CHECK_EQ(hs.running(), false);
    CHECK_EQ(int(hs.step()), int(ufcs::HsStep::Failed));
    const Run r = run(p, 1000);
    CHECK_EQ(int(r.end), int(ufcs::HsStep::Up));
}

int main() {
    test_a_source_answering_in_the_fourth_signal_passes();
    test_a_source_answering_after_the_release_passes();
    test_failing_handshakes_never_block_a_pass_over_20_ms();
    test_cancel_and_begin_again();
    std::printf("test_ufcs_hs: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
