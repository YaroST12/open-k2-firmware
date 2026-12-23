// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard: rules over the power monitor's samples, one trip, one cut. Pure logic over values (host-tested in
// tests/test_guard.cpp); src/guard/guard_hw.cpp feeds it the facts and carries out the one action a poll returns.
//
//   Fuse     over-voltage, under-voltage, over-current (a fast threshold and a delayed one), over-power. Latches off.
//   Limiter  ends a charge at an energy, a charge, a time or a tail current; the first one wins.
//   Supply   k2/guard/supply.hpp: a voltage and a current limit held over PPS or AVS, always under a fuse of its own.
//   Cut      stops the source the way its owner allows and proves it on VBUS and the current.
//
// What the K2 can do depends on who holds the contract (docs/hardware/K2.md section 11): its own contract goes to 5 V and then
// the Rd opens; a fast-charge source falls to 5 V and stays there; behind a sink that sits inline only an alarm is certain,
// a reset drops VBUS for a moment and the sink may charge again.
//
// The reaction time is the sampling: one sample per main-loop pass (kSampleMs), one per kFastMs inside a long redraw, more when a
// flash write holds the loop. The longest gap seen since arming is kept (Fuse::gap_ms) and shown.
#pragma once

#include <array>
#include <cstdint>

#include "k2/guard/supply.hpp"
#include "k2/guard/types.hpp"

