// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FC tools' way out of the K2's own PD session (pure, host-tested). After `pd attach`, a PD request or a PD Spec run the K2 keeps its
// own 5 V contract, and the link guard read it as "PD or load active": `fc trigger` / `fc scan` depended on the test before them (mixed
// soak 2026-12-10). When that session is the only thing behind the guard, the trigger leaves it the charger test's way: Rd off until VBUS
// is dark, a PD-silent Rd attach, kExitSettleMs at vSafe5V, then the D+/D- handshake. A load, a latched sink, a foreign Request, a
// pinned Rd or a K2 fed by this VBUS, a presented cable, a held raise, a run or a user's re-read keep the refusal, logged by name.
//
// A dark charger takes the same way: a USB-C charger feeds nothing until it sees an Rd, and a handshake on 0 V ended "unsupported"
// (2026-12-24). The K2 presents its PD-silent Rd only when it is alone with the charger and presents nothing yet; else, and when
// VBUS does not come, the request ends "no VBUS".
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/strpack.hpp"

#include "k2/fastcharge/fc_engine.hpp"
#include "k2/pd/link_guard.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_link.hpp"

namespace k2::fc {

// What decides it. The probe gives the guard's facts (pd_active, a load, the inline latch, a foreign Request); its VBUS is the
// ~2.5 s average, so the vSafe5V window reads vbus_mv, the fast reading (-1 = unknown): just after an attach the average still
// holds the dark line. own_rd = the K2 presents an Rd of its own (fusb302::own_rd); own_contract = the K2's own sink holds the
// contract (Ready, not a PD-silent attach): the K2 never hears its own Request, so the probe's sink_request_seen is a foreign
// sink's and never the proof of ours (hardware 2026-12-10). pinned = a boot-pinned Rd or a K2 fed by this VBUS (no host): the
// detach would cut its own supply. ra = the Ra mode (a presented cable, the user's). run = a run owns the line (charger test, PD
// Spec, PD Stress, twin). reread = a re-read runs; auto_read = it is the attach's own auto read (survey::auto_wire_running), which
// yields to any tool (the detach aborts it), so only a re-read the user asked for keeps the line. For the dark line alone: other =
// another device was seen (a sink behind the K2, a dual-role port), listening = a listen or an interrogation has the line.
struct OwnSession {
    link::Probe probe{};
    std::int32_t vbus_mv = -1;
    bool own_rd = false, own_contract = false, pinned = false, ra = false, run = false, reread = false, auto_read = false;
    bool other = false, listening = false;
};

// Why the exit is not taken: one bit per failing input, 0 = take it.
inline constexpr std::uint16_t kWhyNoPd = 1u << 0, kWhyInline = 1u << 1, kWhyLoad = 1u << 2, kWhyForeign = 1u << 3,
                               kWhyNoRd = 1u << 4, kWhyNoContract = 1u << 5, kWhyPinned = 1u << 6, kWhyRa = 1u << 7,
                               kWhyRun = 1u << 8, kWhyReread = 1u << 9, kWhyVbus = 1u << 10, kWhyOwnRd = 1u << 11,
                               kWhyOther = 1u << 12, kWhyListen = 1u << 13;
inline constexpr unsigned kWhyCount = 14;

constexpr bool dark(std::int32_t vbus_mv) { return vbus_mv >= 0 && vbus_mv < pd::kVSafe0Mv; }

// What keeps the K2 off the line, 0 = nothing. With VBUS up: it is the K2's own PD session and nothing else (the guard's reason is the
// contract, no sink is latched, draws current or sent a Request, the Rd and the contract are ours and free to drop, VBUS is at
// vSafe5V). On a dark line: the K2 is alone with the port and presents nothing, so an Rd of its own may go on.
constexpr std::uint16_t line_refusal(const OwnSession& s) {
    const link::Probe& p = s.probe;
    std::uint16_t m = 0;
    if (p.sticky_inline) m |= kWhyInline;
    if (link::far_sink_draws(p)) m |= kWhyLoad;
    if (p.sink_request_seen) m |= kWhyForeign;
    if (s.pinned) m |= kWhyPinned;
    if (s.ra) m |= kWhyRa;
    if (s.run) m |= kWhyRun;
    if (dark(s.vbus_mv)) {
        if (p.pd_active) m |= kWhyNoContract;
        if (s.own_rd) m |= kWhyOwnRd;
        if (s.reread) m |= kWhyReread;
        if (s.other) m |= kWhyOther;
        if (s.listening) m |= kWhyListen;
        return m;
    }
    if (link::inline_reason(p) != link::Reason::PdContract) m |= kWhyNoPd;
    if (!s.own_rd) m |= kWhyNoRd;
    if (!s.own_contract) m |= kWhyNoContract;
    if (s.reread && !s.auto_read) m |= kWhyReread;
    if (s.vbus_mv < pd::kVSafe5MinMv || s.vbus_mv > pd::kVSafe5MaxMv) m |= kWhyVbus;
    return m;
}

// How a trigger or a scan starts, `why` = line_refusal(s). Straight: the handshake at once (VBUS is up, a run owns the line, or the
// link guard refuses it itself). LeavePd / Wake: through the PD exit, from the K2's own contract or on a dark charger. NoVbus: dark,
// and not the K2's to wake.
enum class Way : std::uint8_t { Straight, LeavePd, Wake, NoVbus };
constexpr Way way(const OwnSession& s, bool allow_inline, std::uint16_t why) {
    if (!dark(s.vbus_mv)) return why == 0 && !allow_inline ? Way::LeavePd : Way::Straight;
    if (s.run || (!allow_inline && link::inline_reason(s.probe) != link::Reason::None)) return Way::Straight;
    return why == 0 ? Way::Wake : Way::NoVbus;
}

// A refusal is set after the engine's last failure (a start that goes clears it), so it is what the status says.
constexpr bool refusal_newer(State s, Fail refused) { return refused != Fail::None && (s == State::Idle || s == State::Failed); }

inline const char* why_name(unsigned bit) {
    return strpack::names<"?",
        strpack::Of<0, "no PD">, strpack::Of<1, "inline latch">, strpack::Of<2, "load">, strpack::Of<3, "foreign Request">,
        strpack::Of<4, "no Rd of ours">, strpack::Of<5, "no own contract">, strpack::Of<6, "own supply on VBUS">,
        strpack::Of<7, "Ra mode">, strpack::Of<8, "run owns line">, strpack::Of<9, "re-read">,
        strpack::Of<10, "VBUS not vSafe5V">, strpack::Of<11, "own Rd on">, strpack::Of<12, "another device">,
        strpack::Of<13, "listening">>(bit);
}

// The failing inputs of `mask` by name, comma-separated, into `out` (always terminated; cut at its end).
inline void why_text(std::uint16_t mask, std::span<char> out) {
    if (out.empty()) return;
    std::size_t n = 0;
    for (unsigned b = 0; b < kWhyCount; b++) {
        if (!(mask & (1u << b))) continue;
        const auto put = [&](char c) { if (n + 1 < out.size()) out[n++] = c; };
        if (n) { put(','); put(' '); }
        strpack::for_cstr(why_name(b), put);   // the names are packed (K2_P)
    }
    out[n] = 0;
}

// The PD-silent attach to vSafe5V (the charger test's kLegacyNoVbusMs plus a margin), the D+/D- settle after it (ct::kLegacyFirstWaitMs),
// and the bound on the whole exit (a source that keeps cycling its output never starts the handshake). A dark charger may be on the
// other CC line: the Rd moves there after fusb302::kAttachTryMs (5 s) without an Rp, so its VBUS may take longer.
inline constexpr std::uint32_t kExitUpMs = 3000, kExitWakeMs = 8000, kExitSettleMs = 1000, kExitMaxMs = pd::kDetachDarkMs + 8000;

class PdExit {
public:
    // Wait: nothing to do. Attach: VBUS is dark, the caller presents the PD-silent Rd. Start: the handshake may go. The rest end the exit:
    // NotDark = VBUS stayed up after the K2 dropped its Rd (another source or sink feeds it), NoVbus = no vSafe5V after the attach,
    // Load = a sink latched or drew current meanwhile.
    enum class Step : std::uint8_t { Wait, Attach, Start, NotDark, NoVbus, Load };

