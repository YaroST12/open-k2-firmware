// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Internal declarations shared between shell_hw.cpp (cold) and shell_hw_hot.cpp (K2_HOT).
#pragma once

#include <cstdint>
#include <string_view>

#include "k2/core/build_config.h"
#include "k2/core/shell.hpp"
#include "tusb.h"

// The CDC command parser is built only for the lab (K2_LAB=1); the shipping image keeps the port for the log tap and the debug
// stream, and tools/k2sh.py runs the shell words over HID. A K2_SELFTEST=1 image without the lab answers the one word
// `selftest` (the perf gate's), so it carries the shipping code plus the selftest and nothing else.
#define K2_SHELL_CMDS K2_LAB

namespace k2 {
class Remote;
class Ui;
}  // namespace k2

namespace k2::shell_hw::detail {

inline constexpr int kLabAbortMv = 12000;   // lab commands (no `fc trigger` running) drop the lines above this

// The shell's state in one object (one literal-pool base per function); zero-initialised and constinit (shell_hw.cpp), so it
// stays in .bss.
struct State {
    bool session = false;          // the host has the port open (DTR) and the link is up
    bool fc_started = false;       // a trigger this shell started and has not reset
    bool raw_dp = false, raw_dm = false;   // a raw level is driven
    bool log_on = false;           // `log on`
    bool putting = false;          // put() is part-way through a text: the log tap keeps out of it
    std::uint32_t silent_until = 0;   // `pd silent` deadline (ms), 0 = not silent
    Remote* remote = nullptr;
    Ui* ui = nullptr;
};
extern State g_st;
extern shell::Shell* const g_shell_ptr;

inline bool session_up() { return tud_mounted() && !tud_suspended() && tud_cdc_connected(); }

void put(std::string_view s);
void raw_to_hiz();
void silent_end();
void session_end();
#if K2_SELFTEST && !K2_SHELL_CMDS
void selftest_feed(const char* p, std::uint32_t n);   // typed bytes; a line `selftest` runs it, any other line is refused
#endif

}  // namespace k2::shell_hw::detail
