// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Ra-mode guard: is the charger plugged into the K2 directly, or through a cable? (pure rules, host-tested in
// tests/test_ra_guard.cpp.)
//
// The spoof (emk_ra.hpp, fusb302::ra_set) holds a fixed Ra on CC1 and an Rd on CC2. It only makes sense when a receptacle
// charger is plugged DIRECTLY into the K2 top plug: the charger then sees our Ra + Rd as "sink plus powered cable" and
// asks the spoofed identity. A cable carries a single CC wire: if that wire lands on CC1 the charger sees only an Ra
// ("cable, no sink") and never turns VBUS on; on CC2 the charger cannot see our Ra through a passive cable at all, and an
// e-marked cable answers SOP' itself (user report 2026-11-06: hub PD output, USB 3.2 Gen2 C-to-C cable on the bottom port,
// saved clone picked: nothing came up and the START dropped back).
//
// The topology is read BEFORE the Ra goes on, with the K2 passive and the source waiting unattached. A receptacle charger
// shows its Rp on BOTH CC lines. A cable shows Rp on ONE line; the other is idle, at an Ra, or at the PLUS-coupled idle.
//
// Levels measured on this K2 (hardware 2026-11-06, `debug cc-probe` sweeps and the [ADC] heartbeat line):
//   - Rp from a waiting receptacle charger (Baseus 140W, CUKTECH 10/120W, OnePlus 120W): 3.2 - 3.3 V on both lines
//     (the ADC saturates at the 3.3 V rail),
//   - an idle CC1 net: ~0 V, an idle CC2 net: ~1.7 V (1.707 V; it sags while PLUS is pressed),
//   - an Ra (a real e-marked cable's, or our PC13 Ra): ~0.32 V.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include "k2/core/bss_zero.hpp"
#include <cstdint>
#include "k2/core/strpack.hpp"

namespace k2::raguard {

// A line at or above this level carries an Rp pull-up. Under it is idle (0 V, 1.7 V) or an Ra (0.3 V); the nearest
// measured non-Rp level is the 1.707 V CC2 idle, the lowest Rp 3.2 V, so 2.4 V sits between them with ~0.7 V margin.
inline constexpr std::int32_t kRpMinMv = 2400;
// VBUS at or above this: a source is already attached to something (not "waiting unattached"), so the lines no longer
// show the idle-source signature and the guard cannot judge.
inline constexpr std::int32_t kVbusAttachedMv = 1000;
// The dialog samples the lines this often; with PeakWindow::kSamples that makes the window ~0.8 s (a PLUS press is shorter).
inline constexpr std::uint32_t kSampleMs = 100;

enum class Topology : std::uint8_t {
    Unknown,           // no reading, or the K2 is not passive, or VBUS is already up: never blocks
    NoSource,          // no Rp on either line
    CableSingleCc,     // Rp on exactly one line: a cable (or an adapter) in between
    DirectReceptacle,  // Rp on both lines: a receptacle charger directly on the plug
};

struct Reading {
    std::int32_t cc1_mv = -1, cc2_mv = -1;   // -1 = no reading
    std::int32_t vbus_mv = -1;               // -1 = no power monitor: a missing VBUS is not proof of a source
    bool passive = false;                    // no Rd / Ra of ours on the lines, no sink inline
};

constexpr Topology classify(const Reading& r) {
    if (!r.passive || r.cc1_mv < 0 || r.cc2_mv < 0 || r.vbus_mv >= kVbusAttachedMv) return Topology::Unknown;
    const int rp = int(r.cc1_mv >= kRpMinMv) + int(r.cc2_mv >= kRpMinMv);
    return rp == 2 ? Topology::DirectReceptacle : rp == 1 ? Topology::CableSingleCc : Topology::NoSource;
}

// The topology a START judges. A port that pulses VBUS with no sink (pd::VbusPulse, pattern usb-a-sink-probe-pulse) is a USB-A
// port, so an A-to-C cable sits between it and the K2 whatever one sample of the lines read: no e-marker the spoof could stand in
// for, and the one-wire fallback would drop the identity ~0.5 s into the run anyway.
constexpr Topology start_topology(Topology read, bool vbus_pulsing) { return vbus_pulsing ? Topology::CableSingleCc : read; }

// Only a receptacle charger (or a topology we cannot judge) may run the spoof.
constexpr bool spoof_allowed(Topology t) { return t == Topology::DirectReceptacle || t == Topology::Unknown; }

constexpr const char* name(Topology t) {
    return strpack::names<"?",
        strpack::Of<Topology::Unknown, "unknown">, strpack::Of<Topology::NoSource, "none">,
        strpack::Of<Topology::CableSingleCc, "cable">, strpack::Of<Topology::DirectReceptacle, "direct">>(t);
}

// Peak of the last kSamples readings per line. A PLUS press (or any other coupling) sags a line for a few samples; the
// verdict follows the peak, so a one-off sag never turns a direct charger into a "cable". A line that really went
// idle (the charger was unplugged) leaves the window after kSamples samples, so a stale Direct does not linger.
class PeakWindow {
public:
    static constexpr std::size_t kSamples = 8;
    void clear() { n_ = 0; head_ = 0; }
    void add(std::int32_t cc1_mv, std::int32_t cc2_mv) {
        cc1_[head_] = cc1_mv; cc2_[head_] = cc2_mv;
        head_ = (head_ + 1) % kSamples;
        if (n_ < kSamples) ++n_;
    }
    std::size_t count() const { return n_; }
    std::int32_t cc1() const { return peak(cc1_); }
    std::int32_t cc2() const { return peak(cc2_); }
private:
    std::int32_t peak(const std::array<std::int32_t, kSamples>& a) const {
        std::int32_t best = -1;
        for (std::size_t i = 0; i < n_; ++i) best = std::max(best, a[i]);
        return best;
    }
    std::array<std::int32_t, kSamples> cc1_{}, cc2_{};
    std::size_t n_ = 0, head_ = 0;
};

// ---- the waiting classifier ------------------------------------------------------------------------
// One classifier for "a source waits on the line for a sink", from the Rp presence over time (the ADC's CC
// levels, sampled every UI tick; a line at/above kRpMinMv carries an Rp). A charger's Rp is steady; a dual-role
// port (a phone alone on the port) toggles its Rp open about every 50-100 ms while it looks for a partner
// (STATUS0 BC_LVL 3 <-> 0 in the trace, hardware 2026-11-10, connection matrix H13). The Source tab, the bottom
// bar and the remote state field all read this one verdict (fed by pd::Link::wait_kind).
enum class WaitKind : std::uint8_t {
    Unknown = 0,       // no history yet, the K2 not passive, or VBUS already up: no verdict
    NoSource,          // no Rp on either line over the recent window
    ChargerWaiting,    // Rp steady for >= kSteadyMs: a charger waiting for a sink
    DualRolePort,      // Rp present only part of the time, toggling: a dual-role port looking for a partner
};

class RpTrace {
public:
    static constexpr std::size_t kSamples = 48;      // ring of (time, rp) samples; at a 20 ms tick ~1 s of history
    static constexpr std::uint32_t kWindowMs = 800;  // how far back classify() looks
    static constexpr std::uint32_t kSteadyMs = 300;  // Rp steady this long = a charger waiting
    static constexpr std::uint32_t kToggleMs = 400;  // edges inside this span count as toggling
    static constexpr unsigned kToggleEdges = 3;      // this many edges in kToggleMs = a toggling port (an unplug is one edge)

