// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The firmware's change-event hub, see k2/core/change_events.hpp.
#include "k2/core/change_events.hpp"

namespace k2::events {
namespace {
constinit Hub g_hub;
}  // namespace

Hub& hub() { return g_hub; }

void mark(std::uint8_t bits) { g_hub.mark(bits); }

bool command(std::uint8_t op, std::uint8_t route, std::uint32_t now, std::span<std::uint8_t, kReplyBytes> out) {
    bool was = g_hub.on();
    if (op == kOpArm) was = g_hub.arm(route, now);
    else if (op == kOpOff) g_hub.off();
    else if (op != kOpStatus) return false;
    out[0] = g_hub.on() ? 1 : 0;
    out[1] = g_hub.seq();
    out[2] = was ? 1 : 0;
    out[3] = 0xFF;   // every bit has a source in this build
    return true;
}

}  // namespace k2::events
