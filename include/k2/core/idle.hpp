// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The idle machine: when the K2 sits unattended the screen dims, then turns off, and (while dim or off) the core clock may drop.
// Pure timing and activity rules, no hardware; the glue that applies the outputs (backlight, panel, HCLK divider) and feeds the
// inputs is src/core/idle_hw.cpp, the persisted settings are in src/ui/uiprefs.cpp.
//
// States: Active -> Dim (after dim_after_s of no activity) -> Off (after off_after_s). A timeout of 0 means never; an off
// timeout at or below the dim timeout skips the dim step. Dim keeps painting the full content and only lowers the backlight
// (to the smaller of dim_brightness and brightness); Off turns the panel off and stops painting.
// Off is only for a K2 with nothing attached: while VBUS is present on the measured port (at or above kVbusPresentMv, the
// level the UI calls Live) the idle time stops at Dim however long it grows. VBUS crossing that level either way is activity.
// An explicit force(Off) from the bench still holds the screen off.
//
// Activity restarts the idle time (the machine never goes back from Off on its own):
//   - a button press (press()): in Active it is delivered and restarts the timer; in Dim or Off it only wakes the screen and is
//     swallowed (press() returns false, the glue drops that whole press);
//   - VBUS appearing, disappearing or moving by more than max(250 mV, 2.5 %) against the last value that counted;
//   - bus current above 50 mA, either direction;
//   - any PD message or attach / detach (Inputs::pd_event, one tick per event batch);
//   - busy (a tool or charger test running, the boot screen): holds Active for as long as it lasts;
//   - an alarm (Home W alarm, an Error footer): holds Active for as long as the glue reports it;
//   - a state-changing remote command (remote_activity()), only when Config::wake_on_remote is set. A plain ping or read
//     must never wake the screen: the glue only calls remote_activity() for commands that change something.
//
// force() pins the state for the bench (the remote "power" command): Active holds the screen awake, Dim and Off pin it down
// until a press (which wakes and releases the pin) or force(Auto). Auto restarts the idle time.
//
// low_clock_ok tells the glue the 60 MHz clock is fine: in Dim or Off, with no PD contract being negotiated and nothing
// busy. Any activity above returns to Active in the same tick, so the clock is up again before the work is handled (clock_div).
//
// All times are the 32-bit millisecond clock. The machine adds each tick's elapsed time to a saturating idle counter, so the
// clock wrap is harmless and an idle period longer than the wrap never reads as activity. A stamp older than the last one
// (callers sample the clock at different points of a loop pass) adds nothing.
#pragma once

#include <cstdint>

