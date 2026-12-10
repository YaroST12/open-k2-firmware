// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FC tools' way out of the K2's own PD session (pure, host-tested). After `pd attach`, a PD request or a PD Spec run the K2 keeps its
// own 5 V contract, and the link guard read it as "PD or load active": `fc trigger` / `fc scan` depended on the test before them (mixed
// soak 2026-12-10). When that session is the only thing behind the guard, the trigger leaves it the charger test's way: Rd off until VBUS
// is dark, a PD-silent Rd attach, kExitSettleMs at vSafe5V, then the D+/D- handshake. A load, a latched sink, a pinned Rd, a presented
// cable, a held raise or a run that owns the line keep the refusal.
#pragma once
#include <cstdint>

#include "k2/pd/link_guard.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_link.hpp"

namespace k2::fc {

// What decides it, besides the guard's probe: own_rd = the K2 presents an Rd of its own (fusb302::own_rd: the source feeds our sink);
// pinned = a boot-pinned Rd or a charger-powered K2 (the detach would cut the K2's own supply); ra = the Ra mode is on (a presented
// cable, the user's); line_owned = a run or a re-read owns the line.
struct OwnSession {
    link::Probe probe{};
    bool own_rd = false, pinned = false, ra = false, line_owned = false;
};

// The K2's own PD session and nothing else: the guard's reason is the contract, no sink is latched or draws current, the Rd is ours and
// free to drop, and VBUS is at vSafe5V.
constexpr bool own_pd_only(const OwnSession& s) {
    const link::Probe& p = s.probe;
    return link::inline_reason(p) == link::Reason::PdContract && !p.sticky_inline && !link::far_sink_draws(p) && s.own_rd && !s.pinned &&
           !s.ra && !s.line_owned && p.vbus_known && p.vbus_mv >= pd::kVSafe5MinMv && p.vbus_mv <= pd::kVSafe5MaxMv;
}

// The PD-silent attach to vSafe5V (the charger test's kLegacyNoVbusMs plus a margin), the D+/D- settle after it (ct::kLegacyFirstWaitMs),
// and the bound on the whole exit (a source that keeps cycling its output never starts the handshake).
inline constexpr std::uint32_t kExitUpMs = 3000, kExitSettleMs = 1000, kExitMaxMs = pd::kDetachDarkMs + 8000;

class PdExit {
public:
    // Wait: nothing to do. Attach: VBUS is dark, the caller presents the PD-silent Rd. Start: the handshake may go. The rest end the exit:
    // NotDark = VBUS stayed up after the K2 dropped its Rd (another source or sink feeds it), NoVbus = no vSafe5V after the attach,
    // Load = a sink latched or drew current meanwhile.
    enum class Step : std::uint8_t { Wait, Attach, Start, NotDark, NoVbus, Load };

    void begin(std::uint32_t now) { phase_ = Phase::Dark; t0_ = t_ = now; dark_ = dipped_ = false; }   // the caller just dropped its Rd
    void end() { phase_ = Phase::Off; }
    bool active() const { return phase_ != Phase::Off; }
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
            if (now - t_ >= kExitUpMs) return finish(Step::NoVbus);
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
    bool dark_ = false, dipped_ = false;
    std::uint32_t t0_ = 0, t_ = 0, dark_ms_ = 0;
};

}  // namespace k2::fc
