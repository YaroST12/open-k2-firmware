// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/held.hpp"

#include <algorithm>

#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/pd/pd_held.hpp"
#include "k2/pd/pd_source.hpp"

namespace k2::held {
namespace {
pd::HeldOffers g_held;
pd::HeldCable g_cable;
std::uint32_t g_session = 0;
}

void poll(std::uint32_t now_ms, bool inline_mode, bool probed) {
    if (!fusb302::identify_alone_active()) {
        const pd::SourceCaps &live = fusb302::caps();
        const pd::SourceCaps &epr_live = fusb302::epr_info_list();
        const std::uint32_t sess = fusb302::session();
        if (live.valid && live.num_pdos > 0 && sess != g_session) {
            if (!g_held.in_rebalance_grace(now_ms))
                g_held.clear();   // a brand-new attach session outside rebalance grace: drop previous charger's peak
            g_session = sess;
        }
        const bool epr_pending = live.valid && live.num_pdos > 0 && ((live.pdos[0].raw >> 23) & 1u) != 0 &&
                                 !(epr_live.valid && epr_live.num_pdos > 0);
        g_held.capture_settled(live, epr_live, now_ms, inline_mode, probed, epr_pending);
    }
    g_cable.capture(fusb302::emarker(), fusb302::cable_extra(), fusb302::cable_answered(), probed);
}

void poll() {
    poll(systick::millis(), fusb302::inline_mode());
}

bool showing_held() {
    return g_held.caps().valid && !pd::is_fake() && !pd::active_caps().valid &&
           !g_held.in_rebalance_grace(systick::millis());
}

const pd::SourceCaps &shown_caps() {
    const pd::SourceCaps &live = pd::active_caps();
    if (pd::is_fake()) return live;
    if (g_held.caps().valid && (!live.valid || fusb302::session() == g_session)) return g_held.caps();
    return live.valid ? live : g_held.caps();
}

std::span<const std::uint32_t> epr_raw() {
    static std::uint32_t live[pd::kMaxPdos];
    const pd::SourceCaps &l = fusb302::epr_info_list();
    if (l.valid && l.num_pdos > 0) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < l.num_pdos && i < pd::kMaxPdos; i++) live[n++] = l.pdos[i].raw;
        return {live, n};
    }
    return g_held.epr();
}

std::size_t held_epr(std::span<std::uint32_t> out) {
    const pd::SourceCaps &hc = shown_caps();
    const bool caps_epr = hc.valid && hc.num_pdos > 7 && pd::active_caps().num_pdos <= 7;
    const std::span<const std::uint32_t> he = epr_raw();
    const std::size_t n = std::min<std::size_t>(caps_epr ? hc.num_pdos : he.size(), out.size());
    if (n <= 7) return 0;
    for (std::size_t k = 0; k < n; k++) out[k] = caps_epr ? hc.pdos[k].raw : he[k];
    return n;
}

pd::OfferSource offer_source() { return g_held.source(); }
bool offer_throttled() { return g_held.throttled(); }
std::uint32_t live_offer_mw() { return g_held.live_mw(); }
void mark_charger_probed() { g_held.mark_probed(); }

void reset() {
    g_held.clear();
    g_cable.clear();
    g_session = fusb302::session();
}

void clear_for_reset() {
    g_held.clear();
    g_cable.clear();
    g_session = fusb302::session();
}

void clear_source_for_reset() {
    g_held.clear();
    g_session = fusb302::session();
}

void attach_edge(bool cable_stale, bool run_tail) {
    // A charger test's own last re-attach (run_tail) in the same driver session: the same charger, its offers stay. A replug
    // changes the session (the driver's VBUS-low detach); any other attach drops them at once.
    if (!run_tail || fusb302::session() != g_session) g_held.clear();
    if (cable_stale) g_cable.clear();
    g_session = fusb302::session();
}

const pd::Emarker &cable_em() { return g_cable.em(); }
const cable_full::Full &cable_extra() { return g_cable.full(); }
emk_variant::Answered cable_answered() { return g_cable.answered(); }
bool cable_thunderbolt() { return g_cable.thunderbolt(); }
pd::CableSource cable_source() { return g_cable.source(); }
void mark_cable_probed() { g_cable.mark_probed(); }
void clear_cable() { g_cable.clear(); }

}  // namespace k2::held
