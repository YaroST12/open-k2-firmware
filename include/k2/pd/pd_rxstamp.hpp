// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The RX edge stamp: the FUSB302 INT_N interrupt stores one microsecond timestamp and counts the edge (edge()), the main loop's
// service() takes it when it finds a frame in the RX FIFO (take()). That is the frame's arrival time to within the ISR latency, instead
// of "when the 1 ms poll got round to reading the FIFO" (up to a millisecond late, far more when the loop was busy). Used for the Black
// Box ring timestamps and the PD Spec / PD Stress latencies; NEVER for a protocol decision (the sink's timers keep running on millis()).
//
// Whose edge it is goes by order, not by age: a late main loop must not lose a real stamp (UGREEN 65W, 2026-12-10: a 42 ms remote
// read made a 4 ms Accept read as 46 ms). An edge belongs to the next frame read unless the driver saw the RX FIFO empty after it
// (drained(): an edge that left no frame, e.g. a GoodCRC the chip consumed) or a frame already took it. Latest edge wins: an earlier
// edge that left no frame is overwritten by the frame's own. INT_N stays low until the interrupt registers are read, so a second
// frame arriving meanwhile makes no edge: it gets none, and its consumer falls back to a main-loop time (marked suspect there).
#pragma once

#include <cstdint>

namespace k2::pd {

class RxStamp {
public:
    // ISR side: two stores, nothing else.
    void edge(std::uint32_t us) {
        us_ = us;
        seq_ = seq_ + 1;
    }

    // Main loop: the edge count, read before a look at the RX FIFO; when the look finds it empty, drained(that count) disowns the
    // edges up to it (one that raced the look stays). A count older than the last one used changes nothing.
    std::uint32_t seq() const { return seq_; }
    void drained(std::uint32_t seq_before) {
        if (std::int32_t(seq_before - used_) > 0) used_ = seq_before;
    }

    // Main loop: the latest edge nobody used or disowned yet; consumed.
    bool take(std::uint32_t& out) {
        std::uint32_t s, us;
        do {   // the ISR only preempts this: a changed count means it ran in between, read again
            s = seq_;
            us = us_;
        } while (s != seq_);
        if (s == used_) return false;
        used_ = s;
        out = us;
        return true;
    }
    void clear() { used_ = seq_; }

private:
    volatile std::uint32_t us_ = 0;
    volatile std::uint32_t seq_ = 0;
    std::uint32_t used_ = 0;   // the count of the last edge taken or disowned
};

}  // namespace k2::pd