namespace k2::idle {

enum class State : std::uint8_t { Active, Dim, Off };
enum class Force : std::uint8_t { Auto, Active, Dim, Off };

inline constexpr std::int32_t kVbusStepMv = 250;       // a VBUS move above max(this, kVbusStepPermille) is activity
inline constexpr std::int32_t kVbusStepPermille = 25;  // 2.5 % of the reference
inline constexpr std::int32_t kVbusPresentMv = 1000;   // VBUS at or above this = something is attached (the UI's Live level)
inline constexpr std::int32_t kBusActiveMa = 50;       // |IBUS| above this is activity
inline constexpr std::uint32_t kPdQuietMs = 2000;       // PD traffic this recent keeps the clock up (a contract is being set up or changed)
inline constexpr std::uint8_t kMaxPct = 100;
inline constexpr std::uint8_t kMinSavedPct = 10;       // a saved or Settings level never goes below this (0 % is a black screen at boot)

// Inputs::pd_negotiating: the sink engine is mid-negotiation (not Idle, Ready or Failed), or a PD message / VBUS record is younger
// than kPdQuietMs. A settled quiet contract, a PD-silent source and passive inline are not negotiating.
constexpr bool pd_settling(bool sink_in_flight, std::uint32_t since_pd_ms) { return sink_in_flight || since_pd_ms < kPdQuietMs; }

// The glue writes the backlight when the panel is settled (awake, repainted) and the level on the PWM differs from the wanted one.
// Compare the level the PWM carries, not the one last asked for: sleeping the panel zeroes the PWM and a wake back to the same
// level would otherwise never re-light it.
constexpr bool backlight_write_due(bool settled, std::uint8_t on_pwm, std::uint8_t wanted) { return settled && on_pwm != wanted; }

// The core clock as a divider of 240 MHz. 120 MHz is the everyday clock: the buses, the ADC and the LCD run as at 240 MHz
// (crm.hpp), PD replies stay far inside their limits. 240 MHz is for what counts in microseconds or judges the charger's timing: a
// D+/D- engine, a load pulse, a UART lab, Ripple, a tool that owns the ports; an attach (VBUS comes up: the source's first
// Source_Capabilities race the end of the attach sniff, and lost once in 11 attaches at 120 MHz, 4 in 4 at 60); a page switch,
// from the key press on (Home paints in 56 ms, in 99 at 120 MHz). The holds keep back-to-back steps from toggling it. 60 MHz is
// for an unattended K2 (Output::low_clock_ok).
inline constexpr std::uint8_t kFullDiv = 1, kRunDiv = 2, kLowDiv = 4;
inline constexpr std::uint32_t kBoostHoldMs = 2000;   // after a tool's last step, or VBUS coming up
inline constexpr std::uint32_t kPaintHoldMs = 300;    // after a key press or the last slice of a page's first paint

// The full clock asked for until a time; the longest ask wins.
struct Boost {
    std::uint32_t end = 0;
    bool on = false;
    void hold(std::uint32_t now_ms, std::uint32_t ms) {
        if (!active(now_ms) || static_cast<std::int32_t>(now_ms + ms - end) > 0) end = now_ms + ms;
        on = true;
    }
    bool active(std::uint32_t now_ms) {
        if (on && static_cast<std::int32_t>(now_ms - end) >= 0) on = false;
        return on;
    }
};
// VBUS coming up through kVbusPresentMv: true once per rise.
struct VbusRise {
    bool lit = false;
    bool step(std::int32_t mv) {
        const bool was = lit;
        lit = mv >= kVbusPresentMv;
        return lit && !was;
    }
};

struct ClockIn {
    std::uint8_t now = kFullDiv;    // the divider in force
    std::uint8_t forced = 0;        // the bench override, 0 = automatic; a cycle user still wins
    bool cycle_user = false;        // cycle timing or a shared timer runs (idle_hw::Block but the hold), or Ripple
    bool busy = false;              // Inputs::busy
    bool boosted = false;           // Boost::active
    bool low_ok = false;            // Output::low_clock_ok and the glue's own conditions (panel asleep, no hold)
    bool pd_negotiating = false;    // Inputs::pd_negotiating: a slower clock waits until it is over
};
constexpr std::uint8_t clock_div(const ClockIn& in) {
    if (in.cycle_user) return kFullDiv;
    if (in.forced != 0) return in.forced;
    const std::uint8_t want = in.busy || in.boosted ? kFullDiv : in.low_ok ? kLowDiv : kRunDiv;
    return in.pd_negotiating && want > in.now ? in.now : want;
}

struct Config {
    std::uint16_t dim_after_s = 60;        // 0 = never
    std::uint16_t off_after_s = 300;       // 0 = never
    std::uint8_t brightness = 100;         // percent, 0..100 live; a remote 0 lasts until reboot (idle_cfg::persisted)
    std::uint8_t dim_brightness = 30;      // percent, 0..100 live, saved 10..100
    bool wake_on_remote = true;            // a state-changing remote command counts as activity (RAM only)
};

struct Inputs {
    std::uint32_t now_ms = 0;
    bool busy = false;
    bool alarm = false;
    bool pd_negotiating = false;           // a contract is being set up or changed (pd_settling): the core clock stays up
    bool pd_event = false;                 // a PD message or attach / detach since the last tick
    bool vbus_known = false;
    std::int32_t vbus_mv = 0;
    std::int32_t ibus_ma = 0;
};

struct Output {
    State state = State::Active;
    std::uint8_t brightness = kMaxPct;     // target backlight, percent
    bool panel_on = true;
    bool paint = true;                     // the UI may paint (false only in Off)
    bool low_clock_ok = false;
    bool woke = false;                     // the screen left Off since the last tick: repaint everything
};

class Machine {
public:
    const Config& config() const { return cfg_; }
    void set_config(const Config& c);

    // One pass of the glue (every 20 ms is plenty): folds the inputs in and returns what to apply.
    Output tick(const Inputs& in);
    // A button press (the press-down). Returns whether the press is delivered to the UI (false: it only woke the screen).
    bool press(std::uint32_t now_ms);
    // Any other button activity (release, long press): restarts the idle time.
    void touch(std::uint32_t now_ms);
    // A state-changing remote command arrived. Wakes only with Config::wake_on_remote.
    void remote_activity(std::uint32_t now_ms);

    void force(Force f);
    Force force_mode() const { return force_; }
    State state() const { return state_; }
    std::uint32_t idle_s() const { return idle_ms_ / 1000u; }

private:
    void advance(std::uint32_t now_ms);
    State effective() const;
    void settle();

    Config cfg_;
    State state_ = State::Active;
    Force force_ = Force::Auto;
    bool started_ = false;
    bool vref_valid_ = false;
    bool woke_ = false;
    std::uint32_t last_ms_ = 0;
    std::uint32_t idle_ms_ = 0;
    std::int32_t vref_mv_ = 0;
    bool present_ = true;   // VBUS present on the measured port; true until a reading says otherwise (never Off on a guess)
};

}  // namespace k2::idle
