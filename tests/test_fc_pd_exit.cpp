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

std::uint16_t why(const fc::OwnSession& s) { return fc::line_refusal(s); }

void test_own_session_only() {
    CHECK_EQ(int(why(own())), 0);
    CHECK_EQ((why(own()) == 0), true);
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
        CHECK_EQ((why(s) == 0), false);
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

// A cold USB-C charger: VBUS dark, no contract, nothing on the port but the charger, the K2 on its host's power.
fc::OwnSession cold() {
    fc::OwnSession s;
    s.probe.vbus_known = s.probe.current_known = true;
    s.probe.vbus_mv = 40; s.vbus_mv = 21;
    return s;
}

// A trigger or scan on a dark charger wakes it with the PD-silent Rd (seen 2026-12-24: it negotiated on 21 mV and ended "unsupported").
void test_dark_charger_way() {
    using fc::Way;
    const auto way = [](const fc::OwnSession& s, bool allow_inline = false) { return int(fc::way(s, allow_inline, fc::line_refusal(s))); };
    CHECK_EQ(way(cold()), int(Way::Wake));
    CHECK_EQ(way(cold(), true), int(Way::Wake));   // the override of the link guard asks for less, not more
    CHECK_EQ(int(fc::line_refusal(cold())), 0);
    CHECK_EQ(way(own()), int(Way::LeavePd));
    CHECK_EQ(way(own(), true), int(Way::Straight));
    // VBUS up with no contract (a USB-A port, a charger already on 5 V), or no reading: straight to the handshake
    for (const int mv : {5100, 9000, 3000, int(pd::kVSafe0Mv), -1}) {
        auto s = cold(); s.vbus_mv = mv;
        CHECK_EQ(way(s), int(Way::Straight));
    }
    {   // just below vSafe0V is dark
        auto s = cold(); s.vbus_mv = pd::kVSafe0Mv - 1;
        CHECK_EQ(way(s), int(Way::Wake));
    }
    {   // the average still holds the old 5 V: only the fast reading counts
        auto s = cold(); s.probe.vbus_mv = 5000;
        CHECK_EQ(way(s), int(Way::Wake));
    }
    // Every reason the K2 has to keep its Rd off: the trigger ends "no VBUS" and nothing goes on the line.
    const auto kept = [&](auto set, std::uint16_t bit) {
        auto s = cold(); set(s);
        CHECK_EQ(int(fc::line_refusal(s) & bit), int(bit));
        CHECK_EQ(way(s, true), int(Way::NoVbus));
        CHECK_EQ(way(s) == int(Way::Wake), false);
        s.vbus_mv = 5100;
        CHECK_EQ(way(s, true), int(Way::Straight));
    };
    kept([](fc::OwnSession& s) { s.probe.sticky_inline = true; }, fc::kWhyInline);
    kept([](fc::OwnSession& s) { s.probe.vbus_mv = 5000; s.probe.current_ma = 400; }, fc::kWhyLoad);   // the averages of a load just cut
    kept([](fc::OwnSession& s) { s.probe.sink_request_seen = true; }, fc::kWhyForeign);
    kept([](fc::OwnSession& s) { s.probe.pd_active = true; }, fc::kWhyNoContract);
    kept([](fc::OwnSession& s) { s.pinned = true; }, fc::kWhyPinned);
    kept([](fc::OwnSession& s) { s.ra = true; }, fc::kWhyRa);
    kept([](fc::OwnSession& s) { s.reread = true; }, fc::kWhyReread);
    kept([](fc::OwnSession& s) { s.own_rd = true; }, fc::kWhyOwnRd);
    kept([](fc::OwnSession& s) { s.other = true; }, fc::kWhyOther);
    kept([](fc::OwnSession& s) { s.listening = true; }, fc::kWhyListen);
    {   // a sink inline without the override: the guard's own refusal, as before
        auto s = cold(); s.probe.sticky_inline = true;
        CHECK_EQ(way(s), int(Way::Straight));
    }
    {   // a run (the charger test) owns the line and its own VBUS wait
        auto s = cold(); s.run = true; s.own_rd = true;
        CHECK_EQ(way(s), int(Way::Straight));
        CHECK_EQ(way(s, true), int(Way::Straight));
    }
    // The three inputs of the dark line do not touch the exit from a live contract.
    {
        auto s = own(); s.other = s.listening = true;
        CHECK_EQ(way(s), int(Way::LeavePd));
    }
}

// What the trigger reads after a refusal: the newer of the engine's last failure and the glue's own refusal.
void test_newest_failure() {
    using fc::Fail;
    using fc::State;
    CHECK_EQ(fc::refusal_newer(State::Idle, Fail::NoVbus), true);
    CHECK_EQ(fc::refusal_newer(State::Failed, Fail::NoVbus), true);      // an old "unsupported" never hides "no VBUS"
    CHECK_EQ(fc::refusal_newer(State::Failed, Fail::None), false);
    CHECK_EQ(fc::refusal_newer(State::Active, Fail::Busy), false);       // a refused second start leaves the running one's status
    CHECK_EQ(fc::refusal_newer(State::Negotiating, Fail::Busy), false);
    char b[16] = {};
    std::size_t n = 0;
    strpack::for_cstr(fc::name(Fail::NoVbus), [&](char c) { if (n + 1 < sizeof b) b[n++] = c; });   // the names are packed
    CHECK_EQ(std::strcmp(b, "no VBUS"), 0);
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

// The wake of a dark charger: the same steps, with the time a line trial needs before the attach counts as unanswered.
void test_wake_waits_for_the_other_line() {
    std::uint32_t at = 0;
    for (const bool wake : {false, true}) {
        PdExit x; x.begin(1000, wake);
        CHECK_EQ(x.waking(), wake);
        std::uint32_t att0 = 0;
        const auto late = [&](std::uint32_t t, bool att) -> std::int32_t {   // the first line brings nothing: VBUS 5.5 s after the attach
            if (att && !att0) att0 = t;
            return att && t - att0 >= 5500 ? 5100 : 30;
        };
        CHECK_EQ(int(drive(x, late, at)), int(wake ? Step::Start : Step::NoVbus));
    }
    PdExit x; x.begin(1000, true);
    CHECK_EQ(int(drive(x, [](std::uint32_t, bool) { return 30; }, at)), int(Step::NoVbus));   // nobody there
    CHECK_EQ(at >= fc::kExitWakeMs && at < fc::kExitWakeMs + 1000, true);
    x.begin(1000, true);
    CHECK_EQ(int(drive(x, [](std::uint32_t, bool att) { return att ? 5100 : 0; }, at, 40000, true)), int(Step::Load));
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
    test_dark_charger_way();
    test_newest_failure();
    test_wake_waits_for_the_other_line();
    test_early_ends();
    return test_report("test_fc_pd_exit");
}
