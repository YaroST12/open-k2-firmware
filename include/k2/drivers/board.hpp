// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Board-level switch GPIOs (`PB13`, `PB15`):
// - `PB13` must stay driven low (`OutPp50`); driving it high biases `D+`/`D-`/`CC1`/`CC2` up to
//   ~1.71-1.99 V, causing false `active_cc=1` / false `wake-sniff` and breaking idle CC/pull-down probes.
// - `PB15` is left floating (`Mode::Analog`) at boot and driven high (`OutPp50`) during standalone
//   VCONN e-marker scans (`fusb302_cold.cpp`), raising VCONN by +405 mV.
#pragma once

namespace k2::board {

// Enable the GPIOB clock, drive PB13 low as a push-pull output, leave PB15 as an analog (floating) input.
void init();

}  // namespace k2::board
