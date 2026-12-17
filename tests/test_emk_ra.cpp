// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/emk_ra.hpp"
#include <cstdio>
#include <string>
using namespace k2::emkra;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

int main() {
    // PC13 is the Ra on CC1: high whenever the mode holds it or the (experimental) VCONN rail wants it
    CHECK(!pc13_high(false, false));
    CHECK(pc13_high(true, false) && pc13_high(false, true) && pc13_high(true, true));
    CHECK(kLine == 2);   // the scan may take only CC2 while the Ra is on CC1

    // enabling: nothing inline, no contract or tool running, no pinned Rd, no VCONN role
    CHECK(check({}) == Refuse::None);
    CHECK(check({.inline_sink = true}) == Refuse::Inline);
    CHECK(check({.contract = true}) == Refuse::Contract);
    CHECK(check({.busy = true}) == Refuse::Busy);
    // A boot pin (bit0 = Rd on CC1, bit1 = Rd on CC2): the Ra sits on CC1, so only a pin that reaches CC1 collides with it.
    // PLUS pins CC2 alone, which is exactly the Rd line the mode wants: a charger-powered (PLUS) run may spoof.
    CHECK(check({.pinned_rd = 0}) == Refuse::None);
    CHECK(check({.pinned_rd = 2}) == Refuse::None);
    CHECK(check({.pinned_rd = 1}) == Refuse::PinnedRd);    // OK key: Rd on CC1
    CHECK(check({.pinned_rd = 3}) == Refuse::PinnedRd);    // both lines (no longer reached, still refused)
    CHECK(check({.inline_sink = true, .pinned_rd = 2}) == Refuse::Inline);   // the other reasons still hold with the PLUS pin
    CHECK(check({.contract = true, .pinned_rd = 2}) == Refuse::Contract);
    // A self-powered K2 (PLUS boot, Rd pinned on CC2) holds a 5 V contract of its own the moment caps arrive: that contract
    // does not block the Ra (it sits on CC1, the PD line is CC2), so the identity can be armed beside it.
    CHECK(check({.contract = true, .self_hold = true, .pinned_rd = 2}) == Refuse::None);
    CHECK(check({.contract = true, .self_hold = true, .pinned_rd = 1}) == Refuse::PinnedRd);   // a CC1 pin still collides
    CHECK(check({.inline_sink = true, .contract = true, .self_hold = true, .pinned_rd = 2}) == Refuse::Inline);
    CHECK(check({.contract = true, .self_hold = true, .busy = true, .pinned_rd = 2}) == Refuse::Busy);   // a tool running still refuses
    CHECK(check({.contract = true, .self_hold = true, .pinned_rd = 2, .vconn = true}) == Refuse::Vconn);
    CHECK(check({.contract = true, .self_hold = false}) == Refuse::Contract);   // a contract a tool owns still refuses
    CHECK(check({.pinned_rd = 2, .vconn = true}) == Refuse::Vconn);
    CHECK(check({.vconn = true}) == Refuse::Vconn);
    CHECK(check({.inline_sink = true, .contract = true}) == Refuse::Inline);   // the first reason wins
    // Armed on an attached source (no detach): the Ra is CC1, the source must be on CC2; the usual refusals come first
    CHECK(check_attached({}, 2) == Refuse::None);
    CHECK(check_attached({}, 1) == Refuse::Line);
    CHECK(check_attached({}, 0) == Refuse::Line);
    CHECK(check_attached({.contract = true, .self_hold = true}, 2) == Refuse::None);   // the driver's own 5 V answer
    CHECK(check_attached({.contract = true}, 2) == Refuse::Contract);
    CHECK(check_attached({.contract = true, .self_hold = true}, 1) == Refuse::Line);
    CHECK(check_attached({.inline_sink = true}, 1) == Refuse::Inline);
    for (const auto r : {Refuse::Inline, Refuse::Contract, Refuse::Busy, Refuse::PinnedRd, Refuse::Vconn, Refuse::Line}) {
        char b[64];
        const std::string t(k2::strpack::unpack(refuse_footer(r), b));
        CHECK(!t.empty() && t.size() <= 27);   // the footer holds 27 characters
        CHECK(t != "Ra mode refused; tool busy");
    }
    CHECK(std::string(refuse_footer(Refuse::None)).empty());
    char nb[32];
    CHECK(std::string(refuse_name(Refuse::None)) == "ok" && std::string(k2::strpack::unpack(refuse_name(Refuse::Contract), nb)) == "contract");

    // Rd while the mode is on: CC2 alone (never CC1, where the Ra sits), none with a sink inline
    CHECK(run_rd_lines(true, false, 0) == 2 && run_rd_lines(true, false, 2) == 2 && run_rd_lines(true, false, 1) == 2);
    CHECK(run_rd_lines(true, true, 0) == 0);
    // the mode off: the run start's rule (both lines while none is detected, else the Rp line)
    CHECK(run_rd_lines(false, false, 0) == 3 && run_rd_lines(false, false, 1) == 1 && run_rd_lines(false, false, 2) == 2);
    CHECK(run_rd_lines(false, true, 0) == 0);

    // detach ends the mode, except inside a charger-test run that owns it (its units detach and re-attach)
    CHECK(!survives_detach(false) && survives_detach(true));
    // VCONN switches never close while the mode is on (the chip's supply on CC1 would fight the Ra)
    CHECK(vconn_switch_allowed(false) && !vconn_switch_allowed(true));

    // ra-on-the-cable-cc: the source's Rp only under the Ra (CC1), nothing on the Rd line (CC2)
    {
        using k2::pd::CcSample;
        const CcSample cable_cc1[2] = {{3, 1, true, 1}, {3, 2, false, 0}};   // Xiaomi 120W USB-A, 2026-12-17: "sw=3:1/-"
        const CcSample direct[2] = {{3, 1, true, 1}, {3, 2, true, 3}};       // a receptacle charger: Rp on both lines
        const CcSample cable_cc2[2] = {{3, 1, false, 0}, {3, 2, true, 3}};   // the cable's wire on CC2: the Rd line has it
        const CcSample dark[2] = {{3, 1, false, 0}, {3, 2, false, 0}};       // nothing (a sleeping source, no source)
        CHECK(source_under_ra(cable_cc1));
        CHECK(!source_under_ra(direct) && !source_under_ra(cable_cc2) && !source_under_ra(dark));
        CHECK(!source_under_ra({}));
        UnderRa u;
        CHECK(!u.feed(1000, true));
        CHECK(!u.feed(1000 + kUnderRaMs - 20, true));
        CHECK(u.feed(1000 + kUnderRaMs, true));
        CHECK(!u.feed(1000 + kUnderRaMs + 20, false));                    // one scan without it starts the hold again
        CHECK(!u.feed(2000, true) && !u.feed(2000 + kUnderRaMs - 1, true) && u.feed(2000 + kUnderRaMs, true));
        u.reset();
        CHECK(!u.feed(5000 + kUnderRaMs, true));
        u.reset();
        CHECK(!u.feed(0xFFFFFF00u, true) && u.feed(0xFFFFFF00u + kUnderRaMs, true));   // across the millis() wrap
    }

    std::printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad != 0;
}
