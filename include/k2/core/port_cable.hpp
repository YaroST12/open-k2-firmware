// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The port's cable, a property the host sets (`pd attach --cable`): none, a built-in e-marker identity or a saved clone,
// presented as a plugged cable is: the identity armed (emk_spoof) and its Ra on CC1 before the Rd on CC2 (fusb302::ra_set).
// `pd detach` takes Ra, Rd and switches off together and the identity stays; the next attach puts them back. `stop`, a reboot
// and cable "none" clear it. Nothing is stored. It works only with the charger straight in the top plug: a one-wire cable is
// seen once the Ra is up (fusb302::ra_one_wire) and drops it. So does a port left without VBUS and Rp for 30 s (not under
// `pd detach`), or a source that shows only on the Ra line for 2 s. Anything else that takes the Ra off or arms another
// identity (a run, a load inline, `emarker spoof`) ends it too.
#pragma once
#include <cstdint>

#include "k2/pd/emk_quirk.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::port_cable {

// The wire byte (PD_ATTACH, PD_TRIGGER_STATUS): 0 = none, n = built-in identity n - 1 (emrec::builtin_info).
inline constexpr std::uint8_t kKeep = 0xFF;    // PD_ATTACH without the byte
inline constexpr std::uint8_t kOther = 0xFF;   // PD_TRIGGER_STATUS: an armed identity that is not a built-in
inline constexpr std::uint8_t kSaved = 0xFE;   // PD_ATTACH: a saved clone, its library id (u16) follows
inline constexpr std::uint8_t kLast = emrec::kBuiltinIdEnd;

// What PD_ATTACH asks of the port's cable.
struct Want {
    std::uint8_t cable;      // the wire byte
    std::uint16_t seq = 0;   // the library id, kSaved only
};

std::uint8_t shown();   // what the K2 presents: the PD_TRIGGER_STATUS byte, whoever armed it
std::uint16_t saved_seq();   // the library id of the saved clone set here and still armed, 0 = none
bool holds();           // the armed identity is the one set here

// Before `want` is applied: a spoof someone else armed stays, and a cable that answered on this attach cannot be stood in for.
pd::Err check(std::uint8_t cable);
bool differs(Want want);   // applying `want` needs a fresh attach
// The port is detached: arm the identity and attach at `at_ms` (poll). false = it could not be armed.
bool change(std::uint8_t cable, std::uint32_t at_ms);   // 0 = disarm, else a built-in
bool change_saved(std::uint16_t seq, const emrec::Record& rec, const emk_quirk::Quirks& quirks, std::uint32_t at_ms);
bool pending();   // that attach is still to come
void cancel();    // `pd detach`: it does not come
bool present();   // the Ra, before an attach puts the Rd on. true with nothing held; false = the Ra mode refused
void clear();     // `stop`
void poll(std::uint32_t now_ms, bool run_busy);

}  // namespace k2::port_cable
