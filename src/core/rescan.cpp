// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Connection page's Refresh on the real hardware, see k2/core/rescan.hpp. The decisions are pure (k2/core/rescan_bridge.hpp).
#include "k2/core/rescan.hpp"

#include "k2/core/log.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/rescan_bridge.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"

namespace k2::rescan {
namespace {

rescanbridge::Flow g_flow;

rescanbridge::Facts facts() {
    const pd::SinkStatus& s = fusb302::sink_status();
    rescanbridge::Facts f;
    f.legacy_only = fusb302::legacy_only_active();
    f.inline_mode = fusb302::inline_mode() || fusb302::sink_downstream();   // a sink behind the K2: never open the CC lines
    f.contract_live = s.state == pd::SinkState::Ready && fusb302::caps().valid;
    f.negotiating = s.state != pd::SinkState::Idle && s.state != pd::SinkState::Ready && s.state != pd::SinkState::Failed;
    f.epr_mode = s.epr_mode;
    f.pin = fusb302::pin_rd();
    f.host = usb::configured();
    return f;
}

// The CC cycle. Bridged = the K2 lives on the charger's VBUS: the source drops it when the lines open, the K2 dies and comes back
// cold, so the Rescan marker is on the volume BEFORE the lines open and the comeback boot keeps its Rd. A marker that cannot be
// written (or read back) refuses the cycle: the old behaviour, a plain boot without Rd, is not repeated knowingly.
bool cycle(bool bridged) {
    if (bridged) {
        if (!rdcomeback::begin_rescan()) {
            K2LOG("[RESCAN] marker not written: no CC cycle\n");
            return false;
        }
        K2LOG("[RESCAN] bridged cycle: Rescan marker written, opening CC\n");
    }
    fusb302::rescan();   // runs from the main loop (fusb302::rescan_running())
    if (bridged) {
        fusb302::rescan_finish();   // the K2 dies in this one: no loop to keep turning, and the marker stays until it is over
        // Still here: a USB host or a bench supply fed the K2 through the gap. The marker is the follower's again.
        rdcomeback::end_reattach();
        K2LOG("[RESCAN] K2 survived the gap: marker handed back\n");
    }
    return true;
}

}  // namespace

Result request() {
    using rescanbridge::Way;
    if (fusb302::cmd_detached() || fusb302::rescan_running()) {
        K2LOG("[RESCAN] nothing done: %s\n", fusb302::cmd_detached() ? K2_P("detached by command") : K2_P("a CC cycle runs"));
        return Result::Busy;
    }
    const std::uint32_t now = systick::millis();
    switch (g_flow.start(facts(), now, fusb302::caps_count())) {
    case Way::Passive:
        fusb302::rescan();   // inline / PD-silent: the driver does nothing on the wire
        return Result::Passive;
    case Way::Busy: K2LOG("[RESCAN] busy: a negotiation or a rescan is in flight\n"); return Result::Busy;
    case Way::Cycle: return cycle(false) ? Result::Cycled : Result::Busy;
    case Way::CycleBridged: return cycle(true) ? Result::Cycled : Result::Busy;
    case Way::GetSrcCap:
        K2LOG("[RESCAN] live contract: Get_Source_Cap instead of a CC cycle\n");
        poll();   // try the sink's gate now; the main loop keeps trying until it takes the message or the queue window ends
        return Result::Asked;
    }
    return Result::Busy;
}

bool active() { return g_flow.active(); }

bool present(ctcable::Choice cable) {
    if (fusb302::pin_rd() != 2 || fusb302::inline_mode() || fusb302::sink_downstream()) return false;
    if (!rdcomeback::begin_rescan(cable)) {
        K2LOG("[RESCAN] marker not written: no CC cycle\n");
        return false;
    }
    K2LOG("[RESCAN] present: Rescan marker with cable %u/%u, opening CC\n", unsigned(cable.kind), unsigned(cable.seq));
    fusb302::rescan();
    fusb302::rescan_finish();
    rdcomeback::end_reattach();   // still here: a host fed the K2 through the gap
    K2LOG("[RESCAN] K2 survived the gap: marker handed back\n");
    return true;
}

bool emarker_cycle() {
    if (fusb302::legacy_only_active() || fusb302::inline_mode() || fusb302::sink_downstream()) return false;
    const bool pinned = fusb302::pin_rd() != 0;
    if (pinned && !rdcomeback::begin_emarker_read()) {
        K2LOG("[EMK] comeback marker not written: no CC cycle\n");
        return false;
    }
    K2LOG("[EMK] attached read: cycling CC 300 ms (pinned=%d host=%d)\n", int(pinned), int(usb::configured()));
    if (!pinned) return fusb302::cable_gap_start(emk_scan::kGapMs);   // the main loop turns through the gap; the driver arms the sniff
    if (!fusb302::cc_open(300)) {
        if (pinned) rdcomeback::end_reattach();
        return false;
    }
    if (pinned) rdcomeback::end_reattach();
    fusb302::arm_attach_sniff();
    return true;
}

void poll() {
    if (!g_flow.active()) return;
    const std::uint32_t now = systick::millis();
    switch (g_flow.tick(now, fusb302::caps_count())) {
    case rescanbridge::Flow::Act::Wait: break;
    case rescanbridge::Flow::Act::Send:
        if (fusb302::refresh_source_caps() == pd::Err::Ok) g_flow.sent(now);
        break;
    case rescanbridge::Flow::Act::Refreshed: K2LOG("[RESCAN] source capabilities refreshed, no CC change\n"); break;
    case rescanbridge::Flow::Act::GiveUp: K2LOG("[RESCAN] sink gate busy: nothing sent, ask again\n"); break;
    case rescanbridge::Flow::Act::Fallback: {
        // The source never answered: the old rescan, on the facts of now.
        const rescanbridge::Facts f = facts();
        K2LOG("[RESCAN] no answer in %u ms: CC cycle\n", static_cast<unsigned>(rescanbridge::kAnswerMs));
        if (f.inline_mode || f.legacy_only) fusb302::rescan();
        else cycle(rescanbridge::cycle_way(f) == rescanbridge::Way::CycleBridged);
        break;
    }
    }
}

}  // namespace k2::rescan
