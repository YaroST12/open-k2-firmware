// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Who's attached" on the real hardware: runs the pure plan of k2/pd/pd_survey.hpp. A Refresh on the Connection page starts it,
// and so does the attach's auto read (pd::AutoRead: once per attach, only on a contract the K2 sent the Request for, never inline
// and never beside a tool; re-armed once by the K2's own Hard Reset, on_link_reset); nothing else asks. The main loop polls it
// and it hands each action to its sender:
//   Caps   the Refresh's own Get_Source_Cap (core/rescan.cpp, already asked by the page): Got when a Source_Capabilities came back;
//          the auto read sends none (the caps the contract came with are Got)
//   Wire   fusb302::survey_wire_start: Discover Identity / SVIDs / Modes, Get_Source_Cap_Extended, Get_Manufacturer_Info (the
//          pd::Reread sequencer, survey order, 220 ms between messages)
//   Epr    the sink's EPR_Get_Source_Cap through its one-message gate (fusb302::epr_info_request)
//   Cable  a check of the e-marker the engine sniffed; nothing is sent (the VCONN read stays its own tool); the auto read leaves it
// The view is forgotten with the source data it was read from (fusb302::source_gen: a detach, a new source, a charger test's unit
// gap inside one attach session). After a charger test the contract it left is read once more, under the auto read's own gate.
#pragma once
#include "k2/core/rescan.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_survey.hpp"

namespace k2::survey {

// A Refresh just ran rescan::request() and got `r`. Builds the survey's gating from the live state and starts the run; a Busy
// request starts nothing. No contract (a CC cycle, PD-silent) leaves every field NotAsked; a sink inline blocks them all.
void on_refresh(rescan::Result r, bool charger_test);
// Ui::link_reset sent the K2's own Hard Reset: the view is cleared and the attach's auto read re-armed (pd::AutoRead::rearm), so
// the new contract gets its Get_Source_Cap_Extended and the rest again, as after an attach. Nothing is sent from here.
void on_link_reset();
// The re-armed read of on_link_reset is pending or running (pd::AutoRead::asked): Ui::auto_read_block(true) feeds poll() then.
bool user_asked();
// Main loop. `charger_test`: a charger test owns the line (a run in progress is abandoned, never sent over it). `block` is the
// auto read's gate (Ui::auto_read_block): Inline or a tool on the link stops a running auto read at once (the open fields read
// "Blocked") and keeps a new one from starting; None = free. `level_asked`: somebody waits for a level (core/attach_wait.hpp). A
// charger that lists Motorola's or Richtek's SVID is asked its question (pd/vendor_auth.hpp) after the read, under the same gates.
// `vendor_window`: the charger test is past its probe and nothing else holds the link (Ui::charger_test_vendor_window).
void poll(bool charger_test, pd::SvWhy block, bool level_asked = false, bool vendor_window = false);
// The last poll() would let the question go: the charger test waits for it, and only then.
bool vendor_open();
// The charger has sent no SOP' message to the armed spoof for pd::kSopQuietMs (always true with no spoof): a survey question
// waits for it, and so does the Link's presented read before its Refresh (rev-fw finding 1: one transmitter).
bool sop_quiet();
// What the attach itself holds the auto read for (Ui::auto_read_block adds the Ui's owners): a negotiation or a PD tool in the
// driver, a tool's Ra, or the charger talking to an armed spoof (unless `spoof_ok`). The port's own cable (`pd attach --cable`) is
// none of it: the charger asks it at every attach, right before the first Ready, and an attach blocked then is never read. The
// survey holds each question for sop_quiet() anyway.
inline bool attach_blocks(bool spoof_ok) {
    if (fusb302::busy_why() != pd::BusyWhy::None) return true;
    return !fusb302::ra_port() && (fusb302::ra_active() || (!spoof_ok && !sop_quiet()));
}
// A charger-test START beats the survey (a background read): ends a running one, dropping its queued wire message (one already on the
// wire is not recalled) and keeping what was read (the open fields read Blocked), so the Ra arm and the Rd are not refused "busy".
// False = no survey was running.
bool cancel_for_start();

const pd::Survey& state();
bool running();
// The attach's auto read is owed and starts once the contract settles (remote state: survey flag bit 1).
bool auto_due();
// The re-read on the wire is the attach's auto read (its wire run; no Refresh asked for it): a tool on the link may end it, as
// auto_read_block does. A user's re-read cannot start beside it (fusb302::reread_start refuses while one runs).
bool auto_wire_running();

}  // namespace k2::survey
