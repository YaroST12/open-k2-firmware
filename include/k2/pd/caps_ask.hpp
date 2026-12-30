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

inline constexpr std::uint32_t kCapsAskSettleMs = 800;   // the contract held and the source's cable talk quiet this long before the ask
inline constexpr std::uint32_t kCapsAskHoldMs = 3000;    // a line never that quiet is asked anyway at this bound
inline constexpr std::uint32_t kCapsAskBusyMs = 1000;    // a Busy sink is retried this long
inline constexpr std::uint32_t kCapsAskMs = 1500;        // the answer and the sink's Request on it: Ready again within this

// The known-good asks came after the source's follow-up traffic (the re-read's ~1.3 s, the Link's SOP' quiet + 800 ms): one sent on
// PS_RDY may land inside the source's cable exchange and be answered with the first list again (or break a vendor chain).
class CapsAsk {
public:
    // Fresh: the source answered (a new Source_Capabilities) and the sink is Ready on it. Unanswered: sent, no answer in kCapsAskMs.
    // Refused: the sink would not send it (Busy past kCapsAskBusyMs, or refused outright). Skipped: nothing to ask (BadChoice).
    enum class End : std::uint8_t { None, Fresh, Unanswered, Refused, Skipped };
    struct In {
        std::uint32_t now = 0;
        std::uint32_t caps_rx = 0;   // Source_Capabilities messages received so far
        bool ready = false;          // the sink holds a Ready contract with caps
        bool quiet = true;           // no SOP' message to the armed spoof for pd::kSopQuietMs
        bool chain_done = false;     // the source's vendor chain and the list behind it are over (Sink::chain_settled): nothing to wait for
    };
    // stood: how long the contract has already been held at now (it counts towards kCapsAskSettleMs while the cable talk is quiet).
    void begin(std::uint32_t now, std::uint32_t stood = 0) { on_ = true; sent_ = tried_ = settling_ = false; t_ = now; stood_ = stood; end_ = End::None; }
    void cancel() { on_ = false; }
    bool active() const { return on_; }
    bool due() const { return on_ && !sent_; }   // the caller asks once ripe() and reports with sent()
    End end() const { return end_; }
    std::uint32_t begun() const { return t_; }   // while due(): when begin() was called

    // Before the ask: the contract Ready and the line quiet for kCapsAskSettleMs (or the vendor chain seen to its end), or kCapsAskHoldMs
    // since begin().
    bool ripe(const In& in) {
        if (in.ready && in.chain_done) return true;
        if (in.ready && in.quiet) {
            if (!settling_) { settling_ = true; since_ = in.now - stood_; }
            if (in.now - since_ >= kCapsAskSettleMs) return true;
        } else {
            settling_ = false; stood_ = 0;
        }
        return in.now - t_ >= kCapsAskHoldMs;
    }
    void sent(Err e, const In& in) {
        if (!due()) return;
        if (!tried_) { tried_ = true; busy_t_ = in.now; }
        if (e == Err::Ok) { sent_ = true; rx0_ = in.caps_rx; t_ = in.now; return; }
        if (e == Err::BadChoice) { finish(End::Skipped); return; }
        if (e == Err::Busy && in.now - busy_t_ < kCapsAskBusyMs) return;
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
    bool on_ K2_BSS_INIT(false), sent_ K2_BSS_INIT(false), tried_ K2_BSS_INIT(false), settling_ K2_BSS_INIT(false);
    End end_ K2_BSS_INIT(End::None);
    std::uint32_t t_ K2_BSS_INIT(0), rx0_ K2_BSS_INIT(0), busy_t_ K2_BSS_INIT(0), since_ K2_BSS_INIT(0), stood_ K2_BSS_INIT(0);
};

}  // namespace k2::pd