    void clear() { n_ = 0; head_ = 0; }
    void add(std::uint32_t now_ms, bool rp_present) {
        t_[head_] = now_ms;
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << (head_ % 8));
        std::uint8_t &b = rp_[head_ / 8];
        b = static_cast<std::uint8_t>(rp_present ? b | bit : b & ~bit);
        head_ = static_cast<std::uint8_t>((head_ + 1) % kSamples);
        if (n_ < kSamples) ++n_;
    }
    std::size_t count() const { return n_; }

    // now_ms = the reference time (the newest sample on the device); vbus_up = VBUS at/above kVbusAttachedMv
    // (a source already feeds something: the lines are no longer an idle source's advertisement).
    WaitKind classify(std::uint32_t now_ms, bool vbus_up) const {
        if (vbus_up || n_ == 0) return WaitKind::Unknown;
        // The window, oldest first, read in place: the ring is in time order (head_ is the oldest slot once full), so the
        // samples inside the window are one run of m from `first`.
        const std::size_t oldest = head_ + kSamples - n_;
        std::size_t first = 0, m = 0;
        for (std::size_t i = 0; i < n_; ++i) {
            const std::uint32_t t = t_[(oldest + i) % kSamples];
            if (t <= now_ms && t + kWindowMs > now_ms && m++ == 0) first = oldest + i;
        }
        const auto t = [&](std::size_t i) { return t_[(first + i) % kSamples]; };
        const auto rp = [&](std::size_t i) { return (rp_[(first + i) % kSamples / 8] >> ((first + i) % kSamples % 8) & 1u) != 0; };
        if (m == 0 || t(m - 1) - t(0) < kSteadyMs) return WaitKind::Unknown;   // not enough history yet
        // Steady suffix: the oldest sample from which every sample still carries Rp.
        std::size_t i0 = 0;
        for (std::size_t i = m; i-- > 0;) if (!rp(i)) { i0 = i + 1; break; }
        if (i0 < m && t(m - 1) - t(i0) >= kSteadyMs) return WaitKind::ChargerWaiting;
        // Toggling: part of the window carries Rp and the line flips often enough (an unplug is a single edge).
        bool any_rp = false, all_rp = true;
        unsigned edges = 0;
        for (std::size_t i = 0; i < m; ++i) {
            any_rp = any_rp || rp(i);
            all_rp = all_rp && rp(i);
            if (i > 0 && t(i) + kToggleMs > now_ms && rp(i) != rp(i - 1)) ++edges;
        }
        if (any_rp && !all_rp && edges >= kToggleEdges) return WaitKind::DualRolePort;
        // No Rp in the recent steady span: nothing waits.
        bool rp_recent = false;
        for (std::size_t i = 0; i < m; ++i) if (t(i) + kSteadyMs > now_ms && rp(i)) rp_recent = true;
        if (!rp_recent) return WaitKind::NoSource;
        return WaitKind::Unknown;   // Rp seen recently but neither steady nor toggling: no verdict yet
    }

private:
    std::uint8_t n_ K2_BSS_INIT(0), head_ K2_BSS_INIT(0);
    std::array<std::uint8_t, kSamples / 8> rp_ K2_BSS_ZERO;   // a bit per sample: an Rp on the line
    std::array<std::uint32_t, kSamples> t_ K2_BSS_ZERO;       // its time
};

