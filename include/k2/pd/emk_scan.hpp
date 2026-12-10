// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The stepped one-shot e-marker scan (Read cable from the remote or the Link page): the query order of the blocking scan
// (fusb302_cold.cpp scan_orientation) as a cursor the driver advances from its service tick, so the main loop keeps turning
// through the VCONN power-up and the 80 ms answer windows (684 ms in the remote stage on hardware, 2026-12-10). Same order,
// same MessageIDs, same waits: only the blocking goes. Host-tested in tests/test_emk_scan.cpp; the register work is
// fusb302::cable_scan_*() in src/drivers/fusb302_cold.cpp.
#pragma once
#include <cstdint>

#include "k2/pd/emk_variant.hpp"

namespace k2::emk_scan {

inline constexpr std::uint32_t kPowerUpMs = 100;   // VCONN up before an orientation's first query (scan_orientation's delay_ms)
inline constexpr std::uint32_t kFlushMs = 5;       // FIFO flush to TX (send_identity's delay_ms)
inline constexpr std::uint32_t kAnswerMs = 80;     // one query's window (send_identity: 40 looks 2 ms apart)
inline constexpr std::uint32_t kPollMs = 2;        // INTERRUPTA / RX FIFO look while a query waits
inline constexpr std::uint32_t kWakeSettleMs = 50; // Rd off after a wake-sniff miss, before VCONN
inline constexpr std::uint32_t kGapMs = 300;       // the attached miss's CC cycle (rescan::emarker_cycle)

// One query's end, as send_identity reports it. Abort: a Hard Reset (attached) or a VCONN trip.
enum class Try : std::uint8_t { Silent, Acked, Answered, Abort };
enum class Next : std::uint8_t { Query, Visit, Found, Miss };

// Where the scan is: plan step (orientation), the table row of the query in flight, the first-row re-asks after a fallback
// answered. Zero = the start of step 0 (the driver keeps it in .bss).
struct Cursor {
    std::uint8_t step = 0;
    std::uint8_t attempt = 0;     // emk_variant::kTable row of the query in flight (0 while re-asking)
    std::uint8_t row = 0;         // the row that answered (read at Next::Found)
    std::uint8_t reask = 0;       // first-row re-asks left; non-zero = re-asking
    bool first_acked = false;     // the first row got a GoodCRC on this orientation
};

// The next orientation, or the end: a VCONN trip or the last step ends the scan.
constexpr Next next_step(Cursor &c, std::uint8_t steps, bool fault) {
    if (fault || c.step + 1u >= steps) return Next::Miss;
    c.step++;
    c.attempt = 0;
    c.first_acked = false;
    return Next::Visit;
}

// After the query of `c` ended with `t`. `steps`: the plan's step count; `fault`: a VCONN trip is latched. Mirrors
// scan_orientation and its caller: the rows in order; an Abort ends the orientation; a fallback that answers where the first
// row got no GoodCRC is re-asked in the first row kFirstRetries times (an Abort there keeps the fallback).
constexpr Next after(Cursor &c, Try t, std::uint8_t steps, bool fault) {
    if (c.reask != 0) {
        if (t == Try::Answered) { c.row = 0; return Next::Found; }
        if (t == Try::Abort || --c.reask == 0) return Next::Found;
        return Next::Query;
    }
    if (t == Try::Abort) return next_step(c, steps, fault);
    if (c.attempt == 0) c.first_acked = t != Try::Silent;
    if (t == Try::Answered) {
        c.row = c.attempt;
        if (c.attempt == 0 || c.first_acked || emk_variant::kFirstRetries == 0) return Next::Found;
        c.reask = std::uint8_t(emk_variant::kFirstRetries);
        c.attempt = 0;
        return Next::Query;
    }
    if (c.attempt + 1u < emk_variant::kAttempts) { c.attempt++; return Next::Query; }
    return next_step(c, steps, fault);
}

// The stepped scan's driver phases, and what the owner polls.
// SessFlush / SessWait: the found cable's session (cable_full.hpp), one request at a time: its FIFO flush, then its answer window.
enum class Phase : std::uint8_t { Wake, WakeSettle, PowerUp, Flush, Wait, Done, Gap, SessFlush, SessWait };
enum class State : std::uint8_t { Off, Running, Done };
// A read another chip user took (a PD transmit such as a PPS keep-alive) restarts from the start once the link is quiet and the
// sink idle: up to kMaxRestarts times, waiting at most kRestartWaitMs each, then it ends with a reason.
inline constexpr std::uint8_t kMaxRestarts = 3;
inline constexpr std::uint32_t kRestartQuietMs = 100;
inline constexpr std::uint32_t kRestartWaitMs = 2000;
enum class Cut : std::uint8_t { None, Interrupted, Busy, Refused };   // why a read ended with no result

}  // namespace k2::emk_scan
