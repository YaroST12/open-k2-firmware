// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#pragma once
#include <cstdint>
#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_link.hpp"

namespace k2::trig {

// A release command is not proof that the source obeyed it. This monitor survives menu exit.
// It ends Safe (5 V verified), or Idle: VBUS stayed below vSafe0 for kDarkMs (the source is gone: a detach, an unplug, or
// no source at all), no VBUS reading for kBlindMs (power monitor offline, -1), or an explicit reset of an Unsafe one. While
// busy it refuses START and pd attach, so on a passive K2 nothing would ever put Rd back (HW 2026-11-30). Unsafe with VBUS
// up has no timeout.
class Release {
public:
    enum class State : uint8_t { Idle, Releasing, Safe, Unsafe };
    enum class End : uint8_t { None, NoSource, Timeout, Reset };   // why the last busy release went Idle
    // Must outlast a source's own reset dip. HW 2026-11-30 (two sink Hard Resets, 20 Hz VBUS): below 0.8 V for ~0.9 s
    // (0.45..1.45 s by the sample windows); spec worst case tSafe0V + tSrcRecover max + tSrcTurnOn is ~1.3 s.
    static constexpr uint32_t kDarkMs = 2000;
    static constexpr uint32_t kBlindMs = 15000;   // no reading at all: give the ports back rather than hold them for good
    void start(uint32_t now) {
        if (busy()) return;   // repeated cancel must not postpone the deadline
        state_ = State::Releasing;
        started_ = last_ = now;
        stable_ = false;
        gone_ = Gone::No;
    }
    // An explicit fc reset: a stuck Unsafe ends at once, whatever VBUS reads; a running window keeps its deadline.
    void reset(uint32_t now) {
        if (state_ == State::Unsafe) finish(End::Reset);
        else start(now);
    }
    void poll(uint32_t now, int mv, bool engines_idle) {
        if (state_ == State::Safe && (!pd::is_vsafe5(mv) || !engines_idle)) state_ = State::Idle;
        if (!busy()) return;
        const uint32_t gap = now - last_;
        last_ = now;
        // one streak, dark (0 V) or blind (no reading): a change of kind or a polling gap starts it over
        const Gone g = mv < 0 ? Gone::Blind : mv < pd::kVSafe0Mv ? Gone::Dark : Gone::No;
        if (g != gone_ || gap > 250) gone_since_ = now;
        gone_ = g;
        if (g == Gone::Dark && now - gone_since_ >= kDarkMs) { finish(End::NoSource); return; }
        if (g == Gone::Blind && now - gone_since_ >= kBlindMs) { finish(End::Timeout); return; }
        if (pd::is_vsafe5(mv) && engines_idle) {
            if (!stable_ || gap > 250) { stable_ = true; stable_since_ = now; }
            if (now - stable_since_ >= 500) { state_ = State::Safe; return; }
        } else stable_ = false;
        if (state_ == State::Releasing && now - started_ >= 8000) state_ = State::Unsafe;
    }
    bool busy() const { return state_ == State::Releasing || state_ == State::Unsafe; }
    State state() const { return state_; }
    End end() const { return end_; }
private:
    enum class Gone : uint8_t { No, Dark, Blind };
    void finish(End why) { state_ = State::Idle; end_ = why; }
    // The one instance is Ui::fc_release_ in the .bss global Ui; State::Idle, End::None and Gone::No are 0.
    State state_ K2_BSS_ZERO;
    uint32_t started_ K2_BSS_ZERO, last_ K2_BSS_ZERO, stable_since_ K2_BSS_ZERO, gone_since_ K2_BSS_ZERO;
    bool stable_ K2_BSS_ZERO;
    Gone gone_ K2_BSS_ZERO;
    End end_ K2_BSS_ZERO;
};
}  // namespace k2::trig
