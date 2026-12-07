// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Link page's cable-alone read retry: after a missed Read cable with no source, the driver keeps asking the cable
// from the PD service tick, one short I2C slice per pass, until it answers or the read is stopped (a worn receptacle
// makes contact only while the cable is wiggled). This header is the pure part: timings and the query order. The
// register work is fusb302::cable_retry_*() in src/drivers/fusb302_cold.cpp. Host-tested in tests/test_emk_retry.cpp.
#pragma once
#include <cstddef>
#include <cstdint>

#include "k2/pd/emk_variant.hpp"

namespace k2::emk_retry {

inline constexpr std::uint32_t kPowerUpMs = 100;   // VCONN on a fresh orientation before its first query (as the one-shot scan)
inline constexpr std::uint32_t kFlushMs = 5;       // FIFO flush to TX, as send_identity
inline constexpr std::uint32_t kAnswerMs = 80;     // answer window of a GoodCRC'd query
inline constexpr std::uint32_t kPollMs = 2;        // INTERRUPTA / RX FIFO look while a query waits
inline constexpr std::uint32_t kDwellMs = 400;     // first-row queries per orientation visit, after the power-up
inline constexpr std::uint16_t kFallbackEvery = 4; // orientation pairs between rounds of the fallback rows
inline constexpr std::uint32_t kOwnerMs = 1000;    // a retry its owner has not polled for this long ends by itself

// Who may touch the chip: Owned = the retry holds VCONN between passes (any other access ends it first), InPass = inside
// one of its own slices.
enum class Lock : std::uint8_t { Off, Owned, InPass };
enum class Phase : std::uint8_t { PowerUp, Flush, Wait, Found };
enum class State : std::uint8_t { Off, Running, Found };
enum class Outcome : std::uint8_t { Silent, Acked, Answered };
enum class Next : std::uint8_t { Query, Visit, Found };

// Where the retry is: plan step (orientation), table row of the query in flight, and the fallback re-ask state. All zero at
// the start (it lives in the driver's .bss state).
struct Cursor {
    std::uint8_t step = 0;           // emk_attached::plan(false, 0).steps index
    std::uint8_t attempt = 0;        // emk_variant::kTable row
    std::uint8_t reask = 0;          // first-row re-asks left after a fallback answered
    std::uint8_t row = 0;            // the row that answered (read at Next::Found)
    bool first_acked = false;        // the first row got a GoodCRC in this visit
    bool no_fallbacks = false;       // this visit skips the fallback rows after its dwell
    std::uint16_t visit = 0;
};

constexpr Next next_visit(Cursor &c) {
    c.visit++;
    c.step = std::uint8_t(c.step ^ 1u);
    c.attempt = 0;
    c.first_acked = false;
    c.no_fallbacks = (c.visit / 2u) % kFallbackEvery != 0;
    return Next::Visit;
}

// After the query of c.attempt ended with `o`; `dwell_over`: the visit's first-row time is up. The first row repeats for the
// dwell; a fallback that answers on a visit where the first row got no GoodCRC is re-asked in the first row
// (emk_variant::kFirstRetries), as the one-shot scan does.
constexpr Next after(Cursor &c, Outcome o, bool dwell_over) {
    if (c.reask != 0) {
        if (o == Outcome::Answered) c.row = 0;
        if (o == Outcome::Answered || --c.reask == 0) return Next::Found;
        return Next::Query;
    }
    if (c.attempt == 0) {
        if (o != Outcome::Silent) c.first_acked = true;
        if (o == Outcome::Answered) { c.row = 0; return Next::Found; }
        if (!dwell_over) return Next::Query;
        if (c.no_fallbacks) return next_visit(c);
        c.attempt = 1;
        return Next::Query;
    }
    if (o == Outcome::Answered) {
        c.row = c.attempt;
        if (c.first_acked) return Next::Found;
        c.reask = std::uint8_t(emk_variant::kFirstRetries);
        c.attempt = 0;
        return Next::Query;
    }
    if (c.attempt + 1u < emk_variant::kAttempts) { c.attempt++; return Next::Query; }
    return next_visit(c);
}

}  // namespace k2::emk_retry
