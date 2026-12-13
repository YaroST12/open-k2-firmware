// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Board-level switch GPIOs whose circuit is still unknown (no schematic). Measured on hardware 2026-12-06/07
// (docs/hardware/PORTS.md, "Hardware findings: PB13, PB15 ..."):
// - PB13: driven low at start-up and never touched again. High biases D+, D-, CC1 and CC2 to ~1.7-2.0 V with nothing
//   plugged in: false active_cc / wake-sniff hits, the idle CC and pull-down probes refuse, and no e-marker read improves.
//   No use found; keep it low.
// - PB15: floating (analog) at boot; driving it low let a self-powered boot die when PLUS was released. fusb302_cold.cpp
//   drives it high, with PC14/PC15 floated, for the standalone VCONN scan only (VCONN +405 mV). On an attached read
//   (charger VBUS up, Rd on CC2) the same boost changed nothing: 3 of 3 SOP' tries still got no GoodCRC (2026-12-07).
#pragma once

namespace k2::board {

// Enable the GPIOB clock, drive PB13 low as a push-pull output, leave PB15 as an analog (floating) input.
void init();

}  // namespace k2::board
