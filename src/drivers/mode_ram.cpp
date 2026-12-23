// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The session's lease on the USB-mode overlay (k2/drivers/mode_ram.hpp).
#include "k2/drivers/mode_ram.hpp"

namespace k2::mode_ram {
namespace {
Lease g_lease;
bool (*g_yield)();

// Asks a yielding owner (not `t` itself) to give the region up.
bool yield_for(Tenant t) {
    const Tenant o = g_lease.owner();
    return o != Tenant::None && o != t && g_yield && g_yield() && g_lease.owner() == Tenant::None;
}
}  // namespace

[[gnu::noinline]] bool claim(Tenant t) { return g_lease.claim(t) || (yield_for(t) && g_lease.claim(t)); }

bool release(Tenant t) {
    // The caller zeroes its own object first: the next tenant expects the zeroed region Reset_Handler left.
    const bool ok = g_lease.release(t);
    if (ok) g_yield = nullptr;
    return ok;
}

void set_yield(bool (*fn)()) { g_yield = fn; }

bool claimable(Tenant t) {
    const Tenant o = g_lease.owner();
    return t != Tenant::None && (o == Tenant::None || o == t || yield_for(t));
}

Tenant owner() { return g_lease.owner(); }

}  // namespace k2::mode_ram
