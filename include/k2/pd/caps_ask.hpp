// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// One Get_Source_Cap after the source read a presented cable, and the wait for its answer. A charger may gate a list on the cable
// (OnePlus 120W: 20 V 3.25 A and PPS 5.1 A only behind a 5 A cable) yet send its first Source_Capabilities of the attach without it,
// and the cable-gated list only answers a later Get_Source_Cap (hardware 2026-12-12). Pure sequencing over values: the caller sends
// the message (the sink's gated ask) and reports its result with sent().
#pragma once
#include <cstdint>

#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::pd {

inline constexpr std::uint32_t kCapsAskBusyMs = 1000;   // a Busy sink (its re-request still out) is retried this long
inline constexpr std::uint32_t kCapsAskMs = 1500;       // the answer and the sink's Request on it: Ready again within this

class CapsAsk {
public:
    // Fresh: the source answered (a new Source_Capabilities) and the sink is Ready on it. Unanswered: sent, no answer in kCapsAskMs.
    // Refused: the sink would not send it (Busy past kCapsAskBusyMs, or refused outright). Skipped: nothing to ask (BadChoice).
    enum class End : std::uint8_t { None, Fresh, Unanswered, Refused, Skipped };
    struct In {
        std::uint32_t now = 0;
        std::uint32_t caps_rx = 0;   // Source_Capabilities messages received so far
        bool ready = false;          // the sink holds a Ready contract, no Request in flight
    };
    void begin(std::uint32_t now) { on_ = true; sent_ = false; t_ = now; end_ = End::None; }
    void cancel() { on_ = false; }
    bool active() const { return on_; }
    bool due() const { return on_ && !sent_; }   // the caller asks now and reports with sent()
    End end() const { return end_; }

    void sent(Err e, const In& in) {
        if (!due()) return;
        if (e == Err::Ok) { sent_ = true; rx0_ = in.caps_rx; t_ = in.now; return; }
        if (e == Err::BadChoice) { finish(End::Skipped); return; }
        if (e == Err::Busy && in.now - t_ < kCapsAskBusyMs) return;
        finish(End::Refused);
    }
    // After sent(Ok): None while the answer is awaited, then how the ask ended (once; active() is false from then on).
    End poll(const In& in) {
        if (!on_ || !sent_) return End::None;
        const bool answered = in.caps_rx != rx0_;
        if (answered && in.ready) return finish(End::Fresh);
        if (in.now - t_ < kCapsAskMs) return End::None;
        return finish(answered ? End::Fresh : End::Unanswered);
    }

private:
    End finish(End e) { on_ = false; end_ = e; return e; }
    bool on_ K2_BSS_INIT(false), sent_ K2_BSS_INIT(false);
    End end_ K2_BSS_INIT(End::None);
    std::uint32_t t_ K2_BSS_INIT(0), rx0_ K2_BSS_INIT(0);
};

}  // namespace k2::pd
