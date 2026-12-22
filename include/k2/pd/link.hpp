// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Live view of what is plugged in behind the K2: is a PD contract running, is a sink drawing load?
// Owns the decision for the passive classifier (verdict "PD" / "USB DATA") and the active fast-charge
// triggers (refuse unless explicitly overridden). It only reads other drivers through their APIs
// (fusb302 caps, power monitor); the rule itself is the pure link_guard.hpp.
#pragma once
#include "k2/pd/link_guard.hpp"

namespace k2::link {

// FUSB302 holds a CC line and a decoded Source_Capabilities.
bool pd_active();

// The UI feeds pd::Link::inline_mode() here every tick; it is the owner of the "inline" verdict.
// `cause` is pd::Link::inline_cause() (None while not inline): the SuperVOOC trigger reads it from the probe.
void set_inline_mode(bool on, pd::InlineCause cause = pd::InlineCause::None);

// The guard's supply, fuse or limit runs over the K2's own contract: the current is a load on that output, no far sink.
void set_own_output(bool on);
// The current that is not a far sink's (pd::LinkInput::self_supply_ma): the K2's own supply without a USB host, or its output.
int own_ma();

// Live probe of the FUSB302 and the power monitor.
Probe probe_now();

// CC attached, VBUS > 5.5 V, load flowing, caps not decoded: a PD contract almost certainly runs.
bool pd_likely_now();

// Reason an active operation must not touch the lines now; Reason::None when the output is idle.
Reason inline_now();

// A far sink draws through the K2, with or without a decoded PD contract (link_guard.hpp far_sink_draws): the inline
// VOOC monitor's gate.
bool far_sink_now();

// Only the source's own unanswered caps hold the guard (silent_caps_only): no load, no foreign sink.
bool silent_caps_only_now();

}  // namespace k2::link
