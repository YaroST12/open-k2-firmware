// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The bench supply: a voltage at the K2's own monitor and a current limit, over the PPS or AVS object that covers them. Pure
// logic (tests/test_guard_supply.cpp). The sink engine keeps the contract alive; this picks the object and moves the Request.
//
// CV: after each Request it waits kSettleMs, takes the mean of kWindow samples and moves the trim by the error, in the object's
// steps, with one step of dead band; a window the load moved in is not judged. The trim stops at +-kTrimPct of the setpoint; with no load the Request never goes more than
// two steps above the setpoint, and a load that leaves takes the trim back at once.
// CC: the source's own limit first (the PPS operating current; a source need not limit below kPpsMinMa). While it limits, the trim
// holds. When the current still passes the limit, the voltage walks down, and back up as the load eases.
// A new list from the source (after the K2's own vendor chain, a source sharing its power): the level is picked again from it
// when it gives the same voltage and no less of the current asked for, and the run goes on; else it ends.
#pragma once

#include <cstdint>

#include "k2/guard/types.hpp"

namespace k2::guard {

enum class SupplyState : std::uint8_t { Off, Attach, List, Set, On };
enum class Mode : std::uint8_t { None, Cv, Cc };
enum class End : std::uint8_t {
    None, User, NoSource, NoLevel, Refused, ListChanged, SourceReset, Lost, Busy, HostGone, Fuse, NoMeter, Reboot, Limit,
    Inline   // another sink made its own contract with the source: the output is no longer the K2's
};

struct Level {
    std::uint8_t pos = 0;                 // 0 = nothing fits
    pd::PdoType type = pd::PdoType::Unknown;
    std::uint16_t mv = 0, ma = 0;         // what the object gives for the setpoint
    std::uint16_t lo = 0, hi = 0, step = 0;   // step 0 = a fixed level
};
// The object for a setpoint: a range that covers it (enough current first, then PPS before AVS, then the most current), else the
// highest fixed level at or under the setpoint. Never a level above it.
Level pick(const Facts& f, std::uint16_t mv, std::uint16_t ma);

inline constexpr std::uint16_t kSetMinMv = 3300, kSetMinMa = 100, kSetMaxMa = 6000, kPpsMinMa = 1000;

class Supply {
public:
    static constexpr std::uint32_t kAttachMs = 12000, kListMs = 5000, kSetMs = 8000, kLostMs = 500, kSettleMs = 300;
    static constexpr int kWindow = 10;
    static constexpr std::int32_t kTrimPct = 5, kNoLoadMa = 100, kSteadyMv = 200;

    void set(std::uint16_t mv, std::uint16_t ma, const Facts& f);    // on, or a new setpoint
    void end(End why) { if (state_ != SupplyState::Off) { state_ = SupplyState::Off; end_ = why; mode_ = Mode::None; } }
    void mark(End why) { end_ = why; }
    Act poll(const Facts& f);
    void refused(bool busy);

    bool on() const { return state_ != SupplyState::Off; }
    SupplyState state() const { return state_; }
    Mode mode() const { return mode_; }
    End why() const { return end_; }
    const Level& level() const { return lv_; }
    std::uint16_t set_mv() const { return set_mv_; }
    std::uint16_t set_ma() const { return set_ma_; }
    std::uint16_t goal_mv() const { return goal_; }                  // the setpoint, or the fixed level taken for it
    std::uint16_t req_mv() const { return req_; }
    std::int32_t trim_mv() const { return trim_; }
    std::int32_t walk_mv() const { return walk_; }
    std::int32_t mean_mv() const { return mean_mv_; }
    std::uint16_t requests() const { return requests_; }
    std::uint32_t settle_ms() const { return settle_ms_; }           // the setpoint's Request -> the first window inside the dead band, 0 = not yet

private:
    Act request(std::int32_t mv, const Facts& f);
    bool repick(const Facts& f);
    Act regulate(const Facts& f);
    std::int32_t bound(std::int32_t mv, bool no_load) const;
    SupplyState state_ = SupplyState::Off;
    Mode mode_ = Mode::None;
    End end_ = End::None;
    bool sent_ = false, in_flight_ = false, no_ = false, moving_ = false;
    std::uint8_t n_ = 0, refusals_ = 0;
    std::uint16_t set_mv_ = 0, set_ma_ = 0, goal_ = 0, req_ = 0, requests_ = 0, resets_ = 0;
    std::uint32_t at_ = 0, set_at_ = 0, ready_at_ = 0, lost_at_ = 0, hold_until_ = 0, list_ = 0, settle_ms_ = 0;
    std::int32_t first_mv_ = 0, trim_ = 0, walk_ = 0, sum_mv_ = 0, sum_ma_ = 0, mean_mv_ = 0;
    Level lv_{};
};

}  // namespace k2::guard