namespace k2::guard {

// ---- Fuse ------------------------------------------------------------------------------------------------------------------
enum class Trip : std::uint8_t { None, Ov, Uv, OcFast, Oc, Op };
inline constexpr std::uint8_t kFuseInverse = 1;      // the delayed over-current is inverse-time: the delay is the one at 2x the limit
inline constexpr std::uint8_t kFuseResetInline = 2;  // inline: reset the link instead of the alarm alone (a confirmed choice)

struct FuseCfg {
    std::uint8_t flags = 0;
    std::uint8_t fast_pct = 150;       // the fast threshold, percent of the current limit (150..200), no delay of its own
    std::uint8_t retries = 0;          // 0 = latch off; else re-attach at the held level this many times (never after an over-voltage)
    std::uint8_t retry_s = 10;
    std::uint16_t ov_mv = 0, uv_mv = 0, oc_ma = 0, op_dw = 0;   // 0 = rule off; op_dw in 0.1 W
    std::uint16_t delay_ms = 100;      // over-current and over-power; at or under one sample = the first sample over
    std::uint16_t blank_ms = 500;      // inrush window after an attach and a level change: over-voltage alone is judged
};
bool valid(const FuseCfg& c);

class Fuse {
public:
    void arm(const FuseCfg& c, std::uint32_t now);
    void off() { state_ = State::Off; }
    void blank(std::uint32_t now) { blank_ = true; blank_at_ = now; }
    // The next arm lowers the over-voltage line under an output that still has to come down: the old line holds until VBUS is
    // under the new one, kOvHoldMs at most.
    void rearm_lower(const FuseCfg& c, std::uint32_t now);
    // A start below 5 V: the attach's 5 V is no over-voltage. Holds the line at least this high, from now.
    void hold_ov(std::uint16_t mv, std::uint32_t now);
    void forget_uv() { uv_seen_ = false; }                              // the output went off on purpose
    Trip sample(std::uint32_t now, std::int32_t mv, std::int32_t ma);   // a trip once, at its sample; ma is a magnitude
    enum class State : std::uint8_t { Off, Armed, Tripped };
    State state() const { return state_; }
    bool armed() const { return state_ == State::Armed; }
    Trip why() const { return why_; }
    std::int32_t trip_mv() const { return trip_mv_; }
    std::int32_t trip_ma() const { return trip_ma_; }
    std::uint32_t over_ms() const { return over_ms_; }   // first sample over the rule -> the trip
    std::uint32_t gap_ms() const { return gap_ms_; }     // the longest time between two samples since arming
    const FuseCfg& cfg() const { return cfg_; }
    static constexpr std::uint32_t kOvHoldMs = 8000;

private:
    Trip trip(Trip t, std::uint32_t now, std::uint32_t since, std::int32_t mv, std::int32_t ma);
    State state_ = State::Off;
    Trip why_ = Trip::None;
    bool blank_ = false, uv_seen_ = false, oc_over_ = false, op_over_ = false;
    std::uint8_t uv_n_ = 0;
    std::uint16_t ov_hold_ = 0;
    std::uint32_t last_ = 0, blank_at_ = 0, ov_hold_at_ = 0, oc_acc_ = 0, oc_at_ = 0, op_at_ = 0, uv_at_ = 0;
    std::uint32_t over_ms_ = 0, gap_ms_ = 0;
    std::int32_t trip_mv_ = 0, trip_ma_ = 0;
    FuseCfg cfg_{};
};

// ---- Charge limiter --------------------------------------------------------------------------------------------------------
enum class Stop : std::uint8_t { None, Energy, Charge, Time, Tail, User, Reboot, Fuse };

struct LimitCfg {
    std::uint32_t mwh = 0, mah = 0, secs = 0;                    // 0 = rule off
    std::uint16_t tail_ma = 0, start_ma = 1000, tail_s = 60;     // tail_ma 0 = rule off
    std::uint8_t flags = 0;                                      // kFuseResetInline
};
bool valid(const LimitCfg& c);

class Limiter {
public:
    void arm(const LimitCfg& c, std::uint32_t now);
    void end(Stop why) { if (on_) { on_ = false; why_ = why; } }
    void mark(Stop why) { why_ = why; }
    Stop sample(std::uint32_t now, std::int32_t mv, std::int32_t ma, bool meter);   // the rule reached, every sample until end()
    bool on() const { return on_; }
    Stop why() const { return why_; }
    std::uint32_t uwh() const;
    std::uint32_t uah() const;
    std::uint32_t secs() const { return ms_ / 1000u; }
    bool peak() const { return peak_; }                          // the start level was held: the tail rule is live
    std::uint32_t tail_ms() const { return tail_ms_; }
    const LimitCfg& cfg() const { return cfg_; }
    static constexpr std::uint32_t kGapMs = 500;      // a longer gap counts as this much
    static constexpr std::uint32_t kPeakMs = 2000;    // the start level held this long arms the tail rule
    static constexpr std::uint32_t kSpikeMs = 1000;   // time above the tail level that does not restart its run ...
    static constexpr std::uint32_t kCalmMs = 5000;    // ... and the quiet time that gives this allowance back

private:
    bool on_ = false, peak_ = false;
    Stop why_ = Stop::None;
    std::uint32_t last_ = 0, ms_ = 0, hi_ms_ = 0, tail_ms_ = 0, spike_ms_ = 0, calm_ms_ = 0;
    std::uint64_t uj_ = 0, mams_ = 0;
    LimitCfg cfg_{};
};

// ---- Cut -------------------------------------------------------------------------------------------------------------------
// Who holds a link the K2 sits inline on (or may): a decoded contract, or a CC line in Rp that no fast-charge session
// explains, is PD and takes a Hard Reset (an unanswered one harms nothing). D+/D- is clamped where a fast-charge session
// is seen or no CC line could carry a reset, and by Cut after a Hard Reset that left VBUS up.
constexpr Own inline_own(bool contract, bool fc_session, bool cc_rp) {
    return contract || (cc_rp && !fc_session) ? Own::InlinePd : Own::InlineDpdm;
}

// Off: no voltage and no current. At5V: the source is at 5 V and cannot be cut further. Alarm: nothing was sent (inline).
// GaveUp: the inline resets are used up and current still flows. Failed: VBUS stayed above 5.5 V.
enum class CutState : std::uint8_t { Idle, Release, Detach, FcRelease, Clamp, Pause, Off, At5V, Alarm, GaveUp, Failed };

class Cut {
public:
    void start(Own own, bool reset_inline, bool dead, std::uint32_t now);   // dead: no voltage and no current already
    void clear() { state_ = CutState::Idle; }
    // The rule was switched off: an inline cycle sends no more resets. A cut of the K2's own output finishes.
    void stop() { if (resetting()) clear(); }
    bool resetting() const {
        return (state_ == CutState::Clamp || state_ == CutState::Pause) && (own_ == Own::InlinePd || own_ == Own::InlineDpdm);
    }
    Act poll(const Facts& f);
    bool busy() const { return state_ >= CutState::Release && state_ <= CutState::Pause; }
    CutState state() const { return state_; }
    std::uint8_t resets() const { return tries_; }
    std::uint32_t took_ms() const { return took_; }   // start -> the proven end state
    static constexpr std::uint32_t kReleaseMs = 600, kDetachMs = 5000, kRetryMs = 500, kFcMs = 3000, kClampMs = 2000, kProofMs = 100;
    static constexpr std::uint8_t kResets = 3;
    static constexpr std::uint16_t kPauseS[kResets] = {10, 30, 90};   // after each inline reset, before looking at the current again
    static bool dead(const Facts& f) { return f.meter && f.mv < kOffMv && f.ma < kOffMa; }
    static constexpr std::int32_t kOffMv = 2000, kOffMa = 50, kFlowMa = 100;

private:
    void go(CutState s, std::uint32_t now) { state_ = s; at_ = now; sent_ = false; proof_ = false; }
    void done(CutState s, std::uint32_t now) { state_ = s; took_ = now - start_; }
    bool proven(bool ok, std::uint32_t now);
    CutState state_ = CutState::Idle;
    Own own_ = Own::None;
    bool sent_ = false, proof_ = false, dipped_ = false;   // dipped_: VBUS went away since the last inline reset
    std::uint8_t tries_ = 0;
    std::uint32_t at_ = 0, start_ = 0, sent_at_ = 0, proof_at_ = 0, took_ = 0;
};

// What the banner may claim of a finished cut, true of the ports as they are: Stopped = behind a reset link the current
// stayed away (the K2 switched nothing off); Nothing = nothing is left to do.
enum class Say : std::uint8_t { Off, Stopped, At5V, Unplug, Nothing };
constexpr Say say_of(CutState s, std::uint8_t resets, std::int32_t ma) {
    if (s == CutState::Off) return resets ? Say::Stopped : Say::Off;
    if (s == CutState::At5V) return Say::At5V;
    return s != CutState::Failed && ma < Cut::kFlowMa ? Say::Nothing : Say::Unplug;
}

// Which rule ended the output by itself: what the banner opens with. None = nothing to say (the user's own "off").
enum class Rule : std::uint8_t { None, Fuse, Limit, Supply };
class Service;
Rule ended_rule(const Service& s);

// ---- The service -----------------------------------------------------------------------------------------------------------
enum class Res : std::uint8_t { Ok, Busy, BadArg, NeedConfirm, Tripped, NoMeter, Inline, NotOn };

struct TracePoint { std::uint16_t mv, ma, dt_ms; };
inline constexpr int kTracePre = 16, kTracePost = 8;

class Service {
public:
    // One main-loop pass. At most one action comes back; the caller carries it out and reports a Request's or Attach's error with
    // refused().
    Act poll(const Facts& f);
    // Between two passes (a long redraw): the fuses alone. True = tripped: the caller asks 5 V at once, poll() does the rest.
    bool fast(std::uint32_t now, std::int32_t mv, std::int32_t ma);
    bool wants_fast() const { return fuse_.armed() || sfuse_.armed(); }
    void refused(bool busy) { supply_.refused(busy); }

