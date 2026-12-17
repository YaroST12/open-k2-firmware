// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger test's SuperVOOC ceiling stage, the pure part: what the stage reads of the guarded trigger, when it ends,
// and how its result reads on the screen and in the remote readout.
//
// NO LOAD. The stage runs the guarded trigger (k2/fastcharge/svooc_trig.hpp) with the Probe profile: the K2 answers the
// adapter as a phone would and asks for 1.5, 4.0, 6.3 and 10.9 A in turn (0x86 words 0x00F, 0x028, 0x03F, 0x06D, 100 mA
// per count). Nothing is drawn: the 0x86 reply is the K2's own word, so the "ceiling" is the highest ask under which the
// adapter went on talking (kAcceptPolls on-script 82 polls), the current the adapter accepted to be asked for. It is read
// from the protocol, never tested by load, and it is not a measured current. The word carries no voltage.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/fastcharge/svooc_run.hpp"
#include "k2/fastcharge/svooc_script.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/chargertest/text_out.hpp"

namespace k2::svooc_ceiling {

// Opt-in per run (never in a preset): Off = no stage; On = the trigger's guards all stay active; UsbA = the operator
// states a legacy USB-A port with the top port empty, so the far-sink refusal is waived (svooc_run.hpp Params usb_a).
enum class Mode : std::uint8_t { Off, On, UsbA };
inline constexpr std::uint8_t kModeCount = 3;

// How the stage ended. None = not run (or still running). Refused = the trigger's start guards said no (End detail =
// svooc::Refusal); NoAdapter = the adapter never spoke to the K2's wake (a plain VOOC charger, or a cable that does not
// carry D+/D-); Aborted = a guard or the adapter ended the session early (detail = svooc::Abort), the ceiling stays what
// had been accepted so far; Cap = the stage's time cap ended it; Judged = every rung of the ladder was asked and judged;
// Cancelled = the run was stopped; Stopped = the adapter talked, then went quiet with no guard tripped (every no-load session
// so far: ~3.3 s after the wake on the OnePlus 120 W brick): a normal outcome, read as "stopped at <time>" with what had been
// claimed until then and the highest VBUS seen. Appended last: the remote and tools/k2_remote.py keep the numbers.
enum class End : std::uint8_t { None, Refused, NoAdapter, Aborted, Cap, Judged, Cancelled, Stopped };
inline constexpr std::uint8_t kEndCount = 8;

inline constexpr std::uint32_t kCapS = 12;                     // the trigger's own run cap for the stage
inline constexpr std::uint32_t kCapMs = kCapS * 1000;
inline constexpr std::uint32_t kExitGraceMs = 6000;            // after the stop: how long the exit watch may still hold the lines
inline constexpr std::size_t kLadder = 4;                      // rungs of the Probe ladder
// An adapter that spoke and then sent no edge for this long has ended the session (it polls 0x82 every ~44 ms while it talks).
inline constexpr std::uint32_t kQuietMs = 500;
// VBUS under vSafe5V this long in the release after the stage: the adapter dropped its output (hardware 2026-11-15, OnePlus
// 120 W: 7.98 V -> 0.74 V in 60 ms, 80 ms after the release) and the run brings it back with an Rd cycle.
inline constexpr std::uint32_t kDropMs = 200;

constexpr const char* name(Mode m) { return m == Mode::On ? "on" : m == Mode::UsbA ? K2_P("usb-a") : "off"; }
constexpr const char* name(End e) {
    switch (e) {
    case End::None: return "none";
    case End::Refused: return K2_P("refused");
    case End::NoAdapter: return K2_P("no adapter");
    case End::Aborted: return K2_P("aborted");
    case End::Cap: return "cap";
    case End::Judged: return K2_P("judged");
    case End::Cancelled: return K2_P("cancelled");
    case End::Stopped: return K2_P("stopped");
    }
    return "?";
}

// The mA a 0x86 word stands for (100 mA per count), clamped to the 9-bit word's range.
constexpr std::uint32_t ceiling_ma(std::uint16_t word) { return std::uint32_t(word > 0x1FF ? 0x1FF : word) * 100u; }

// Every rung of the ladder was asked and the last one stood for kAcceptPolls polls: nothing left to learn from the session.
constexpr bool ladder_judged(std::span<const svooc::Responder::Ask> asks) {
    if (asks.size() < kLadder) return false;
    return asks[asks.size() - 1].after >= svooc::kAcceptPolls;
}

// What the stage knows of the trigger at one poll.
struct Live {
    bool running = false;          // svooc_trig::running()
    bool judged = false;           // ladder_judged() of the asks
    std::uint8_t abort = 0;        // svooc::Abort of the report
    std::uint8_t commands = 0;     // saturating: did the adapter say anything at all
    std::uint32_t quiet_ms = 0;    // ms since the adapter's last D+/D- edge of this wake (0 before it spoke)
};

// The stage's ending for one poll: End::None while it goes on. `elapsed_ms` since the start. A running session that is
// judged or past the cap is asked to stop by the caller (the trigger's exit watch then ends it); once it is not running the
// ending is read from why the trigger stopped.
constexpr End end_of(const Live& l, std::uint32_t elapsed_ms) {
    if (l.running) {
        if (l.judged) return End::Judged;
        if (l.commands > 0 && l.quiet_ms >= kQuietMs) return End::Stopped;   // the adapter ended the session: stop the trigger
        if (elapsed_ms >= kCapMs + kExitGraceMs) return End::Cap;
        return End::None;
    }
    if (l.judged) return End::Judged;
    const auto a = static_cast<svooc::Abort>(l.abort);
    if (a == svooc::Abort::NoAdapter || (a == svooc::Abort::None && l.commands == 0)) return End::NoAdapter;
    if (a == svooc::Abort::TimeCap) return End::Cap;
    if (a == svooc::Abort::Stopped) return End::Cancelled;
    return End::Aborted;
}

// What the stage recorded (charger_test::Evidence): the highest ask the adapter went on under, how it ended, the highest VBUS
// the trigger saw (mV), when the adapter's last edge came (ms after the wake) and, for an abort, its cause (svooc::Abort).
struct Outcome {
    std::uint16_t word = 0;
    End end = End::None;
    std::uint16_t vmax_mv = 0;
    std::uint16_t stop_ms = 0;
    std::uint8_t why = 0;
};

// An abort's cause in at most 10 characters for the Results row (svooc::name(Abort) is the log's longer form).
constexpr const char* abort_word(std::uint8_t why) {
    switch (static_cast<svooc::Abort>(why)) {
    case svooc::Abort::None: return "";
    case svooc::Abort::Overvoltage: return K2_P("over 12V");
    case svooc::Abort::Current: return K2_P("current");
    case svooc::Abort::OffScript: return K2_P("off-script");
    case svooc::Abort::HostGone: return K2_P("host gone");
    case svooc::Abort::NoMonitor: return K2_P("no monitor");
    case svooc::Abort::Sink: return "sink";
    case svooc::Abort::PdContract: return "PD";
    case svooc::Abort::Storm: return K2_P("edge storm");
    case svooc::Abort::NoAdapter: return K2_P("no adapter");
    case svooc::Abort::TimeCap: return K2_P("time cap");
    case svooc::Abort::Stopped: return K2_P("stopped");
    case svooc::Abort::ContractLost: return K2_P("PD lost");
    case svooc::Abort::ContractChanged: return K2_P("PD changed");
    }
    return "?";
}

// The power the claim stands for: the highest VBUS the trigger saw x the ask, in whole watts (mV x mA / 1e6, rounded). A claim read
// from the protocol, not a drawn power. 11020 mV x 0x06D (10.9 A) = 120 W.
constexpr std::uint32_t claim_w(std::uint16_t vmax_mv, std::uint16_t word) {
    return round::mv_ma_to_w(vmax_mv, ceiling_ma(word));
}
inline constexpr std::size_t kCapChars = 56;   // the buffer every caller of format_cap holds (the longest phrase is 48 characters)

// The full words (the shell and the web dashboard mirror them: k2_remote.svooc_cap_text, k2proto svoocCapText; the K2's Results row
// reads format_row). The ask is what the K2 claimed in the protocol (100 mA per count), never a drawn current:
//   Stopped: "stopped at 3.3s, <=11.0V, 10.9A 120W claimed" (the adapter's last edge, the top VBUS, the ask it went on under,
//            and the power that pair claims);
//   Aborted: "aborted: sink, <=8.0V, none claimed" (the cause's short word; "aborted, ..." with none recorded);
//   any other run: "<=11.1V, 10.9A 121W claimed" ("none claimed" without an accepted ask; no VBUS part when none was read).
//   The watts are the top VBUS x the ask in whole W (kClaimW): a claim read from the protocol, never a drawn power, so the
//   word "claimed" stays; no VBUS read or no ask leaves them out. The longest phrase is 48 characters (kCapChars).
//   "<=" reads "VBUS stayed at or under"; units take no space (k2-micro-gui copy rule);
//   "refused" / "no adapter" when nothing ran, "-" while it runs. Tenths are rounded. No stdio on the device: digits by hand.
// Returns the length; a short buffer cuts the text (always terminated).
inline std::size_t format_cap(const Outcome& c, std::span<char> out) {
    if (out.empty()) return 0;
    char tmp[kCapChars] = {};
    report_card::detail::Out o{tmp, sizeof tmp};   // the card's writer (text_out.hpp): one copy of the helpers
    const auto put = [&](const char* s) { o.str(s); };
    const auto tenths = [&](std::uint32_t t) {   // "12.5"
        o.u(t / 10u);
        if (o.n + 3 < sizeof tmp) { o.ch('.'); o.ch(char('0' + t % 10u)); }
    };
    if (c.end == End::Refused) put(K2_P("refused"));
    else if (c.end == End::NoAdapter) put(K2_P("no adapter"));
    else if (c.end == End::None) put("-");
    else {
        if (c.end == End::Stopped) { put(K2_P("stopped at ")); tenths(round::milli_to_tenths(static_cast<std::uint32_t>(c.stop_ms))); put("s, "); }
        if (c.end == End::Aborted) {
            const char* w = abort_word(c.why);
            if (*w) { put(K2_P("aborted: ")); put(w); put(", "); } else put(K2_P("aborted, "));
        }
        if (c.vmax_mv) { put("<="); tenths(round::milli_to_tenths(static_cast<std::uint32_t>(c.vmax_mv))); put("V, "); }
        if (c.word) {
            tenths(ceiling_ma(c.word) / 100u);
            put("A ");
            if (c.vmax_mv) {   // "120W ": the claim in whole watts
                o.u(claim_w(c.vmax_mv, c.word));
                put("W ");
            }
            put(K2_P("claimed"));
        }
        else put(K2_P("none claimed"));
    }
    const std::size_t n = o.n < out.size() - 1 ? o.n : out.size() - 1;
    for (std::size_t i = 0; i < n; ++i) out[i] = tmp[i];
    out[n] = '\0';
    return n;
}

// The K2 Results "SV cap" row, at most two grid lines (user, 2026-11-30): the ceiling volts, amps and watts, "<=11.0V 10.9A 120W".
// An abort shows its cause (abort_word) where the watts were, "<=12.0V 10.9A edge storm"; "aborted" after the watts when no cause
// was recorded, "none aborted" without an accepted ask. The stop time and "claimed" stay on the web (format_cap's words); no
// accepted ask "<=8.0V none". "refused" / "no adapter" / "-" as format_cap. Returns the length; a short buffer cuts.
inline constexpr std::size_t kRowChars = 28;   // "<=36.0V 51.1A 1840W aborted": 27 characters
inline std::size_t format_row(const Outcome& c, std::span<char> out) {
    if (out.empty()) return 0;
    char tmp[kRowChars] = {};
    report_card::detail::Out o{tmp, sizeof tmp};
    const auto put = [&](const char* s) { o.str(s); };
    const auto num = [&](std::uint32_t v, bool tenth) {   // "12.5" (tenths) or "131"
        o.u(tenth ? v / 10u : v);
        if (tenth && o.n + 3 < sizeof tmp) { o.ch('.'); o.ch(char('0' + v % 10u)); }
    };
    if (c.end == End::Refused) put(K2_P("refused"));
    else if (c.end == End::NoAdapter) put(K2_P("no adapter"));
    else if (c.end == End::None) put("-");
    else {
        if (c.vmax_mv) { put("<="); num((std::uint32_t(c.vmax_mv) + 50u) / 100u, true); put("V "); }
        if (c.word) {
            num(ceiling_ma(c.word) / 100u, true);
            put("A");
            const char* why = c.end == End::Aborted ? abort_word(c.why) : "";
            if (*why) { put(" "); put(why); }   // the cause in the watts' place
            else if (c.vmax_mv) { put(" "); num(claim_w(c.vmax_mv, c.word), false); put("W"); }
            if (c.end == End::Aborted && !*why) put(K2_P(" aborted"));
        } else {
            put(K2_P("none"));
            if (c.end == End::Aborted) put(K2_P(" aborted"));
        }
    }
    const std::size_t n = o.n < out.size() - 1 ? o.n : out.size() - 1;
    for (std::size_t i = 0; i < n; ++i) out[i] = tmp[i];
    out[n] = '\0';
    return n;
}

// The Results "OPPO" fact row: the OPPO test's cable and its outcome in one line. The charger's SOP' AUTH challenge is never answered
// (no keys), so it reads "auth unanswered (N)" with the count seen; the ceiling stage's words (format_cap) follow when it ran
// (`with_cap`): "cable presented, auth unanswered (3), <=11.1V, 10.9A 121W claimed". With no PD link (`no_pd`, kOppoNoPd) the auth part
// reads "no PD link, auth not asked". Facts of the protocol, never a verdict, and no
// hold time is judged. The longest phrase is 93 characters (no PD link; 90 with a count) in kOppoChars. Returns the length; a short buffer cuts the text.
// The OPPO identity's wire byte (charger svooc-cap reply): 0 = not presented, 1 = presented, 2 = presented on a run that heard no PD
// source caps and no challenge (Huawei 100W USB-A, 2026-12-17): no PD link, so no SOP' challenge could come; the row says so.
inline constexpr std::uint8_t kOppoNone = 0, kOppoPresented = 1, kOppoNoPd = 2;
constexpr std::uint8_t oppo_cable_code(bool cable, unsigned num_pdos, std::uint16_t auth) {
    return !cable ? kOppoNone : num_pdos == 0 && auth == 0 ? kOppoNoPd : kOppoPresented;
}
inline constexpr std::size_t kOppoChars = 96;
inline std::size_t format_oppo(std::uint16_t auth, const Outcome& c, bool with_cap, std::span<char> out, bool no_pd = false) {
    if (out.empty()) return 0;
    char tmp[kOppoChars] = {};
    report_card::detail::Out o{tmp, sizeof tmp};
    if (no_pd) {
        o.str(K2_P("cable presented, no PD link, auth not asked"));
    } else {
        o.str(K2_P("cable presented, auth unanswered ("));
        o.u(auth);
        o.str(")");
    }
    if (with_cap) {
        o.str(", ");
        o.n += format_cap(c, std::span<char>(tmp + o.n, sizeof tmp - o.n));
    }
    const std::size_t n = o.n < out.size() - 1 ? o.n : out.size() - 1;
    for (std::size_t i = 0; i < n; ++i) out[i] = tmp[i];
    out[n] = '\0';
    return n;
}

// The VOOC family's ident command as the Results "VOOC id" row reads it: "0xAC". 0 (none heard) or a buffer shorter than the
// whole word writes "" (never a cut). Returns the length.
inline std::size_t format_ident(std::uint8_t ident, std::span<char> out) {
    if (out.empty()) return 0;
    out[0] = '\0';
    if (!ident || out.size() < 5) return 0;
    constexpr char hex[] = "0123456789ABCDEF"; // k2-plain: char array
    out[0] = '0'; out[1] = 'x'; out[2] = hex[ident >> 4]; out[3] = hex[ident & 0xF]; out[4] = '\0';
    return 4;
}

}  // namespace k2::svooc_ceiling
