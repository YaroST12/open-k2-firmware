// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard on the K2 (src/guard/guard_hw.cpp): the one Service, its facts from the drivers, and its actions through the
// same calls the remote and the pages use. The host tests stub service() (tests/ui_stubs.cpp).
#pragma once

#include <cstdint>

#include "k2/guard/guard.hpp"

namespace k2 {
class Remote;
class Ui;
}

namespace k2::guard::hw {

void init(bool warm_reset);                                  // a warm reset ends what ran, says so, and switches a supply off
void poll(std::uint32_t now_ms, Remote& remote, Ui& ui);     // right after the power monitor's sample
void fast(std::uint32_t now_ms);                             // from the LCD idle hook: the fuses inside a long redraw
Service& service();

}  // namespace k2::guard::hw
