// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// RAM shared by tenants that never hold it at the same time, so the linker places their buffers at the same address
// (OVERLAY in link.ld). The USB mode is fixed at boot (k2/drivers/usbcfg.hpp): Net claims the region for the session.
//
//   .mode_net    lwIP heap and pools, the NCM endpoint buffers, the DHCP server, the HTTP server
//                (selected by object file in link.ld; no source attribute needed). Empty when the
//                firmware is built without K2_NET (the default), so the overlay is as big as .mode_sniff
//   .mode_sniff  objects marked K2_MODE_RAM_SNIFF (the D+/D- edge buffer, claimed when a capture arms:
//                refused while Net owns the region). Idle again, it keeps the last recording readable and yields the region to
//                the next tenant that asks (set_yield); live, or while the SuperVOOC trigger runs, it does not
//   .mode_trans  objects marked K2_MODE_RAM_TRANS (the transition-capture ring, k2/pd/transcap.hpp). This tenant
//                gives the region back when it is done (release()) and yields a finished capture nobody waits to write; the
//                region is zeroed on release. Net claims at boot, before it can ask, and never gives it up.
//
// The region sits inside the range Reset_Handler zeroes, so the owner starts from zeroed memory.
// Every tenant calls claim() before it touches its buffers; a second tenant is refused, which
// turns a configuration bug into a log line instead of silently corrupted pools.
#pragma once
#include <cstdint>

#include "k2/core/strpack.hpp"

#define K2_MODE_RAM_SNIFF __attribute__((section(".bss.mode_sniff")))
#define K2_MODE_RAM_TRANS __attribute__((section(".bss.mode_trans")))

namespace k2::mode_ram {

enum class Tenant : std::uint8_t { None, Net, Sniff, Trans };
constexpr const char* name(Tenant t) {   // for log lines
    return strpack::names<"nobody", strpack::Of<Tenant::Net, "network">, strpack::Of<Tenant::Sniff, "D+/D- sniffer">,
        strpack::Of<Tenant::Trans, "transition capture">>(t);
}

class Lease {
public:
    // True when the region was free or already held by `t`; it then belongs to `t` for the session.
    [[gnu::noinline]] constexpr bool claim(Tenant t) {
        if (t == Tenant::None) return false;
        if (owner_ == Tenant::None) owner_ = t;
        return owner_ == t;
    }
    constexpr Tenant owner() const { return owner_; }
    // Gives the region back. Only the owner can, and only a tenant that cleans up after itself should.
    constexpr bool release(Tenant t) {
        if (t == Tenant::None || owner_ != t) return false;
        owner_ = Tenant::None;
        return true;
    }

private:
    Tenant owner_ = Tenant::None;
};

// The session's lease (firmware only).
bool claim(Tenant t);
// Releases `t`'s claim (the region is zeroed first); false when `t` does not own it.
bool release(Tenant t);
// A tenant that can give the region up on demand (Trans holding a capture nobody waits to write, an idle Sniff) registers how after each
// claim: claim() by another tenant asks it first. One slot, the owner's: release() clears it.
void set_yield(bool (*fn)());
// True when `t` could claim the region now; a yielding owner gives it up for this (svooc_trig asks before it takes the RAM).
bool claimable(Tenant t);
// Who owns the region now (Tenant::None when free), so a buffer placed in one tenant's section is only
// touched while that tenant owns the region.
Tenant owner();

}  // namespace k2::mode_ram