// ---- the slow dual-role toggle detector -----------------------------------------------------------
// A dual-role phone's Rp can be a current source that opens to only ~1.7 V on CC - under kRpMinMv, so the Rp
// presence trace above never sees it - and it toggles slowly (high ~500-600 ms, low ~300-400 ms, period ~1 s).
// Only a level that FALLS AND RISES again is a toggle: a steady level is never one, which also keeps the CC2
// bias net (~1.69 V with nothing attached, PLUS-coupled) out of the verdict. Edges count only between a low
// (< kLowMv) and a high (>= kHighMv) level (hysteresis: a mid-band level keeps the state), and the window
// spans several ~1 s periods.
class DrpTrace {
public:
    static constexpr std::size_t kMaxEdges = 12;      // edge ring; a ~1 s period gives <= ~5 edges in the window
    static constexpr std::uint32_t kWindowMs = 2500;  // spans >= 2 periods of a ~1.3 s toggle
    static constexpr std::int32_t kHighMv = 1200;     // a current-source Rp opens to ~1.7 V
    static constexpr std::int32_t kLowMv = 400;       // below this the line is idle / Ra-level
    static constexpr unsigned kMinRising = 2, kMinFalling = 2;   // it fell and rose again, twice

    void clear() { n_ = 0; head_ = 0; have_ = false; high_ = false; was_high_ = false; }
    void add(std::uint32_t now_ms, std::int32_t level_mv) {
        if (level_mv >= kHighMv) high_ = true;
        else if (level_mv < kLowMv) high_ = false;
        if (have_ && high_ != was_high_) {
            t_[head_] = now_ms;
            rising_[head_] = high_;
            head_ = static_cast<std::uint8_t>((head_ + 1) % kMaxEdges);
            if (n_ < kMaxEdges) ++n_;
        }
        was_high_ = high_;
        have_ = true;
    }
    // A dual-role toggle inside the window. A steady level (the CC2 bias net's ~1.69 V included) produces
    // no edges and is never a toggle; a single sag (a PLUS press) is one fall and one rise, not enough.
    bool toggling(std::uint32_t now_ms) const {
        unsigned rising = 0, falling = 0;
        const std::size_t oldest = (head_ + kMaxEdges - n_) % kMaxEdges;
        for (std::size_t i = 0; i < n_; ++i) {
            const std::size_t e = (oldest + i) % kMaxEdges;
            if (t_[e] <= now_ms && t_[e] + kWindowMs > now_ms) { if (rising_[e]) ++rising; else ++falling; }
        }
        return rising >= kMinRising && falling >= kMinFalling;
    }

private:
    std::uint8_t n_ K2_BSS_INIT(0), head_ K2_BSS_INIT(0);
    bool have_ K2_BSS_INIT(false), high_ K2_BSS_INIT(false), was_high_ K2_BSS_INIT(false);
    std::array<bool, kMaxEdges> rising_ K2_BSS_ZERO;          // the level after the edge is high
    std::array<std::uint32_t, kMaxEdges> t_ K2_BSS_ZERO;      // the edge's time
};

// The refusal the dialog shows, one row per line (no wrapping inside a row).
// k2-plain-begin: tests slice these and parse the source
inline constexpr std::array<const char*, 4> kRefusalLines = {
    "Spoof needs the charger",
    "plugged in the K2 directly",
    "(top port). Through a cable",
    "the cable itself answers.",
};
// The same message for the remote START (ct_start.py prints it as an error).
inline constexpr const char* kRefusalText =
    "spoof needs the charger plugged into the K2 directly (top port); through a cable the cable itself answers";
// The Refuse stage's USB-A variant (start_topology on a pulse train): its message for the remote START (k2_remote.py, the web
// start flow). The view's footer on that stage is kPulseFooter (ui_charger_test.cpp prints it packed), which tells the two apart.
inline constexpr const char* kPulseRefusalText =
    "the charger is a USB-A port (VBUS pulses with no sink); its A-to-C cable has no e-marker, so the spoof won't apply";
inline constexpr const char* kPulseFooter = "Skip spoof on USB-A";
// k2-plain-end

}  // namespace k2::raguard
