// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD half of boot(), see k2/core/boot_pd.hpp.
#include "k2/core/boot_pd.hpp"

#include <cstdint>

#include "k2/core/boottrace_store.hpp"
#if K2_PDLIMIT
#include "k2/core/lim_comeback.hpp"
#endif
#include "k2/core/log.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/core/strpack.hpp"

namespace k2::bootpd {

namespace {
// Wait up to `max_ms` serving PD every 1 ms and polling every 10 ms until the bring-up condition settles.
[[gnu::noinline]] void bringup_loop(std::uint32_t max_ms, bool is_rd) {
    const std::uint32_t t0 = systick::millis();
    std::uint32_t last = t0, last_poll = t0;
    while (systick::millis() - t0 < max_ms) {
        const std::uint32_t t = systick::millis();
        if (t != last) { last = t; fusb302::service(); }
        if (t - last_poll >= 10) { last_poll = t; fusb302::poll(); }
        if (is_rd) {
            boottrace::poll();   // the power trace and the meter's late-probe go on through the bring-up (no-op before boottrace::init)
            if (rdcomeback::pending() && rdcomeback::judge_step(t - t0)) break;   // released: an ordinary plain boot from here
            if (fusb302::sink_status().state == pd::SinkState::Ready) break;
        } else {
#if K2_PDLIMIT
            const pd::LimState st = fusb302::limit_status().state;
            if (st == pd::LimState::Limited || st == pd::LimState::Off) break;
#endif
        }
    }
    const std::uint32_t dt = systick::millis() - t0;
    if (is_rd) {
        K2LOG("[PD] self-power bring-up: %s after %u ms\n",
              fusb302::sink_status().state == pd::SinkState::Ready ? K2_P("contract ready") : K2_P("no contract"),
              static_cast<unsigned>(dt));
    } else {
#if K2_PDLIMIT
        K2LOG("[LIM] comeback bring-up: state=%s after %u ms\n",
              pd::lim_state_name(fusb302::limit_status().state),
              static_cast<unsigned>(dt));
#endif
    }
}
}  // namespace

// The init after fusb302::init() (report cards, the first UI build) keeps the main loop away for about a
// second with a full store: Auto-CRC came on late, an acknowledged capabilities message went unanswered, the source sent a
// Hard Reset and cut VBUS, and a K2 without another supply died (CUKTECH 120 W, 2026-11-09). So the
// PD link is served here, before that init, until the self-hold contract is Ready or kBringupMs pass.
[[gnu::noinline]] void self_power_bringup() { bringup_loop(3000, true); }

Early early(bootmode::Mode keys, bool warm) {
    // A cold plain boot reads the Rd intent marker (k2/core/rd_comeback.hpp): the comeback of a self-powered session the charger
    // cut VBUS under, or of a planned re-attach. Only that boot mounts the volume here (read-only, never formats).
    const bootmode::Mode mode = rdcomeback::begin(keys, warm);
    // Before the LCD and USB init: sink modes put Rd out so the charger starts VBUS (and keeps it) at once;
    // a plain boot writes SWITCHES0 = 0 (no Rd; the chip's default is Rd on both) BEFORE the CC switches close, and keeps an
    // Rd only after a warm reset that follows a pinned boot (the pin mark in DR21): a K2 powered over HID has no pin, so a
    // flash, `reboot` or watchdog is a detach for it. Both CC switches are routed closed in every mode.
    fusb302::self_power_early(mode, warm);
    rdcomeback::early();                 // a recorded cable identity: the Ra rises with the Rd, before the charger's cable look
    // A comeback serves the charger NOW: the source looks at the cable ~130 ms after its attach and wants a Request within ~25 ms
    // of its capabilities (measured: the look at 136 ms uptime, hardware 2026-11-09). Chip, Ra, spoof and the bring-up loop run
    // before the slow init; the loop also gives the verdict (k2/core/rd_intent.hpp judge): no source, no capabilities = released.
    const bool comeback = rdcomeback::pending();
    // A + boot that took a saved e-marker read (rdcomeback::begin): the same early start. Armed in late() the sniff came ~1.5 s
    // after VBUS, past the charger's SOP' look, and held Auto-CRC off over its capabilities (hardware 2026-12-07: + held = the
    // charger cut VBUS on every boot until + was let go).
    const bool emk_key = !comeback && rdcomeback::found().kind == rdintent::IntentKind::EmarkerRead;
    if (comeback || emk_key) {
        fusb302::init();
        if (comeback) rdcomeback::arm();
        else fusb302::arm_attach_sniff();
        self_power_bringup();
        return {mode, true};
    }
#if K2_PDLIMIT
    if (limcomeback::begin(keys, warm)) {
        fusb302::init();
        fusb302::limit_arm(limcomeback::config(), {}, false);
        bringup_loop(1500, false);
        return {mode, true};
    }
#endif
    return {mode, false};
}

void late(const Early& e) {
    if (e.comeback) return;   // early() did both
    fusb302::init();
    if (fusb302::self_powered()) self_power_bringup();   // before the slow init that follows: the charger feeds this boot
}

}  // namespace k2::bootpd
