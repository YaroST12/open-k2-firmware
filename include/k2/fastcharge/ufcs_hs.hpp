// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The UFCS D+/D- handshake as main-loop steps (pure, host-tested; the pins are the glue's, fctrig.cpp). One attempt: both lines
// to 0 V for 50 ms, then D- is toggled 3.3 V 2 ms / 0 V 8 ms twice while D+ (PA7, digital) must follow it, then the sink
// watches D+ for high through the 4th signal (D- low, 8 ms), releases D- and watches 15 ms more. Up to kHsAttempts attempts,
// kHsGapUs apart. Hardware-verified on UFCS sources (Baseus FH22, CUKTECH 10, UGREEN X865).
//
// The old handshake ran all of it in one call (61 ms per failed attempt, three attempts in a row: a 220 ms main-loop stall,
// UGREEN X865, 2026-12-10 soak test 30). Here the 50 ms low, the 4th-signal watch, the release watch and the gap
// between attempts are steps; only the two pulses run as one burst (kBurstMaxUs), because their 2 ms / 8 ms widths are
// timed against the D+ edges in microseconds. A burst ends at the first edge D+ misses: the attempt has failed by then.
//
// Pass/fail is the level test only. Each D+ edge is also timed from the D- edge that should cause it (ufcs::classify labels
// it: a BC1.2 DCP short "mirrors" every edge within microseconds and passes without speaking UFCS).
#pragma once
#include <cstdint>

#include "k2/drivers/dpdm.hpp"
#include "k2/fastcharge/ufcs_diag.hpp"

namespace k2::ufcs {

inline constexpr std::uint32_t kHsLowUs = 50'000, kHsHighUs = 2'000, kHsLowPulseUs = 8'000, kHsReleaseUs = 15'000;
inline constexpr std::uint32_t kHsGapUs = 5'000;   // between two attempts (the reference allows a retry within 0..10 ms)
inline constexpr int kHsAttempts = 3;
// The 4th signal's D- fall is caught in the burst for up to this long (a source mirrors it within microseconds); a later
// fall is seen by the steps.
inline constexpr std::uint32_t kHsFallSpinUs = 1'000;
// The longest step: the two pulses and the fall spin.
inline constexpr std::uint32_t kBurstMaxUs = 2 * kHsHighUs + kHsLowPulseUs + kHsFallSpinUs;

// The pins and the clock the steps drive (the hardware is dpdm + systick).
// The firmware has one HsPins (fctrig::HsHw) and calls it directly on ARM (no vtable); host tests keep virtual dispatch.
struct HsPins {
#ifdef __arm__
    void set_dp(dpdm::Drive d);
    void set_dm(dpdm::Drive d);
    bool dp();
    int wait_dp(bool level, std::uint32_t timeout_us);
    void delay_us(std::uint32_t us);
    std::uint32_t now_us();
#else
    virtual void set_dp(dpdm::Drive d) = 0;
    virtual void set_dm(dpdm::Drive d) = 0;
    virtual bool dp() = 0;                                       // D+ as a digital bit (PA7)
    virtual int wait_dp(bool level, std::uint32_t timeout_us) = 0;   // busy-wait for D+; microseconds waited or -1
    virtual void delay_us(std::uint32_t us) = 0;
    virtual std::uint32_t now_us() = 0;
#endif

protected:
    ~HsPins() = default;
};

enum class HsStep : std::uint8_t { Pending, Up, Failed };

// One finished attempt, for the log line: its timings, whether D+ was already high before D- moved, its verdict, and how late
// D- was released after the 4th signal's 8 ms (-1 = not reached: the attempt ended before or answered inside the 4th signal).
struct HsAttempt {
    Handshake t{{-1, -1}, {-1, -1}, -1};
    bool pre = false, ok = false;
    int release_late_us = -1;
};

class HsRun {
public:
    constexpr explicit HsRun(HsPins& p) : p_(p) {}

    void begin() { attempt_ = 0; done_ = false; start_attempt(); }
    void cancel() { phase_ = Phase::Off; }
    bool running() const { return phase_ != Phase::Off; }
    const HsAttempt& last() const { return last_; }
    // True once after each attempt ended (Up, a failed attempt, the last failure): the glue logs last().
    bool take_attempt() { const bool d = done_; done_ = false; return d; }