    void begin(std::uint32_t now, bool wake = false) {   // the caller just dropped its Rd; wake: it had none, the charger is dark
        phase_ = Phase::Dark;
        t0_ = t_ = now;
        dark_ = dipped_ = false;
        wake_ = wake;
    }
    void end() { phase_ = Phase::Off; }
    bool active() const { return phase_ != Phase::Off; }
    bool waking() const { return wake_; }
    bool attached() const { return phase_ == Phase::Up || phase_ == Phase::Settle; }   // the PD-silent Rd is on

    Step poll(std::uint32_t now, std::int32_t vbus_mv, bool load) {
        if (phase_ == Phase::Off) return Step::Wait;
        if (load) return finish(Step::Load);
        if (now - t0_ >= kExitMaxMs) return finish(phase_ == Phase::Dark ? Step::NotDark : Step::NoVbus);
        switch (phase_) {
        case Phase::Dark:   // pd::DarkWait's rule, except that a line that never went dark ends the exit
            if (vbus_mv >= 0 && vbus_mv < pd::kVSafe0Mv) {
                if (!dark_) { dark_ = dipped_ = true; dark_ms_ = now; }
                if (now - dark_ms_ >= pd::kDetachDarkHoldMs) { phase_ = Phase::Up; t_ = now; return Step::Attach; }
            } else {
                dark_ = false;
            }
            if (now - t_ >= (dipped_ ? pd::kDetachDarkMs : pd::kDetachQuickMs)) return finish(Step::NotDark);
            return Step::Wait;
        case Phase::Up:
            if (vbus_mv >= pd::kVSafe5MinMv) { phase_ = Phase::Settle; t_ = now; return Step::Wait; }
            if (now - t_ >= (wake_ ? kExitWakeMs : kExitUpMs)) return finish(Step::NoVbus);
            return Step::Wait;
        case Phase::Settle:
            if (vbus_mv < pd::kVSafe5MinMv) { phase_ = Phase::Up; t_ = now; return Step::Wait; }   // the source cycled its output
            if (now - t_ >= kExitSettleMs) return finish(Step::Start);
            return Step::Wait;
        case Phase::Off: break;
        }
        return Step::Wait;
    }

private:
    enum class Phase : std::uint8_t { Off, Dark, Up, Settle };
    Step finish(Step s) { phase_ = Phase::Off; return s; }

    // All zero: a constinit owner (fctrig's state) keeps it in .bss.
    Phase phase_ = Phase::Off;
    bool dark_ = false, dipped_ = false, wake_ = false;
    std::uint32_t t0_ = 0, t_ = 0, dark_ms_ = 0;
};

}  // namespace k2::fc
