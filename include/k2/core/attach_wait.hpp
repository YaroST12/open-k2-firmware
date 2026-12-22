// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The level of a `pd attach <mv>` that found no list: the attach presents Rd, and the level (confirmed, under the host's
// lease) is asked once when the source's list has been answered with a contract. The wait is bounded. The caller drops it on
// `stop`, `pd detach` and any other control command; poll() drops it itself when the source goes, the port is blocked or
// somebody else asks for a level. Pure: the facts come from the caller.
#pragma once
#include <cstdint>

#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_passive.hpp"

namespace k2::attach_wait {

inline constexpr std::uint32_t kWaitMs = 10000;   // the cable change's detach gap, a slow-waking source, a line fallback

struct Facts {
    std::uint32_t now = 0;
    std::int32_t vbus_mv = -1;     // -1 = the meter did not answer
    bool ready = false;            // the K2's own contract is in place: the list is this attach's
    bool blocked = false;          // inline, a run, a fast-charge trigger, the bench supply or a tripped fuse
    bool other_request = false;    // a level somebody else asked for is held
};

enum class Act : std::uint8_t { None, Wait, Ask, Timeout, Gone, Blocked };

class Wait {
public:
    // Keeps the level; false when there is nothing above the attach's own 5 V to keep. Replaces an older one.
    bool arm(std::uint16_t mv, std::uint16_t ma, std::uint32_t now) {
        drop();
        if (mv <= pd::kAttachDefaultMv) return false;
        mv_ = mv;
        ma_ = ma;
        at_ = now;
        return true;
    }
    void drop() { mv_ = 0; up_ = false; }
    bool pending() const { return mv_ != 0; }
    std::uint16_t mv() const { return mv_; }
    std::uint16_t ma() const { return ma_; }
    // Ask: the caller asks mv() / ma() now and calls drop(). Timeout / Gone / Blocked have dropped it already.
    Act poll(const Facts& f) {
        if (!pending()) return Act::None;
        Act a = Act::Wait;
        if (f.blocked || f.other_request) a = Act::Blocked;
        else if (up_ && f.vbus_mv >= 0 && f.vbus_mv < kGoneMv) a = Act::Gone;
        else if (f.now - at_ >= kWaitMs) a = Act::Timeout;
        else if (f.ready) return Act::Ask;
        if (a == Act::Wait) up_ = up_ || f.vbus_mv >= kUpMv;
        else drop();
        return a;
    }

private:
    static constexpr std::int32_t kUpMv = 4000, kGoneMv = 3000;
    bool up_ K2_BSS_INIT(false);      // VBUS has been up in this wait: its fall is the source leaving
    std::uint16_t mv_ K2_BSS_INIT(0); // 0 = nothing kept
    std::uint16_t ma_ K2_BSS_INIT(0);
    std::uint32_t at_ K2_BSS_INIT(0);
};

}  // namespace k2::attach_wait
