// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#pragma once
#include <cstdint>
#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_link.hpp"

namespace k2::trig {

// A release command is not proof that the source obeyed it. This monitor survives menu exit.
// It ends Safe (5 V verified), or Idle once VBUS has stayed below vSafe0 for kDarkMs: the source is gone (a detach, an unplug,
// or no source at all). While busy it refuses START and pd attach, so on a passive K2 nothing would ever put Rd back (HW
// 2026-11-30). Unsafe (VBUS up but not 5 V) has no timeout; -1 (no power monitor) is unknown, not dark.
class Release {
public:
    enum class State : uint8_t { Idle, Releasing, Safe, Unsafe };
    static constexpr uint32_t kDarkMs = 2000;   // longer than a source's own reset dip (PD Hard Reset: tSrcRecover + turn-on)
    void start(uint32_t now) {
        if (busy()) return;   // repeated cancel must not postpone the deadline
        state_ = State::Releasing;
        started_ = last_ = now;
        stable_ = dark_ = false;
    }
    // An explicit fc reset: a stuck Unsafe measures again from now; a running window keeps its deadline.
    void rearm(uint32_t now) {
        if (state_ == State::Unsafe) state_ = State::Idle;
        start(now);
    }
    void poll(uint32_t now, int mv, bool engines_idle) {
        if (state_ == State::Safe && (!pd::is_vsafe5(mv) || !engines_idle)) state_ = State::Idle;
        if (!busy()) return;
        const uint32_t gap = now - last_;
        last_ = now;
        if (mv >= 0 && mv < pd::kVSafe0Mv) {
            if (!dark_ || gap > 250) { dark_ = true; dark_since_ = now; }
            if (now - dark_since_ >= kDarkMs) { state_ = State::Idle; return; }
        } else dark_ = false;
        if (pd::is_vsafe5(mv) && engines_idle) {
            if (!stable_ || gap > 250) { stable_ = true; stable_since_ = now; }
            if (now - stable_since_ >= 500) { state_ = State::Safe; return; }
        } else stable_ = false;
        if (state_ == State::Releasing && now - started_ >= 8000) state_ = State::Unsafe;
    }
    bool busy() const { return state_ == State::Releasing || state_ == State::Unsafe; }
    State state() const { return state_; }
private:
    // The one instance is Ui::fc_release_ in the .bss global Ui; State::Idle is 0.
    State state_ K2_BSS_ZERO;
    uint32_t started_ K2_BSS_ZERO, last_ K2_BSS_ZERO, stable_since_ K2_BSS_ZERO, dark_since_ K2_BSS_ZERO;
    bool stable_ K2_BSS_ZERO, dark_ K2_BSS_ZERO;
};
}  // namespace k2::trig
