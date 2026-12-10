// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FC tools' way out of the K2's own PD session (k2/fastcharge/pd_exit.hpp): which sessions it may leave, and the detach, PD-silent
// attach and settle before the handshake, with every way it ends early.
#include "k2/fastcharge/pd_exit.hpp"
#include "test_util.h"

#include <cstring>

using namespace k2;
using fc::PdExit;
using Step = PdExit::Step;

namespace {

// The desk state of hardware 2026-12-10 after `pd attach`: a USB-powered K2 (a host, so no self-supply allowance), its own Rd,
// the source's caps decoded, the K2's own sink Ready at 5 V, nothing drawing. The K2 never hears its own Request, so the probe's
// sink_request_seen stays false (test_fusb302_scan: test_pd_attach_desk_state_facts reads these off the driver). The old fixture
// set it true, and the glue's extra "not silent caps only" term then refused every real own contract.
fc::OwnSession own() {
    fc::OwnSession s;
    s.probe.vbus_known = s.probe.current_known = true;
    s.probe.vbus_mv = 5101; s.probe.current_ma = 0;
    s.probe.pd_active = s.probe.cc_active = true;
    s.probe.sink_request_seen = false;
    s.probe.self_supply_ma = 0;
    s.vbus_mv = 5101;
    s.own_rd = s.own_contract = true;
    return s;
}

std::uint16_t why(const fc::OwnSession& s) { return fc::own_pd_refusal(s); }

void test_own_session_only() {
    CHECK_EQ(int(why(own())), 0);
    CHECK_EQ(fc::own_pd_only(own()), true);
    {   // no PD at all: the guard does not refuse, nothing to leave
        auto s = own(); s.probe.pd_active = false;
        CHECK_EQ(int(why(s)), int(fc::kWhyNoPd));
    }
    {   // a load behind the K2 (current over the inline threshold): it keeps refusing
        auto s = own(); s.probe.current_ma = 400;
        CHECK_EQ(int(why(s)), int(fc::kWhyLoad));
    }
    {   // the link latched a sink: an inline K2 never drops its Rd on its own
        auto s = own(); s.probe.sticky_inline = true;
        CHECK_EQ(int(why(s) & fc::kWhyInline), int(fc::kWhyInline));
        CHECK_EQ(fc::own_pd_only(s), false);
    }
    {   // a foreign sink's Request decoded before the latch is published: somebody else's contract
        auto s = own(); s.probe.sink_request_seen = true;
        CHECK_EQ(int(why(s)), int(fc::kWhyForeign));
    }
    {   // caps with no Rd of ours: somebody else's sink is on the line
        auto s = own(); s.own_rd = false;
        CHECK_EQ(int(why(s)), int(fc::kWhyNoRd));
    }
    {   // a PD-silent attach (Rd ours, caps unanswered, sink Idle): no contract of ours to leave
        auto s = own(); s.own_contract = false;
        CHECK_EQ(int(why(s)), int(fc::kWhyNoContract));
    }
    {   // a pinned Rd / a charger-powered K2 (fed by this VBUS): the detach would cut its own supply
        auto s = own(); s.pinned = true;
        CHECK_EQ(int(why(s)), int(fc::kWhyPinned));
    }
    {   // a presented cable (the Ra mode) is the user's
        auto s = own(); s.ra = true;
        CHECK_EQ(int(why(s)), int(fc::kWhyRa));
    }
    {   // a run owns the line; a user's re-read too
        auto s = own(); s.run = true;
        CHECK_EQ(int(why(s)), int(fc::kWhyRun));
        s = own(); s.reread = true;
        CHECK_EQ(int(why(s)), int(fc::kWhyReread));
        s.auto_read = true;   // the attach's auto read (hardware 2026-12-10: it ran 2 s after `pd attach`) yields to the tool
        CHECK_EQ(int(why(s)), 0);
    }
    {   // a held raise (9 V) is the user's contract; no reading is no proof
        auto s = own(); s.vbus_mv = 9000;
        CHECK_EQ(int(why(s)), int(fc::kWhyVbus));
        s.vbus_mv = 4000;
        CHECK_EQ(int(why(s)), int(fc::kWhyVbus));
        s.vbus_mv = -1;
        CHECK_EQ(int(why(s)), int(fc::kWhyVbus));
    }
    {   // the window reads the fast VBUS: 1.3 s after the attach the 2.5 s average still holds part of the dark line
        auto s = own(); s.probe.vbus_mv = 2650;
        CHECK_EQ(int(why(s)), 0);
    }
    {   // the K2's own draw while it runs on this VBUS is allowed for (no USB host)
        auto s = own(); s.probe.current_ma = 150; s.probe.self_supply_ma = 120;
        CHECK_EQ(int(why(s)), 0);
        s.probe.self_supply_ma = 0;   // a host feeds the K2: 150 mA is a load
        CHECK_EQ(int(why(s)), int(fc::kWhyLoad));
    }
}

// The refusal line names every failing input.
void test_why_text() {
    char b[96];
    fc::why_text(0, b);
    CHECK_EQ(std::strcmp(b, ""), 0);
    fc::why_text(fc::kWhyNoContract, b);
    CHECK_EQ(std::strcmp(b, "no own contract"), 0);
    fc::why_text(fc::kWhyPinned | fc::kWhyReread | fc::kWhyVbus, b);
    CHECK_EQ(std::strcmp(b, "own supply on VBUS, re-read, VBUS not vSafe5V"), 0);
    char small[8];
    fc::why_text(fc::kWhyNoContract, small);
    CHECK_EQ(std::strcmp(small, "no own "), 0);
    for (unsigned i = 0; i < fc::kWhyCount; i++) CHECK_EQ(std::strcmp(fc::why_name(i), "?") != 0, true);
}

// Steps the exit at 5 ms ticks over a VBUS that follows `vbus(t)` (t = ms since begin); returns the first non-Wait step and its time.
template <class F> Step drive(PdExit& x, F vbus, std::uint32_t& at, std::uint32_t limit = 40000, bool load_at_attach = false) {
    const std::uint32_t t0 = 1000;
    bool attached = false;
    for (std::uint32_t t = 0; t <= limit; t += 5) {
        const Step s = x.poll(t0 + t, vbus(t, attached), load_at_attach && attached);
        if (s == Step::Attach) { attached = true; continue; }
        if (s != Step::Wait) { at = t; return s; }
    }
    at = limit;
    return Step::Wait;
}

void test_detach_attach_settle_start() {
    PdExit x;
    CHECK_EQ(x.active(), false);
    CHECK_EQ(int(x.poll(5, 5000, false)), int(Step::Wait));   // not begun: nothing
    x.begin(1000);
    CHECK_EQ(x.active(), true);
    std::uint32_t attach_at = 0;
    // VBUS falls 200 ms after the Rd goes, is back 150 ms after the attach
    auto vbus = [&](std::uint32_t t, bool att) -> std::int32_t {
        if (att) { if (!attach_at) attach_at = t; return t - attach_at >= 150 ? 5100 : 0; }
        return t < 200 ? 5100 : 0;
    };
    std::uint32_t at = 0;
    CHECK_EQ(int(drive(x, vbus, at)), int(Step::Start));
    CHECK_EQ(attach_at, 200 + k2::pd::kDetachDarkHoldMs + 5);   // dark held 300 ms, then the attach
    CHECK_EQ(at >= attach_at + 150 + fc::kExitSettleMs, true);  // vSafe5V held kExitSettleMs before the handshake
    CHECK_EQ(at <= attach_at + 150 + fc::kExitSettleMs + 10, true);
    CHECK_EQ(x.active(), false);
}

void test_early_ends() {
    std::uint32_t at = 0;
    {   // VBUS never drops after the K2's detach: another source or sink feeds it, the exit ends (quick bound)
        PdExit x; x.begin(1000);
        CHECK_EQ(int(drive(x, [](std::uint32_t, bool) { return 5100; }, at)), int(Step::NotDark));
        CHECK_EQ(at >= k2::pd::kDetachQuickMs && at < k2::pd::kDetachQuickMs + 10, true);
    }
    {   // it dips but never holds dark: the long bound, then NotDark
        PdExit x; x.begin(1000);
        CHECK_EQ(int(drive(x, [](std::uint32_t t, bool) { return (t / 100) % 2 ? 0 : 5100; }, at)), int(Step::NotDark));
        CHECK_EQ(at >= k2::pd::kDetachDarkMs && at < k2::pd::kDetachDarkMs + 10, true);
    }
    {   // no VBUS after the PD-silent attach
        PdExit x; x.begin(1000);
        CHECK_EQ(int(drive(x, [](std::uint32_t t, bool att) { return att || t > 100 ? 0 : 5100; }, at)), int(Step::NoVbus));
        CHECK_EQ(at >= 100 + k2::pd::kDetachDarkHoldMs + fc::kExitUpMs, true);
    }
    {   // a load latched after the attach
        PdExit x; x.begin(1000);
        CHECK_EQ(int(drive(x, [](std::uint32_t, bool att) { return att ? 5100 : 0; }, at, 40000, true)), int(Step::Load));
    }
    {   // a source that cycles its output during the settle never starts: the whole exit is bounded
        PdExit x; x.begin(1000);
        std::uint32_t att0 = 0;
        auto cyc = [&](std::uint32_t t, bool att) -> std::int32_t {
            if (!att) return 0;
            if (!att0) att0 = t;
            return ((t - att0) / 700) % 2 ? 0 : 5100;   // 700 ms up, 700 ms down: never kExitSettleMs at 5 V
        };
        CHECK_EQ(int(drive(x, cyc, at)), int(Step::NoVbus));
        CHECK_EQ(at >= fc::kExitMaxMs && at < fc::kExitMaxMs + 10, true);
    }
    {   // end() drops it at once
        PdExit x; x.begin(1000);
        x.end();
        CHECK_EQ(x.active(), false);
        CHECK_EQ(int(x.poll(2000, 0, false)), int(Step::Wait));
    }
}

}  // namespace

int main() {
    test_own_session_only();
    test_why_text();
    test_detach_attach_settle_start();
    test_early_ends();
    return test_report("test_fc_pd_exit");
}