    Res fuse_arm(const FuseCfg& c, bool confirm);
    void fuse_off();                       // disarms, clears a trip and ends the inline resets still to come
    void fuse_reset();                     // clears a trip of either fuse; the user's fuse is armed again
    Res limit_arm(const LimitCfg& c, bool confirm);
    void limit_off();
    // On, or a new setpoint while on. Above 5 V and above the setpoint in force the caller must have the confirm.
    Res supply_set(std::uint16_t mv, std::uint16_t ma, bool confirm);
    void supply_off(End why = End::User);
    void stop() { supply_off(End::User); }                 // the host's stop / a lost lease
    void rebooted(std::uint8_t what);                      // kMark* bits a warm reset kept: they ended, and say so
    std::uint8_t marks() const;                            // what a reboot would end now

    bool latched() const { return fuse_.state() == Fuse::State::Tripped || sfuse_.state() == Fuse::State::Tripped; }
    // The current through the K2 is a load on the K2's own output, not a sink that brought its own contract: a supply, or an
    // armed fuse or limit over the K2's own contract, up to the end of its cut and through a retry. pd::Link latches "inline" on any
    // current above 50 mA otherwise, which drops the Rd under the load. A far sink's Request still latches (own = Inline*).
    // Called once after each poll().
    bool own_output();
    bool holds() const { return latched() || supply_.on(); }   // nobody else may move the output
    bool supply_latched() const { return sfuse_.state() == Fuse::State::Tripped; }
    const Fuse& fuse() const { return fuse_; }
    const Fuse& supply_fuse() const { return sfuse_; }
    const Limiter& limiter() const { return lim_; }
    const Supply& supply() const { return supply_; }
    const Cut& cut() const { return cut_; }
    const Facts& facts() const { return f_; }
    std::uint8_t retries_done() const { return retries_; }
    bool retry_waiting() const { return retry_wait_; }
    bool rebooted_fuse() const { return reboot_fuse_; }
    int trace(TracePoint* out) const;      // oldest first; the trip is point trace_trip()
    int trace_trip() const { return trip_n_; }
    static constexpr std::uint8_t kMarkFuse = 1, kMarkLimit = 2, kMarkSupply = 4;

private:
    void arm_supply_fuse(std::uint32_t now, bool fresh);
    void begin_cut(Own own, bool reset_inline);
    void end_supply(End why);              // the state and its fuse only, no cut
    void push(std::uint32_t now, std::int32_t mv, std::int32_t ma);
    Trip judge(std::uint32_t now, std::int32_t mv, std::int32_t ma);
    bool pending_ = false, retry_wait_ = false, raise_ = false, reboot_fuse_ = false, host_ = false, live_ = false, own_trip_ = false, out_ = false;
    std::uint8_t retries_ = 0, n_ = 0, head_ = 0, post_ = 0, trip_n_ = 0;
    std::uint16_t r_mv_ = 0, held_mv_ = 0, held_ma_ = 0, goal_ = 0;
    std::uint32_t retry_at_ = 0, seen_at_ = 0, meter_at_ = 0;
    Fuse fuse_, sfuse_;
    Limiter lim_;
    Cut cut_;
    Supply supply_;
    Facts f_{};
    std::array<TracePoint, kTracePre + kTracePost> ring_{};
};

}  // namespace k2::guard
