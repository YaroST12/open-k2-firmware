// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// What is left of the Black Box flash store: the debug ring's kind letter, the CRC every ring record and several stores use,
// the recorder's idle gate, and the boot purge of the captures older firmware kept on the debug ring. The Black Box itself is
// RAM only (k2/pd/pdtrace.hpp: its ring and capture slots survive a warm reset, not a power-off); the debug ring
// (k2/core/ringlog.hpp, flash::kBbRingBase) now holds only the transition captures (k2/pd/transcap_store.hpp).
#pragma once
#include <cstdint>

#include "k2/core/ringlog.hpp"
#include "k2/drivers/flash.hpp"

namespace k2::bbstore {

inline constexpr std::uint8_t kRingKind = flash::kBbRingKind;
// The record type of a Black Box capture written by firmware before the captures went RAM only: purged at boot, never written.
inline constexpr std::uint8_t kRecCapture = 1;

// The recorder counts as idle after this long without PD traffic or a VBUS change.
inline constexpr std::uint32_t kIdleMs = 10u * 60u * 1000u;

// The CRC of every ring record (k2/core/ringlog.hpp); other stores of this firmware use it under this name too.
using ringlog::crc16;

// Tracks "nothing is happening": touch() on PD traffic or a VBUS change, idle() when the gap
// since the last one exceeds kIdleMs. Wrap safe.
class IdleGate {
public:
    void touch(std::uint32_t now_ms) { last_ = now_ms; }
    bool idle(std::uint32_t now_ms) const { return now_ms - last_ > kIdleMs; }
    std::uint32_t since(std::uint32_t now_ms) const { return now_ms - last_; }
private:
    std::uint32_t last_ = 0;
};

struct Purge {
    unsigned records = 0;   // capture records found
    unsigned erased = 0;    // sectors erased (they held captures only)
    unsigned left = 0;      // capture records left in sectors shared with transition captures (unread; maintenance frees them)
};

// Boot, once the ring is scanned: erases every live sector that holds capture records and nothing else (about 35 ms each, so
// only the first boot after the update pays). A sector that also holds transition captures keeps them; its capture records
// stay until the ring's maintenance erases the sector. Nothing reads them.
inline Purge purge_captures(ringlog::Ring& r) {
    Purge p;
    if (!r.scanned()) return p;
    for (unsigned i = 0; i < r.sectors(); i++) {
        if (r.state(i) != ringlog::Sec::Live) continue;
        unsigned caps = 0, other = 0;
        r.each_in(r.sector_addr(i), [&](const ringlog::Record& rec) {
            if (rec.type == kRecCapture) caps++;
            else other++;
            return true;
        });
        p.records += caps;
        if (caps == 0) continue;
        if (other == 0 && r.erase(r.sector_addr(i))) p.erased++;
        else p.left += caps;
    }
    return p;
}

}  // namespace k2::bbstore
