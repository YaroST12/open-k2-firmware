// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Change events: the K2 tells a host WHAT changed (cards, a run, settings, ...) instead of the host polling for it (remote
// command 0x10 EVENTS, remote_proto.hpp; tools/web/k2proto.js K2Remote.onChange, tools/k2_remote.py events).
//
// Any code marks a change with mark(bits) (one atomic OR, safe from an ISR, never blocks). Nothing is sent until a host
// arms the events with EVENTS [1]; then the main loop flushes the collected bits as one unsolicited report at most every
// kGapMs, from its own slot after the remote responses (a response or a screenshot / ripple stream is never split: those
// run to their end inside the pass). Pure code, host-tested in tests/test_change_events.cpp.
//
// Report (64 bytes, zero padded; shaped like a response so a host parses both alike, but its own first byte, which old
// hosts drop: they keep 0xA6 responses and ASCII log text only):
//   A8 4B kind seq 00 len payload(len)
//   kind 1 = change, payload bits(1) (kCards...kResync); a later firmware may append bytes, a host reads what it knows.
//   seq counts the change reports from boot and wraps at 256: EVENTS answers the last one sent, so the host sees a report
//   it missed (seq jumped) and a K2 that rebooted (EVENTS re-arm finds the events off).
//
// Session rule: arming records the route of the arming request (HID or WebUSB) and reports only go out while the reply
// route is that one (a request from another host moves it for a moment; the bits wait). Every request from any host keeps
// the session alive; kTimeoutMs without one ends it, so a closed page leaves the port as it found it.
// One subscriber: a second host's arm takes the route over, and an off from any host ends the session for all.
// The contract signature is not taken while a run or tool owns the ports (its steps are not changes; the run bit covers it).
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace k2::events {

// The change bits (one byte on the wire).
inline constexpr std::uint8_t kCards = 1u << 0;      // a card saved or merged, renamed, deleted, its VID/PID set; the store scrubbed
inline constexpr std::uint8_t kRun = 1u << 1;        // a charger-test or PD Spec run started, ended or was stopped
inline constexpr std::uint8_t kPdSpec = 1u << 2;     // a PD Spec section or run file saved to a card (or its run seen again)
inline constexpr std::uint8_t kContract = 1u << 3;   // the PD contract, the source caps or the attach state changed (not during a run or tool)
inline constexpr std::uint8_t kSettings = 1u << 4;   // a Settings row or a saved preference changed (on the K2 or remotely)
inline constexpr std::uint8_t kCables = 1u << 5;     // the saved-cable (e-marker) library changed
inline constexpr std::uint8_t kTwins = 1u << 6;      // a device twin saved, renamed or deleted
inline constexpr std::uint8_t kResync = 1u << 7;     // re-read everything

inline constexpr std::uint8_t kSync = 0xA8, kSync2 = 0x4B, kKindChange = 1;
inline constexpr std::size_t kReportBytes = 64, kHeader = 6;
inline constexpr std::uint32_t kGapMs = 100;       // the flush and the observers run at most this often
inline constexpr std::uint32_t kTimeoutMs = 30000; // no request for this long ends the session
inline constexpr std::size_t kObservers = 2;       // signature slots (observe())

// EVENTS ops (first payload byte) and the 4-byte reply: on(1) seq(1) was_on(1) bits(1, the bits this build reports).
inline constexpr std::uint8_t kOpStatus = 0, kOpArm = 1, kOpOff = 2;
inline constexpr std::size_t kReplyBytes = 4;

class Hub {
public:
    void mark(std::uint8_t bits) { pending_.fetch_or(bits, std::memory_order_relaxed); }

    // Arm (or keep armed) on `route`: fresh bits and observers when it was off. Returns whether it was on.
    bool arm(std::uint8_t route, std::uint32_t now) {
        const bool was = on_;
        if (!was) {
            pending_.store(0, std::memory_order_relaxed);
            primed_ = 0;
            tick_ = now - kGapMs;   // the first tick runs at once (it primes the observers)
        }
        on_ = true;
        route_ = route;
        last_rx_ = now;
        return was;
    }
    void off() {
        on_ = false;
        pending_.store(0, std::memory_order_relaxed);
    }
    void touch(std::uint32_t now) { last_rx_ = now; }   // any request from a host
    bool on() const { return on_; }
    std::uint8_t seq() const { return seq_; }
    std::uint8_t route() const { return route_; }

    // A tick is due: armed, kGapMs since the last one. Ends a session whose host went quiet (false then).
    bool tick(std::uint32_t now) {
        if (!on_) return false;
        if (static_cast<std::uint32_t>(now - last_rx_) > kTimeoutMs) {
            off();
            return false;
        }
        if (static_cast<std::uint32_t>(now - tick_) < kGapMs) return false;
        tick_ = now;
        return true;
    }

    // A state signature of slot `i` (run, contract): a different value than the last tick's marks `bit`. The first value
    // after arming only primes the slot.
    void observe(std::size_t i, std::uint32_t sig, std::uint8_t bit) {
        const auto m = static_cast<std::uint8_t>(1u << i);
        if ((primed_ & m) && sig_[i] != sig) mark(bit);
        sig_[i] = sig;
        primed_ = static_cast<std::uint8_t>(primed_ | m);
    }

    // The change report of this tick into `out` when bits are pending and `can_send` (room on the IN queue, the arming
    // route current, no push session owning the pipe); otherwise the bits wait for a later tick.
    bool take(bool can_send, std::span<std::uint8_t, kReportBytes> out) {
        if (!on_ || !can_send) return false;
        const std::uint8_t bits = pending_.exchange(0, std::memory_order_relaxed);
        if (bits == 0) return false;
        for (std::uint8_t& b : out) b = 0;
        out[0] = kSync;
        out[1] = kSync2;
        out[2] = kKindChange;
        out[3] = ++seq_;
        out[5] = 1;
        out[kHeader] = bits;
        return true;
    }

private:
    std::atomic<std::uint8_t> pending_{0};
    bool on_ = false;
    std::uint8_t seq_ = 0, route_ = 0, primed_ = 0;
    std::uint32_t last_rx_ = 0, tick_ = 0;
    std::uint32_t sig_[kObservers] = {};
};

// The firmware's one hub (src/core/change_events.cpp).
Hub& hub();
// Marks a change from anywhere (main loop or ISR).
void mark(std::uint8_t bits);
// EVENTS request: `op` on `route` at `now`; fills the kReplyBytes reply. Unknown op: false (BadArg), nothing changed.
bool command(std::uint8_t op, std::uint8_t route, std::uint32_t now, std::span<std::uint8_t, kReplyBytes> out);

}  // namespace k2::events
