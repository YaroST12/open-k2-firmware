// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger test, then PD Spec (Charger test settings "Then PD Spec", uiprefs::Prefs::spec_after): whether a finished charger test
// hands its charger to a PD Spec run. Only a Deep run that completed (State Done with no reason: no fault, no reboot budget spent,
// no cut) and whose handover did not fail chains; the session starts PD Spec once the card is stored (the run file needs it).
#pragma once
#include <cstdint>

#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pdspec/result.hpp"

namespace k2::spec_chain {

enum class Skip : std::uint8_t { None, Off, NotDeep, NotComplete, Aborted, Handover };

constexpr Skip decide(bool on, charger_test::Level level, charger_test::State st, charger_test::Reason why,
                      charger_test::HandoverOutcome handover) {
    namespace ct = charger_test;
    if (!on) return Skip::Off;
    if (level != ct::Level::Deep) return Skip::NotDeep;
    if (st != ct::State::Done) return Skip::NotComplete;
    if (why != ct::Reason::None) return Skip::Aborted;   // Done with a reason: a phase fault, a cut output, the reboot budget spent
    if (handover == ct::HandoverOutcome::Fault || handover == ct::HandoverOutcome::Reboot) return Skip::Handover;
    return Skip::None;
}

// The PD Spec cable pick (pdspec::kPick*) of the identity the charger test ran with: the chained run presents what the charger saw
// (same card lane), not the PD Spec page's pick. Off runs on the real cable with no re-attach. 0 = no pick holds it (a saved clone
// past the pick range): the chain is refused, never run with another cable.
constexpr std::uint8_t pick_of(const ctcable::Choice& c) {
    namespace sc = pdspec;
    if (c.kind == ctcable::Kind::Off) return sc::kPickOff;
    if (c.kind == ctcable::Kind::Saved) return c.seq <= 255u - sc::kPickSaved ? std::uint8_t(sc::kPickSaved + c.seq) : std::uint8_t(0);
    if (c.seq == 0) return sc::kPick5A;
    if (c.seq == 1) return sc::kPickEpr;
    return c.seq < sc::kPickSaved - sc::kPickBuiltin ? std::uint8_t(sc::kPickBuiltin + c.seq) : std::uint8_t(0);
}

// The [CT] log's word for a skip (packed; at most 12 characters unpacked: the binlog cuts %s there).
constexpr const char* skip_word(Skip s) {
    switch (s) {
    case Skip::None: return K2_P("none");
    case Skip::Off: return K2_P("off");
    case Skip::NotDeep: return K2_P("not Deep");
    case Skip::NotComplete: return K2_P("stopped");
    case Skip::Aborted: return K2_P("aborted");
    case Skip::Handover: return K2_P("handover");
    }
    return "?";
}

}  // namespace k2::spec_chain
