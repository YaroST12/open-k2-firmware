// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The port's cable, a property the host sets (`pd attach --cable`): none, or one of the built-in e-marker identities,
// presented as a plugged cable is: the identity armed (emk_spoof) and its Ra on CC1 before the Rd on CC2 (fusb302::ra_set).
// `pd detach` takes Ra, Rd and switches off together and the identity stays; the next attach puts them back. `stop`, a reboot
// and cable "none" clear it. Nothing is stored. It works only with the charger straight in the top plug: a one-wire cable is
// seen once the Ra is up (fusb302::ra_one_wire) and drops it. So does a port left without VBUS and Rp for 30 s (not under
// `pd detach`), or a source that shows only on the Ra line for 2 s. Anything else that takes the Ra off or arms another
// identity (a run, a load inline, `emarker spoof`) ends it too.
#pragma once
#include <cstdint>

#include "k2/pd/emrec.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::port_cable {

// The wire byte (PD_ATTACH, PD_TRIGGER_STATUS): 0 = none, n = built-in identity n - 1 (emrec::builtin_info).
inline constexpr std::uint8_t kKeep = 0xFF;    // PD_ATTACH without the byte
inline constexpr std::uint8_t kOther = 0xFF;   // PD_TRIGGER_STATUS: an armed identity that is not a built-in
inline constexpr std::uint8_t kLast = emrec::kBuiltinIdEnd;

std::uint8_t shown();   // what the K2 presents: the PD_TRIGGER_STATUS byte, whoever armed it
bool holds();           // the armed identity is the one set here

// Before `want` is applied: a spoof someone else armed stays, and a cable that answered on this attach cannot be stood in for.
pd::Err check(std::uint8_t want);
bool differs(std::uint8_t want);   // applying `want` needs a fresh attach
// The port is detached: arm `want` (0 = disarm) and attach at `at_ms` (poll). false = the identity could not be armed.
bool change(std::uint8_t want, std::uint32_t at_ms);
bool pending();   // that attach is still to come
void cancel();    // `pd detach`: it does not come
bool present();   // the Ra, before an attach puts the Rd on. true with nothing held; false = the Ra mode refused
void clear();     // `stop`
void poll(std::uint32_t now_ms, bool run_busy);

}  // namespace k2::port_cable
