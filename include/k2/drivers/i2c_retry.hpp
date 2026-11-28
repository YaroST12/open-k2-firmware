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

}  // namespace k2::i2c::retry
