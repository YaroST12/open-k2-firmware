// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Connection page's Refresh on the real hardware: binds the pure rules of k2/core/rescan_bridge.hpp to the sink, the FUSB302 and
// the Rd intent marker. A live explicit contract is refreshed with a Get_Source_Cap through the sink's gate (no CC change, no
// dark); everything else cycles CC as before, and a K2 that lives on the charger's VBUS writes the Rescan marker first so its
// comeback boot keeps the Rd and lands back on Connection -> Source (docs/ROADMAP_CHECKS.md, "Refresh kills a self-powered K2").
#pragma once
#include <cstdint>

#include "k2/chargertest/ct_cable.hpp"

namespace k2::rescan {

enum class Result : std::uint8_t {
    Passive,  // inline or PD-silent: fusb302::rescan() ran, which does nothing on the wire there
    Asked,    // a Get_Source_Cap went into the sink's gate; poll() watches for the answer
    Cycled,   // the CC cycle started (fusb302::rescan_running() until it is over); a bridged one the K2 survived is over
    Busy,     // a negotiation or another rescan is in flight, detached by command, or the marker could not be written: nothing happened
};

// The Refresh action. Blocks for the CC cycle only on a K2 that lives on the charger's VBUS, which dies in it.
Result request();
// Main loop: feeds the Get_Source_Cap flow. A source that stays silent turns into the (bridged) cycle here.
void poll();
// A Refresh's Get_Source_Cap is still waiting for its answer (or for the sink's gate); false once it was answered, gave up or
// fell back to the CC cycle.
bool active();
// Link "Ask for 5A/EPR offers" (or a Refresh with a spoof armed) on a K2 the charger powers: the bridged CC cycle with `cable` in the
// Rescan marker, so the comeback boot presents it (Ra and spoof from its first moments) and the charger's fresh attach reads it.
// False = nothing happened: no Rd pinned on CC2 (the Ra needs CC1), a sink inline, or the marker did not write.
bool present(ctcable::Choice cable);
// Attached e-marker re-read: cycle CC 300 ms so the source detaches and re-queries SOP' on attach.
// Writes EmarkerRead comeback marker first when Rd is boot-pinned; that cycle blocks (a self-powered K2 dies in it). Unpinned,
// the cycle runs from the driver's service tick (fusb302::cable_gap_running() until it is over) and this returns at once.
bool emarker_cycle();

}  // namespace k2::rescan
