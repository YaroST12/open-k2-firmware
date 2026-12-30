// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// What the Charger and Cable tabs show once the charger or cable is quiet: what the tests, a Refresh, a cable read or the
// charger's own announcements delivered stays until a renegotiation or another cable replaces it (k2/pd/pd_held.hpp).
// Nothing here transmits.
#pragma once
#include <cstdint>
#include <span>

#include "k2/pd/cable_full.hpp"
#include "k2/pd/emk_variant.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pd/pd_held.hpp"

namespace k2::held {

void poll();   // main loop: keeps the driver's lists
void poll(std::uint32_t now_ms, bool inline_mode, bool probed = false);
void reset();   // forget the held offers and cable (host tests start from nothing)
void clear_for_reset();
void clear_source_for_reset();   // keeps the held cable when a live Hard Reset re-announces caps on the same CC attach
// A new attach ends the last session: its offers go at once (not at the first new caps), its cable too unless a cable
// read since the detach is fresher (the link's cable_stale).
void attach_edge(bool cable_stale, bool run_tail = false, bool run_busy = false);

// What the charger offers now, settled (pd::HeldOffers): a list that just changed shows after kOfferSettleMs, the last one stays
// when the charger is gone. The debug fake list always wins.
const pd::SourceCaps &shown_caps();
bool showing_held();   // the live caps are gone, the held ones are shown
// The EPR PDOs read beside the offers shown_caps() holds, also once the driver's own list is gone; empty while the charger offers
// others than those (a power cut), although the driver still has the list.
std::span<const std::uint32_t> epr_raw();
// The EPR list the Offers page shows once the driver's live one is gone (a run's re-attach clears it): the held caps when
// they are an EPR list (a run entered EPR) and the live caps are not, else the held EPR words. Copies at most out.size()
// words; returns the count, 0 when there is no EPR part (8 or more words) to show.
std::size_t held_epr(std::span<std::uint32_t> out);
pd::OfferSource offer_source();
void mark_charger_probed();

// The cable the Cable tab shows: the last read one, until a read returns a different cable (k2/pd/pd_held.hpp).
const pd::Emarker &cable_em();
const cable_full::Full &cable_extra();
const cable_full::Full *cable_full_of(const pd::Emarker &now);   // null unless it was read from this cable
emk_variant::Answered cable_answered();
bool cable_thunderbolt();   // the held cable advertised SVID 0x8087
pd::CableSource cable_source();
void mark_cable_probed();
void clear_cable();

}  // namespace k2::held
