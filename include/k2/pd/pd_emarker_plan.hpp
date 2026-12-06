// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// How to read a cable's e-marker, chosen from the link state (pure, host-tested in
// tests/test_fusb302_scan.cpp).
//
//  Vconn - nothing supplies VBUS, OR the K2 itself owns Rd on a live source (not inline): the K2
//          powers the cable on the idle CC line (keeping Rd on the live CC line when attached) and
//          sends SOP' Discover Identity itself. While the K2 owns a contract, Auto-CRC is on and
//          CONTROL1 disables SOP' receive, so passive sniffing would be deaf.
//  Sniff - an external sink is inline (or the K2 is a passive observer on a live rail without Rd):
//          the source is the VCONN source and talks SOP' to the cable at attach. The K2 only listens:
//          Rd stays untouched, CC switches and BMC routing stay untouched, SOP' receive stays enabled.
//          Injecting would drop Rd or collide with the source.
#pragma once
#include "k2/pd/pd_link.hpp"

namespace k2::pd {

enum class EmarkerMode : unsigned char { Vconn, Sniff };

constexpr EmarkerMode emarker_mode(bool attached, bool vbus_known, std::int32_t vbus_mv,
                                   bool own_rd = false, bool inline_mode = false) {
    if (!attached) return EmarkerMode::Vconn;
    if (vbus_known && vbus_mv < kVSafe0Mv) return EmarkerMode::Vconn;   // below vSafe0V: no source
    if (!inline_mode && own_rd) return EmarkerMode::Vconn;              // K2 owns Rd: active attached scan
    return EmarkerMode::Sniff;   // inline or passive observer on a live rail: never fight a source
}

}  // namespace k2::pd
