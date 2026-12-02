// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::i2c::retry: the one-retry rule of the FUSB302 bus as pure code over a transfer callback, so host tests reach it.
// A NAK of the address or register byte (the setup phase) changed nothing on the chip: the transfer is repeated once after
// the bus-free time. A NAK later (a data byte) is not retried: a FIFO write would double its bytes.
#pragma once
#include <cstdint>

#include "k2/drivers/i2c.hpp"

namespace k2::i2c::retry {

enum class Phase : std::uint8_t { Ok, Setup, Data };   // where one transfer attempt ended

inline void count(std::uint16_t& c) { if (c != 0xFFFFu) c++; }

// attempt() runs one whole transfer (START .. STOP) and says where it ended; bus_free() waits tBUF. The first NAK counts in
// nacks; a retry that fails again counts in nack_fail. `retry` false (the INA bus, whose callers poll for NAKs) never retries.
template <class Attempt, class BusFree>
[[gnu::always_inline]] inline bool run(Stats& s, bool retry, Attempt attempt, BusFree bus_free) {
    Phase ph = attempt();
    if (ph == Phase::Ok) return true;
    count(s.nacks);
    if (!retry || ph != Phase::Setup) return false;
    bus_free();
    if (attempt() == Phase::Ok) return true;
    count(s.nack_fail);
    return false;
}

// Consecutive-NACK tracker with a recovery cooldown: pure state so host tests reach it.
// ok() resets the streak. fail(now_ms) increments the streak (capped at kThreshold) and returns true
// once at least kThreshold consecutive failures have occurred and either no recovery has run yet or
// kCooldownMs has elapsed since the last one.
struct NackGuard {
    static constexpr std::uint8_t kThreshold = 6;
    static constexpr std::uint32_t kCooldownMs = 100;

    std::uint8_t streak = 0;
    bool recovered = false;
    std::uint32_t last_recover_ms = 0;

    void ok() { streak = 0; }
    void reset() { *this = {}; }

    bool fail(std::uint32_t now_ms) {
        if (streak < kThreshold) streak++;
        if (streak < kThreshold) return false;
        if (recovered && std::uint32_t(now_ms - last_recover_ms) < kCooldownMs) return false;
        streak = 0;
        recovered = true;
        last_recover_ms = now_ms;
        return true;
    }
};

}  // namespace k2::i2c::retry
