// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power a charger gives now against the most it has given on this attach, and why it is less. Pure logic, host-tested in
// tests/test_power_cut.cpp; it reads what the driver holds and asks nothing. Two sources tell the watts, each against its own past:
//   Source_Info            the port's present power (a charger that refuses the question never tells)
//   Source_Capabilities    the best fixed level: ranges come and go with a vendor exchange, the fixed levels stay
// The Status power bits (or an over-temperature Alert) name the reason; alone they tell of a cut without its watts.
#pragma once
#include <cstdint>

#include "k2/pd/pd.hpp"
#include "k2/pd/pd_ext.hpp"

namespace k2::pd {

enum class LimitWhy : std::uint8_t { None, Hot, Shared, Input, Cable };

struct PowerCutIn {
    std::uint32_t now;
    std::uint32_t gen;   // the attach: a new value starts over
    std::uint32_t key;   // what the K2 shows the charger (its spoof) and the kind of list: another list behind a change is ours
    bool busy;           // a charger test, PD Spec, PD Stress or a twin run owns the link
    bool ours;           // a vendor exchange or a Refresh is running
    const SourceCaps& caps;
    std::uint8_t status_rx;        // how many Status messages the charger sent on this attach (Engine::status_rx)
    const SourceReadout& asked;    // its Source_Info, Status and Alerts
};

class PowerCut {
public:
    static constexpr std::uint32_t kHoldMs = 3000;     // after an attach or a cause of ours: a new value is the new normal
    static constexpr std::uint32_t kSettleMs = 800;    // a lower value that stays this long is a cut (held offers settle the same)
    static constexpr std::uint32_t kNoWattsMs = 3000;  // Status alone: the smaller list may still come
    static constexpr std::uint32_t kAlertMs = 10000;   // an over-temperature Alert explains a cut this long after it

    enum Edge : std::uint8_t { kNone, kLog = 1, kTell = 2 };
    // Call on every pass. kLog: the state changed (a cut, another level, the power is back). kTell: also tell the user, once per
    // attach and level, so a charger that swings between two levels does not repeat itself.
    unsigned step(const PowerCutIn& in);

    unsigned watts() const { return w_; }   // the power now while it is below max_w(), else 0
    unsigned max_w() const { return max_; }
    bool cut() const { return fell_; }      // it fell during this attach
    LimitWhy why() const { return why_; }   // None also while nothing is limited

private:
    enum { kInfo, kList, kBits };                  // what is followed; kBits: 2 = Status names no limit, 1 = it does
    std::uint8_t base_[3] = {}, raw_[3] = {};      // the most seen, the value as it came; 0 = never told
    std::uint8_t now_[3] = {};                     // the settled value
    std::uint8_t w_ = 0, max_ = 0, said_ = 0, alerts_ = 0, status_rx_ = 0;
    LimitWhy why_ = LimitWhy::None;
    bool fell_ = false, held_ = false, hot_ = false;
    bool old_info_ = false, old_status_ = false;   // read before the power came back: no longer true
    std::uint32_t gen_ = 0, key_ = 0, hold_at_ = 0, hot_at_ = 0;
    std::uint32_t at_[3] = {};                     // when each raw value last changed
};

}  // namespace k2::pd
