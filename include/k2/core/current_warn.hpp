// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Over 10A" and "Over 6A": the warnings on the current through the K2, in either direction, and the order in which they and
// "K2 is hot" (k2/core/mcu_heat.hpp) take the one warning line. They only warn: nothing here touches VBUS, the CC lines or PD,
// so an inline K2 stays passive. Pure logic over values (tests/test_current_warn.cpp).
#pragma once
#include <cstdint>

namespace k2::curwarn {

// The K2's rating (docs/hardware/K2.md): 6 A continuous, 10 A peaks. The times are the user's choice (2026-12-31).
struct Limit {
    std::uint16_t over_ma;   // above this the time counts
    std::uint16_t off_ma;    // while the warning is on: below this it goes off
    std::uint16_t dip_ms;    // before it is on: a dip shorter than this only stops the clock, a longer one restarts it
    std::uint32_t on_ms;     // time above the limit that sets the warning
};
inline constexpr Limit kLimits[] = {{10000, 9800, 1000, 5000}, {6000, 5800, 5000, 120000}};
inline constexpr unsigned kOver10 = 0, kOver6 = 1, kCount = 2;
inline constexpr std::uint16_t kClearMs = 5000;     // below off_ma, or without a meter, for this long: off
inline constexpr std::uint16_t kShownMs = 1000;     // the shown current changes at most this often
inline constexpr std::uint16_t kMaxStepMs = 1000;   // the most one call counts: a stalled loop measured nothing

class Monitor {
public:
    // One reading of the current, signed. valid = false (no meter, or a stale one) counts as a dip. Returns the changes: bit i for
    // limit i set, bit kCount + i for limit i cleared.
    unsigned update(std::uint32_t now_ms, bool valid, std::int32_t ma);
    bool on(unsigned i) const { return s_[i].on; }
    // While on: the latest reading above the limit, so the text never shows a current below it.
    std::uint16_t shown_ma(unsigned i) const { return s_[i].shown_ma; }
    // The highest reading since the current went above the limit; kept after the warning clears.
    std::uint16_t peak_ma(unsigned i) const { return s_[i].peak_ma; }

private:
    struct Spell {
        std::uint32_t over_ms;
        std::uint16_t below_ms, shown_ma, peak_ma;
        bool on;
    };
    std::uint32_t last_ms_ = 0, shown_at_ms_ = 0;
    Spell s_[kCount]{};
};

inline constinit Monitor monitor;   // the K2's one pair of warnings

// The main tick's feed: monitor.update() and one log line per change.
void poll(std::uint32_t now_ms, bool valid, std::int32_t ma);

// The one warning to show: above 10 A first, then the heat, then above 6 A.
enum class Kind : std::uint8_t { None, Over10, Hot, Over6 };
struct Warning {
    std::uint16_t value = 0;   // mA in steps of 100, or whole degrees for Hot
    Kind kind = Kind::None;
    bool operator==(const Warning&) const = default;
    explicit operator bool() const { return kind != Kind::None; }
};
Warning warning();

}  // namespace k2::curwarn
