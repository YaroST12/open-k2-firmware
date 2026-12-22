// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard's inputs and outputs: what one main-loop pass knows, and the one action it may ask for.
#pragma once

#include <cstdint>

#include "k2/pd/pd.hpp"

namespace k2::guard {

inline constexpr std::uint32_t kSampleMs = 20;   // the main loop's power sample
inline constexpr std::uint32_t kFastMs = 10;     // between two passes, inside a long redraw

// Who holds the source: nobody the K2 knows, the K2's own PD contract, its fast-charge session, a PD sink behind it, another
// device behind it on D+/D-.
enum class Own : std::uint8_t { None, Pd, Fc, InlinePd, InlineDpdm };

struct Facts {
    std::uint32_t now = 0;
    std::int32_t mv = 0, ma = 0;            // the latest sample; ma is a magnitude
    bool meter = false;                     // the power monitor answers
    bool busy = false;                      // a charger test or another port owner runs: the guard stands down
    bool host = false;                      // the USB link is up
    Own own = Own::None;
    bool detached = false;                  // "pd detach" is in force
    bool ready = false, negotiating = false, epr = false;
    std::uint8_t pos = 0;
    std::uint16_t c_mv = 0, c_ma = 0;       // the contract
    std::uint16_t r_mv = 0;                 // the last Request's voltage, on the wire already
    std::uint16_t resets = 0;               // Hard Resets either way, a running count
    std::uint32_t cap_mv = 0;               // the request ceiling of this unit
    const pd::SourceCaps* caps = nullptr;   // the live list
    const pd::SourceCaps* info = nullptr;   // the EPR list read ahead of EPR mode
};

struct Act {
    enum class K : std::uint8_t { None, Release, Detach, FcStop, Clamp, HardReset, Attach, Request };
    K k = K::None;
    std::uint8_t pos = 0;
    std::uint16_t mv = 0, ma = 0;
};

}  // namespace k2::guard
