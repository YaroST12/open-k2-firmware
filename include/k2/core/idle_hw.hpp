// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The idle glue: feeds the pure idle machine (k2/core/idle.hpp) from the live firmware and applies what it decides: the
// backlight level, the panel sleep and wake, the UI's paint gate and the AHB divider. The main loop calls service() every
// 20 ms before the UI tick; the button path calls press() / touch(); the remote dispatcher calls request() before each
// command runs. The settings are idle::Config; the bench levers (force, forced divider, wake-on-remote) are RAM only.
//
// The core clock (idle::clock_div): 120 MHz by default; 240 MHz while a tool owns the ports or something in Block runs, from
// VBUS coming up (an attach) for 2 s and from a key press to the end of a page switch, but no switch for a paint inside a PD
// exchange. Dim and Off run at 120 too: at 60 MHz the K2 missed the Request to a source's first Source_Capabilities (4 of 4
// attaches, 2026-12-22). A driver that is about to count core cycles on a wire asks through crm::full_clock(), so the clock is
// up before its first edge.
#pragma once

#include <cstdint>

#include "k2/core/idle.hpp"

namespace k2 {
class Ui;
}

namespace k2::idle_hw {

inline constexpr std::uint32_t kSaveDelayMs = 2000;    // one flash write per burst of PLUS/MINUS steps

// Who keeps the core at 240 MHz (Status::blocked), over a forced divider too: a running user of cycle timing or of a shared timer.
enum Block : std::uint8_t {
    kBlockLoad = 1 << 0,        // a load pulse on PA8
    kBlockUart2 = 1 << 1,       // USART2 claimed (the loop probe / a protocol lab)
    kBlockSniff = 1 << 2,       // the D+/D- edge sniffer is armed
    kBlockMonitor = 1 << 3,     // the passive SuperVOOC monitor is running
    kBlockFc = 1 << 4,          // a fast-charge trigger or scan runs, or a D+/D- line is not at its passive idle
};

struct Status {
    idle::State state = idle::State::Active;
    idle::Force force = idle::Force::Auto;
    std::uint8_t brightness_now = 100;     // what the PWM carries now (lcd::brightness()), 0 while the panel sleeps
    std::uint8_t panel = 0;                // 0 awake, 1 asleep, 2 waking
    std::uint8_t hclk_div = 1;             // the divider in force now
    std::uint8_t force_div = 0;            // the bench override, 0 = automatic
    std::uint8_t blocked = 0;              // Block bits
    std::uint32_t idle_s = 0;              // seconds since the last activity
    idle::Config cfg;
};

// Boot, after the file system is mounted: the saved levels and timeouts (defaults when none), and the crm::full_clock() hook.
void load_config();
// Every 20 ms from the slow tasks, before the UI tick. boot_screen = the QR screen owns the panel.
void service(Ui& ui, bool boot_screen, std::uint32_t now);
// A physical button went down. Returns whether it is delivered to the UI: false = it only woke the screen, drop the whole press.
bool press(std::uint32_t now);
// A remote request opens a page: the full clock from its first slice on, as a button press has it (pass_guard sees the paint a pass later).
void page_opens(std::uint32_t now);
// Any other physical button event (release, long press).
void touch(std::uint32_t now);
// A remote request is about to run. state_changing = it is not on the read-only list (remote::wakes_screen): it counts as
// activity (when Config::wake_on_remote). Shell input comes here too.
void request(bool state_changing, std::uint32_t now);
// Every main-loop pass: the full clock as VBUS comes up and while a page paints for the first time.
void pass_guard(const Ui& ui, std::uint32_t now);

Status status();
const idle::Config& config();
// Takes the whole config (clamped). Brightness and timeout changes are saved once kSaveDelayMs passes quiet and nothing runs on the ports.
// A level below idle::kMinSavedPct (a remote 0 %) applies live only; the saved level stays (idle_cfg::persisted).
void set_config(const idle::Config& c);
void force(idle::Force f);
void force_div(std::uint8_t n);   // 0 = automatic, else 1 / 2 / 4 / 8; refused values are ignored

}  // namespace k2::idle_hw