    // One step: at most one burst (kBurstMaxUs) or a few pin reads. Pending until the handshake is up or every attempt failed.
    HsStep step() {
        const std::uint32_t now = p_.now_us();
        switch (phase_) {
        case Phase::Off: return HsStep::Failed;
        case Phase::Low:
            if (now - t0_ < kHsLowUs) return HsStep::Pending;
            return burst();
        case Phase::Fourth: {   // D- low: D+ must fall, then a source may pull it high
            const std::uint32_t el = now - t0_;
            const bool high = p_.dp();
            if (cur_.t.fall_us[1] < 0 && !high) cur_.t.fall_us[1] = int(el);
            else if (cur_.t.fall_us[1] >= 0 && high) { cur_.t.final_us = int(el); return end_attempt(true); }
            if (el < kHsLowPulseUs) return HsStep::Pending;
            p_.set_dm(dpdm::Drive::HiZ);   // no answer inside the 4th signal: release D- (only a source driving D+ answers now)
            cur_.release_late_us = int(el - kHsLowPulseUs);
            t1_ = now; phase_ = Phase::Release;
            return HsStep::Pending;
        }
        case Phase::Release: {
            const std::uint32_t w = now - t1_;
            if (p_.dp()) { cur_.t.final_us = int(t1_ - t0_ + w); return end_attempt(true); }
            return w < kHsReleaseUs ? HsStep::Pending : end_attempt(false);
        }
        case Phase::Gap:
            if (now - t0_ < kHsGapUs) return HsStep::Pending;
            start_attempt();
            return HsStep::Pending;
        }
        return HsStep::Failed;
    }

private:
    enum class Phase : std::uint8_t { Off, Low, Fourth, Release, Gap };

    void start_attempt() {
        cur_ = {};
        p_.set_dp(dpdm::Drive::V0);
        p_.set_dm(dpdm::Drive::V0);
        t0_ = p_.now_us();
        phase_ = Phase::Low;
    }

    // The two pulses, then D- low for the 4th signal. Returns at the first D+ edge that did not come.
    HsStep burst() {
        p_.set_dp(dpdm::Drive::Listen);
        cur_.pre = p_.dp();   // D+ before we touch D-: high here means something else drives it
        for (int i = 0; i < 2; i++) {
            p_.set_dm(dpdm::Drive::V3p3);
            cur_.t.rise_us[i] = p_.wait_dp(true, kHsHighUs);
            p_.delay_us(remaining_us(kHsHighUs, cur_.t.rise_us[i]));   // keep the 2 ms high time
            if (!p_.dp()) return end_attempt(false);
            p_.set_dm(dpdm::Drive::V0);
            t0_ = p_.now_us();                                           // the 4th signal starts here (i == 1)
            if (i == 1) break;
            cur_.t.fall_us[i] = p_.wait_dp(false, kHsLowPulseUs);
            p_.delay_us(remaining_us(kHsLowPulseUs, cur_.t.fall_us[i]));   // and its 8 ms low time
            if (p_.dp()) return end_attempt(false);
        }
        cur_.t.fall_us[1] = p_.wait_dp(false, kHsFallSpinUs);
        phase_ = Phase::Fourth;
        return HsStep::Pending;
    }

    HsStep end_attempt(bool ok) {
        p_.set_dm(dpdm::Drive::HiZ);
        cur_.ok = ok;
        last_ = cur_;
        done_ = true;
        if (ok) { phase_ = Phase::Off; return HsStep::Up; }
        if (++attempt_ >= kHsAttempts) {
            p_.set_dp(dpdm::Drive::HiZ);
            phase_ = Phase::Off;
            return HsStep::Failed;
        }
        t0_ = p_.now_us();
        phase_ = Phase::Gap;
        return HsStep::Pending;
    }

    HsPins& p_;
    HsAttempt cur_{}, last_{};
    std::uint32_t t0_ = 0, t1_ = 0;
    int attempt_ = 0;
    Phase phase_ = Phase::Off;
    bool done_ = false;
};

}  // namespace k2::ufcs
