// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Connection (pure model): the smart default tab, the port-aware empty states of every tab x topology, the
// status bar text, the action pop-up with its greyed Spoof, the wrap helper and the protocol line.
#include <array>
#include <cctype>
#include <cstring>
#include <string>
#include "test_util.h"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/ui/ui_connection.hpp"

using namespace k2;
using namespace k2::conn;
#define CHECK(c) CHECK_EQ(int(!!(c)), 1)

static Facts facts(bool inl, bool charger, bool cable, Topology t = Topology::Unknown, bool seen = false,
                   raguard::WaitKind w = raguard::WaitKind::Unknown) {
    Facts f;
    f.inline_sink = inl; f.sink_seen = seen; f.charger = charger; f.cable = cable; f.topo = t; f.wait = w;
    return f;
}

static void test_default_tab() {
    CHECK_EQ(int(default_tab(facts(true, true, true))), int(Tab::Sink));      // a device inline wins over everything
    CHECK_EQ(int(default_tab(facts(true, false, false))), int(Tab::Sink));
    CHECK_EQ(int(default_tab(facts(false, true, true, Topology::Unknown, true))), int(Tab::Sink));  // seen on CC (e.g. after a role swap)
    CHECK_EQ(int(default_tab(facts(false, true, true))), int(Tab::Source));   // a charger seen
    CHECK_EQ(int(default_tab(facts(false, true, false))), int(Tab::Source));
    CHECK_EQ(int(default_tab(facts(false, false, true))), int(Tab::Cable));   // only a cable
    CHECK_EQ(int(default_tab(facts(false, false, false))), int(Tab::Source)); // nothing: Source, empty
}

// "Reset & re-read" says what it does on its own tab: the Charger note must not appear on Cable or Sink
static void test_tab_empty() {
    CHECK_EQ(tab_empty(Tab::Source, facts(false, false, false)), true);
    CHECK_EQ(tab_empty(Tab::Source, facts(false, true, false)), false);
    CHECK_EQ(tab_empty(Tab::Cable, facts(false, true, false)), true);
    CHECK_EQ(tab_empty(Tab::Cable, facts(false, false, true)), false);
    CHECK_EQ(tab_empty(Tab::Sink, facts(false, true, true)), true);
    CHECK_EQ(tab_empty(Tab::Sink, facts(true, false, false)), false);
    CHECK_EQ(tab_empty(Tab::Sink, facts(false, true, true, Topology::Unknown, true)), false);  // a sink was seen on CC
    CHECK_EQ(tab_empty(Tab::Sink, facts(false, false, false, Topology::Unknown, true)), false);
}

static void test_topology_word() {
    CHECK_STR(topology_word(Topology::DirectReceptacle), "top port");
    CHECK_STR(topology_word(Topology::CableSingleCc), "via cable");
    CHECK_STR(topology_word(Topology::NoSource), "");
    CHECK_STR(topology_word(Topology::Unknown), "");
}

// Every tab x topology: the spec's hint table, word for word.
static void test_empty_states() {
    const auto e = [](Tab t, Topology o) { return empty_state(t, facts(false, false, false, o)); };
    // Source
    CHECK_STR(e(Tab::Source, Topology::NoSource).title, "No charger");
    CHECK_STR(e(Tab::Source, Topology::NoSource).hint, "Use either port");   // one short line: the footer already says "No charger"
    CHECK_STR(e(Tab::Source, Topology::Unknown).title, "No charger");
    CHECK_STR(e(Tab::Source, Topology::Unknown).hint, "Use either port");
    {   // the empty Source tab is one line of 26 cells (the page paints the hint at 8 px advance in 224 - 16 px)
        std::array<std::string_view, 4> ln{};
        char d[64];
        CHECK_EQ(wrap(k2::strpack::unpack(e(Tab::Source, Topology::NoSource).hint, d), 26, ln), 1);
    }
    // The topology word alone no longer says "waiting": the classifier (Facts::wait) decides, see
    // test_source_tab_reads_the_waiting_classifier - with no verdict yet (Unknown) the tab says NO CHARGER.
    CHECK_STR(e(Tab::Source, Topology::DirectReceptacle).title, "No charger");
    CHECK_STR(e(Tab::Source, Topology::CableSingleCc).title, "No charger");
    // Sink
    CHECK_STR(e(Tab::Sink, Topology::DirectReceptacle).title, "No sink");
    // The two ports share one CC network and one rail (docs/hardware/PORTS.md): no copy names a port as "the" device port.
    CHECK_STR(e(Tab::Sink, Topology::DirectReceptacle).hint, "Plug into the other port");
    CHECK_STR(e(Tab::Sink, Topology::CableSingleCc).title, "No sink");
    CHECK_STR(e(Tab::Sink, Topology::CableSingleCc).hint, "Charger only in this setup");
    CHECK_STR(e(Tab::Sink, Topology::NoSource).hint, "Plug into either port");
    CHECK_STR(e(Tab::Sink, Topology::Unknown).title, "No sink");
    CHECK_STR(e(Tab::Sink, Topology::Unknown).hint, "Plug into either port");
    // Cable
    CHECK_STR(e(Tab::Cable, Topology::DirectReceptacle).title, "No cable");
    CHECK_STR(e(Tab::Cable, Topology::DirectReceptacle).hint, "Charger plugged in direct");
    CHECK_STR(e(Tab::Cable, Topology::CableSingleCc).title, "Not read");
    // A charger waiting on the cable: the VCONN read runs with it plugged in, so the hint is the read itself (never "unplug").
    CHECK_STR(e(Tab::Cable, Topology::CableSingleCc).hint, "Actions: Read e-marker");
    CHECK_STR(e(Tab::Cable, Topology::Unknown).title, "Not read");
    CHECK_STR(e(Tab::Cable, Topology::Unknown).hint, "Actions: Read e-marker");
    CHECK_STR(e(Tab::Cable, Topology::NoSource).title, "Not read");
    // Titles fit the band (S24 from x32, 15 cells); every hint is ONE line of 26 cells, and no hint names a key.
    for (int t = 0; t < kTabs; t++) {
        for (int o = 0; o < 4; o++) {
            const Empty em = e(static_cast<Tab>(t), static_cast<Topology>(o));
            CHECK_EQ(k2::strpack::cells_rt(em.title) <= 15, 1);   // packed copy: the decoded text
            CHECK_EQ(k2::strpack::cells_rt(em.hint) <= 26, 1);
            CHECK_EQ(std::strstr(em.hint, "OK") == nullptr && std::strstr(em.hint, "START") == nullptr, 1);
        }
    }
}

// A K2 that sees a live line it did not make (VBUS, or a sink's Rd on the far side) says "in use", never "no device",
// and never names a port: a dock -> K2 -> laptop chain with no PD traffic of its own showed NO DEVICE on the Sink tab.
// An empty tab's footer never repeats its band (user, 2026-11-12: "Not read" over "No cable"): it names the other two
// tabs, never its own, and fits the 27-cell bar.
static void test_empty_footer_never_repeats_the_band() {
    for (int t = 0; t < kTabs; t++)
        for (int o = 0; o < 4; o++)
            for (int w = 0; w < 4; w++) {
                Facts f = facts(false, false, false, static_cast<Topology>(o), false, static_cast<raguard::WaitKind>(w));
                const Tab tab = static_cast<Tab>(t);
                StatusIn in;
                in.tab = tab; in.f = f;
                StrBuf<40> s;
                status_text(in, s);
                std::string low(s.view());
                for (char &c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
                const char *own = tab == Tab::Source ? "charger" : tab == Tab::Cable ? "cable" : "device";
                CHECK_EQ(low.find(own) == std::string::npos, true);
                CHECK_EQ(s.view().size() <= kStatusCells, true);
            }
}

static void test_empty_states_when_possibly_inline() {
    const auto e = [](Tab t, Topology o) { return empty_state(t, facts(true, false, false, o)); };
    for (int t = 0; t < kTabs; t++) {
        for (int o = 0; o < 4; o++) {
            const Empty em = e(static_cast<Tab>(t), static_cast<Topology>(o));
            CHECK_EQ(std::strstr(em.title, "No sink") == nullptr, 1);
            CHECK_EQ(std::strstr(em.title, "No charger") == nullptr, 1);
            CHECK_EQ(std::strstr(em.hint, "bottom") == nullptr && std::strstr(em.hint, "top port") == nullptr, 1);
            CHECK_EQ(k2::strpack::cells_rt(em.title) <= 15, 1);   // packed copy: the decoded text
            CHECK_EQ(k2::strpack::cells_rt(em.hint) <= 26, 1);
        }
    }
    CHECK_STR(e(Tab::Source, Topology::Unknown).title, "Line in use");
    CHECK_STR(e(Tab::Sink, Topology::Unknown).title, "Device in use");
    CHECK_STR(e(Tab::Sink, Topology::Unknown).hint, "Ask to identify device");
    CHECK_STR(e(Tab::Cable, Topology::Unknown).title, "Not read");
    // The other empty states do not name a port either.
    const auto n = [](Tab t, Topology o) { return empty_state(t, facts(false, false, false, o)); };
    for (int t = 0; t < kTabs; t++)
        for (int o = 0; o < 4; o++) CHECK_EQ(std::strstr(n(static_cast<Tab>(t), static_cast<Topology>(o)).hint, "bottom") == nullptr, 1);
}

// Crossed CC through the K2 (Facts::cross, pd::Link::cc_cross): the Source tab and the bar tell the user to flip a cable;
// the hint (Rp-vs-Ra on one line, nothing on the other) only asks. It wins over the waiting words, which would misread the
// phone's toggle as "dual-role port" or the loaded Rp as "charger waiting".
static void test_crossed_cc_reads_on_the_tab_and_the_bar() {
    using raguard::CrossKind;
    Facts f = facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::DualRolePort);
    f.cross = CrossKind::Crossed;
    CHECK_STR(empty_state(Tab::Source, f).title, "CC CROSSED");
    { char b[64]; CHECK_EQ(strpack::unpack(empty_state(Tab::Source, f).hint, b).find("cable") != std::string_view::npos, 1); }
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source; in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    CHECK_EQ(s.view().size() <= kStatusCells, 1);
    f.cross = CrossKind::Hint;
    f.wait = raguard::WaitKind::ChargerWaiting;
    CHECK_STR(empty_state(Tab::Source, f).title, "FLIP A CABLE?");
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    // None: the other words are untouched.
    f.cross = CrossKind::None;
    CHECK_STR(empty_state(Tab::Source, f).title, "Charger waiting");
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    // The Cable and Sink tabs keep their own words.
    f.cross = CrossKind::Crossed;
    CHECK_STR(empty_state(Tab::Sink, f).title, "No sink");
    // A charger that is attached wins over any stale verdict.
    f = facts(false, true, false);
    f.cross = CrossKind::Crossed;
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "Charger");
}

// The PD diagnosis verdict (pd::diag::screen::verdict) is the Source tab's bar line while a PD session has one. It wins over
// the survey's Refresh hint and summary; an action message and a running survey's progress still win over it, and the
// Cable and Sink tabs keep their own words.
static void test_status_diag_verdict() {
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source;
    in.f = facts(false, true, false, Topology::CableSingleCc);
    in.diag = "Link OK, power short";
    status_text(in, s); CHECK_STR(s.c_str(), "Link OK, power short");
    pd::Survey fresh;                                                       // nothing asked yet: the hint would show
    in.sv = &fresh;
    status_text(in, s); CHECK_STR(s.c_str(), "Link OK, power short");
    pd::Survey running;
    running.start(pd::SvCtx{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false,
                            .pd20 = false, .epr_capable = true}, 1000);
    in.sv = &running;
    status_text(in, s); CHECK_STR(s.c_str(), "Reading charger 0/8");
    in.sv = nullptr;
    in.op = "Live sink: OK again";
    status_text(in, s); CHECK_STR(s.c_str(), "Live sink: OK again");
    in.op = {};
    in.tab = Tab::Sink;
    status_text(in, s); CHECK_STR(s.c_str(), "Charger, no cable read");
    in.tab = Tab::Cable;
    status_text(in, s); CHECK_STR(s.c_str(), "Charger, no sink");
    in.tab = Tab::Source;
    in.diag = {};
    status_text(in, s); CHECK_STR(s.c_str(), "Charger, via cable");
}

// The idle "Source asleep" hint (pattern slow-rp-wake): an open CC line in the standby-signature window
// (>= 2.8 V, < 3.15 V, steady) with VBUS dark and Wake sleeping port off - the Source tab and the bottom bar
// say so. A 3.3 V open line is a waiting charger's Rp, not the signature; the CC2 bias net (1.69 V) is below
// the window; Wake sleeping port on means the idle Rd hold is already waking it.
static void test_source_asleep_hint_on_the_tab_and_the_bar() {
    Facts f = facts(false, false, false);   // idle, no charger, no sink
    f.open_cc_mv = 2995; f.vbus_mv = 60; f.wake_port_off = true;
    CHECK_EQ(source_asleep(f), 1);
    CHECK_STR(empty_state(Tab::Source, f).title, "Source asleep");
    CHECK_STR(empty_state(Tab::Source, f).hint, "Refresh or a test wakes it");
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source; in.f = f;
    status_text(in, s);
    CHECK_STR(s.c_str(), "No sink, no cable read");
    CHECK_EQ(s.view().size() <= kStatusCells, 1);   // the bar is 27 cells
    // A waiting charger's open Rp reads the 3.3 V rail: outside the window, the waiting words stay.
    f.open_cc_mv = 3300; f.wait = raguard::WaitKind::ChargerWaiting;
    CHECK_EQ(source_asleep(f), 0);
    CHECK_STR(empty_state(Tab::Source, f).title, "Charger waiting");
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    // The CC2 bias net (1.69 V) is below the window: plain "No charger".
    f.open_cc_mv = 1690; f.wait = raguard::WaitKind::Unknown;
    CHECK_EQ(source_asleep(f), 0);
    CHECK_STR(empty_state(Tab::Source, f).title, "No charger");
    // Wake sleeping port on: the idle hold is already on it, no hint. VBUS up: not dark, no hint. Charger seen: no hint.
    f.open_cc_mv = 2995; f.wake_port_off = false;
    CHECK_EQ(source_asleep(f), 0);
    f.wake_port_off = true; f.vbus_mv = 5000;
    CHECK_EQ(source_asleep(f), 0);
    f.vbus_mv = 60; f.charger = true;
    CHECK_EQ(source_asleep(f), 0);
    f.charger = false; f.inline_sink = true;
    CHECK_EQ(source_asleep(f), 0);
    f.inline_sink = false; f.detached = true;   // `pd detach`: it outranks every guess from the lines, and nothing wakes by itself
    CHECK_STR(empty_state(Tab::Source, f).title, "Detached by USB");
    CHECK_STR(empty_state(Tab::Source, f).hint, "Actions: Reset & re-read");
    CHECK_EQ(wake_candidate(f), 0);
    // The Cable and Sink tabs never say it.
    f = facts(false, false, false);
    f.open_cc_mv = 2995; f.vbus_mv = 60;
    CHECK_STR(empty_state(Tab::Cable, f).title, "Not read");
    CHECK_STR(empty_state(Tab::Sink, f).title, "No sink");
}

// A cable that gave no identity, read alone: a chip's pull-down means a chip that is there but silent (not "no e-marker");
// no pull-down means no chip; an unclear / unprobed read says what it said before.
static void test_silent_cable_chip_words() {
    using cablefact::Fact;
    const auto cable_f = [](Fact x, Topology t = Topology::Unknown) {
        Facts f = facts(false, false, false, t);
        f.cable_fact = x;
        return f;
    };
    const Empty silent = empty_state(Tab::Cable, cable_f(Fact::ChipSilent));
    CHECK_STR(silent.title, "Chip, no answer");
    { char b[64]; CHECK_STR(std::string(strpack::unpack(silent.hint, b)).c_str(), "Wiggle, or use a charger"); }
    // Silent alone, then a charger powers the port: the attached read (and its CC cycle) is the action, not "use a charger".
    {
        Facts on = cable_f(Fact::ChipSilent);
        on.vbus_mv = 5000;
        const Empty e = empty_state(Tab::Cable, on);
        CHECK_STR(e.title, "Chip, no answer");
        char b[64]; CHECK_STR(std::string(strpack::unpack(e.hint, b)).c_str(), "Actions: Read e-marker");
    }
    const Empty none = empty_state(Tab::Cable, cable_f(Fact::NoChip));
    CHECK_STR(none.title, "No chip");
    { char b[64]; CHECK_EQ(strpack::unpack(none.hint, b).find("e-marker") != std::string_view::npos, 1); }
    // NotRead (and Read, which the tab never shows as empty) keep the earlier words, topology included.
    CHECK_STR(empty_state(Tab::Cable, cable_f(Fact::NotRead)).title, "Not read");
    CHECK_STR(empty_state(Tab::Cable, cable_f(Fact::NotRead, Topology::CableSingleCc)).title, "Not read");
    // A device in use outranks it (the read asks first); the other tabs never say it.
    Facts in = cable_f(Fact::ChipSilent);
    in.inline_sink = true;
    CHECK_STR(empty_state(Tab::Cable, in).title, "Not read");
    // Inline the K2 never transmits on its own: only the charger's attach query reads the cable (a Hard Reset is not proven to
    // make chargers re-ask SOP').
    { char b[64]; CHECK_STR(std::string(strpack::unpack(empty_state(Tab::Cable, in).hint, b)).c_str(), "Replug charger to read"); }
    // Silent beside a charger that waits on the cable (VBUS dark): Reset & re-read wakes it with Rd, so it asks the cable at attach.
    {
        const Empty e = empty_state(Tab::Cable, cable_f(Fact::ChipSilent, Topology::CableSingleCc));
        CHECK_STR(e.title, "Chip, no answer");
        char b[64]; CHECK_STR(std::string(strpack::unpack(e.hint, b)).c_str(), "Actions: Reset & re-read");
    }
    CHECK_STR(empty_state(Tab::Source, cable_f(Fact::ChipSilent)).title, "No charger");
    CHECK_STR(empty_state(Tab::Sink, cable_f(Fact::NoChip)).title, "No sink");
    // A read the PD chip cut (its VCONN switch tripped): "Not read", and the line says why.
    const Empty ocp = empty_state(Tab::Cable, cable_f(Fact::VconnOcp));
    const Empty hot = empty_state(Tab::Cable, cable_f(Fact::ChipHot, Topology::DirectReceptacle));
    CHECK_STR(ocp.title, "Not read");
    CHECK_STR(hot.title, "Not read");
    { char b[64]; CHECK_STR(std::string(strpack::unpack(ocp.hint, b)).c_str(), "VCONN overcurrent"); }
    { char b[64]; CHECK_STR(std::string(strpack::unpack(hot.hint, b)).c_str(), "PD chip overtemp"); }
    // Both hints are one line of 26 cells (font 16) and the titles fit the band's 15 cells of font 24.
    for (const Empty *e : {&silent, &none, &ocp, &hot}) {
        CHECK(std::string_view(e->hint).size() <= 26);
        CHECK(std::string_view(e->title).size() <= 15);
    }
    // The status bar: the fact in place of "No cable", the topology word after it, always within the 27-cell bar.
    StatusIn sin;
    sin.tab = Tab::Cable;
    StrBuf<40> s;
    sin.f = cable_f(Fact::ChipSilent);
    status_text(sin, s); CHECK_STR(s.c_str(), "No charger, no sink");
    sin.f = cable_f(Fact::ChipSilent, Topology::CableSingleCc);
    status_text(sin, s); CHECK_STR(s.c_str(), "No charger, no sink");
    sin.f = cable_f(Fact::NoChip, Topology::DirectReceptacle);
    status_text(sin, s); CHECK_STR(s.c_str(), "No charger, no sink");
    sin.f = cable_f(Fact::NotRead);
    status_text(sin, s); CHECK_STR(s.c_str(), "No charger, no sink");
    sin.f = cable_f(Fact::Read); sin.f.cable = true;
    status_text(sin, s); CHECK_STR(s.c_str(), "Cable read");
}

static void test_wrap() {
    std::array<std::string_view, 3> l{};
    CHECK_EQ(wrap("short", 27, l), 1);
    CHECK_STR(std::string(l[0]).c_str(), "short");
    CHECK_EQ(wrap("aaa bbb ccc", 7, l), 2);
    CHECK_STR(std::string(l[0]).c_str(), "aaa bbb");
    CHECK_STR(std::string(l[1]).c_str(), "ccc");
    CHECK_EQ(wrap("abcdefghij", 4, l), 3);          // a word longer than the width is cut
    CHECK_STR(std::string(l[0]).c_str(), "abcd");
    CHECK_STR(std::string(l[2]).c_str(), "ij");
    CHECK_EQ(wrap("", 10, l), 0);
    std::array<std::string_view, 1> one{};
    CHECK_EQ(wrap("one two three", 3, one), 1);     // capped by the line count
}

// The Source tab reads the one waiting classifier (Facts::wait, the Rp trace): a steady Rp = a charger waiting
// for a sink, a toggling Rp (a dual-role port, a phone alone) = not a charger. Today the tab keys on the topology
// alone, so a phone alone reads "Charger waiting" (connection matrix H13).
static void test_source_tab_reads_the_waiting_classifier() {
    CHECK_STR(empty_state(Tab::Source, facts(false, false, false, Topology::Unknown, false, raguard::WaitKind::ChargerWaiting)).title,
              "Charger waiting");   // RED until the fix: the topology alone says "No charger"
    CHECK_STR(empty_state(Tab::Source, facts(false, false, false, Topology::Unknown, false, raguard::WaitKind::ChargerWaiting)).hint,
              "");   // no "Tests: Light, PD" caption (user 2026-12-19)
    const Empty ph = empty_state(Tab::Source, facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::DualRolePort));
    CHECK_STR(ph.title, "Dual-role port");   // RED until the fix: a toggling phone still says "Charger waiting"/"No charger"
    CHECK_EQ(std::strlen(ph.title) <= 18, 1);
    {   // the hint wraps into at most 4 lines of 27 cells
        std::array<std::string_view, 4> ln{};
        char d[64];
        const int n = wrap(k2::strpack::unpack(ph.hint, d), 27, ln);
        CHECK_EQ(n >= 1 && n <= 4, 1);
    }
    CHECK_STR(empty_state(Tab::Source, facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::NoSource)).title,
              "No charger");
    CHECK_STR(empty_state(Tab::Source, facts(false, false, false, Topology::Unknown, false, raguard::WaitKind::Unknown)).title,
              "No charger");
}

static void test_sink_tab_dual_role_port() {
    for (Topology o : {Topology::Unknown, Topology::DirectReceptacle, Topology::CableSingleCc, Topology::NoSource}) {
        const Empty em = empty_state(Tab::Sink, facts(false, false, false, o, false, raguard::WaitKind::DualRolePort));
        CHECK_STR(em.title, "Dual-role port");
        CHECK_STR(em.hint, "Ask to read sink caps");
        CHECK_EQ(k2::strpack::cells_rt(em.title) <= 15, 1);   // packed copy: the decoded text
        CHECK_EQ(k2::strpack::cells_rt(em.hint) <= 26, 1);
        CHECK_EQ(std::strstr(em.hint, "OK") == nullptr && std::strstr(em.hint, "START") == nullptr, 1);
    }
    // inline_sink still wins over DualRolePort.
    const Empty inl = empty_state(Tab::Sink, facts(true, false, false, Topology::Unknown, false, raguard::WaitKind::DualRolePort));
    CHECK_STR(inl.title, "Device in use");
    CHECK_STR(inl.hint, "Ask to identify device");
    // ChargerWaiting does not trigger DualRolePort on Sink tab.
    const Empty chg = empty_state(Tab::Sink, facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::ChargerWaiting));
    CHECK_STR(chg.title, "No sink");
}

// The bottom bar reads the same classifier: on a real waiting charger it must not say "No charger" while the tab
// says "Charger waiting" (and k2_remote state.waiting must agree too).
static void test_bar_reads_the_waiting_classifier() {
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source;
    in.f = facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::ChargerWaiting);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");   // an empty tab: the other two tabs
    CHECK_EQ(s.view().size() <= kStatusCells, 1);
    in.f = facts(false, false, false, Topology::DirectReceptacle, false, raguard::WaitKind::ChargerWaiting);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");   // an empty tab: the other two tabs
    in.f = facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::DualRolePort);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");   // an empty tab: the other two tabs
    CHECK_EQ(s.view().size() <= kStatusCells, 1);
    in.f = facts(false, false, false, Topology::CableSingleCc, false, raguard::WaitKind::NoSource);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    in.f = facts(false, true, false, Topology::Unknown, false, raguard::WaitKind::ChargerWaiting);
    status_text(in, s); CHECK_STR(s.c_str(), "Charger");   // a charger already attached wins
}

// One classifier, one result: the Source tab, the bottom bar and the remote state field (kLinkWaiting, fed from
// link.charger_waiting()) all read pd::Link::wait_kind(). A steady Rp trace (a charger waiting behind a cable) and
// a toggling one (a phone alone) through the real Link input.
static void test_the_three_readers_agree() {
    auto feed = [](pd::Link& l, std::uint32_t t, std::int32_t cc1, std::int32_t cc2) {
        pd::LinkInput in;
        in.now_ms = t; in.vbus_known = true; in.vbus_mv = 0; in.cc = 0; in.caps_rx = 0;
        in.cc1_mv = cc1; in.cc2_mv = cc2; in.passive = true;
        l.update(in);
    };
    pd::Link charger;
    for (std::uint32_t t = 0; t <= 1000; t += 20) feed(charger, t, 0, 2990);   // Rp on CC2 only, steady (a sleeping port behind a cable)
    CHECK_EQ(int(charger.wait_kind()), int(raguard::WaitKind::ChargerWaiting));
    CHECK_EQ(charger.charger_waiting(), true);   // what remote.cpp puts in kLinkWaiting -> state.waiting
    Facts f = facts(false, false, false, Topology::CableSingleCc, false, charger.wait_kind());
    CHECK_STR(empty_state(Tab::Source, f).title, "Charger waiting");
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source; in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");

    pd::Link phone;
    for (std::uint32_t t = 0; t <= 1000; t += 20) feed(phone, t, 0, (t / 100) % 2 == 0 ? 3300 : 0);   // Rp toggling every 100 ms
    CHECK_EQ(int(phone.wait_kind()), int(raguard::WaitKind::DualRolePort));
    CHECK_EQ(phone.charger_waiting(), false);   // state.waiting stays False: not a charger
    f = facts(false, false, false, Topology::CableSingleCc, false, phone.wait_kind());
    CHECK_STR(empty_state(Tab::Source, f).title, "Dual-role port");
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");

    pd::Link none;
    for (std::uint32_t t = 0; t <= 1000; t += 20) feed(none, t, 0, 1707);   // idle CC2 only
    CHECK_EQ(int(none.wait_kind()), int(raguard::WaitKind::NoSource));
    CHECK_EQ(none.charger_waiting(), false);
    f = facts(false, false, false, Topology::NoSource, false, none.wait_kind());
    CHECK_STR(empty_state(Tab::Source, f).title, "No charger");
    in.f = f;
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");

    // Not passive (the K2 holds the lines itself, e.g. a pinned boot): the classifier is void, the trace dropped.
    pd::Link active;
    for (std::uint32_t t = 0; t <= 1000; t += 20) {
        pd::LinkInput in2;
        in2.now_ms = t; in2.vbus_known = true; in2.vbus_mv = 0; in2.cc = 0; in2.caps_rx = 0;
        in2.cc1_mv = 0; in2.cc2_mv = 3300; in2.passive = false;
        active.update(in2);
    }
    CHECK_EQ(int(active.wait_kind()), int(raguard::WaitKind::Unknown));
    CHECK_EQ(active.charger_waiting(), false);
    // VBUS up (a source already feeding something): also void.
    pd::Link live;
    for (std::uint32_t t = 0; t <= 1000; t += 20) {
        pd::LinkInput in2;
        in2.now_ms = t; in2.vbus_known = true; in2.vbus_mv = 5000; in2.cc = 1; in2.caps_rx = 1;
        in2.cc1_mv = 3300; in2.cc2_mv = 3300; in2.passive = true;
        live.update(in2);
    }
    CHECK_EQ(int(live.wait_kind()), int(raguard::WaitKind::Unknown));
}

static void test_status_text() {
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source; in.f = facts(false, false, false);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    in.f = facts(false, false, false, Topology::DirectReceptacle);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");   // an empty tab: the other two tabs
    in.f = facts(false, false, false, Topology::CableSingleCc);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");
    in.f = facts(false, true, false);
    status_text(in, s); CHECK_STR(s.c_str(), "Charger");
    in.tab = Tab::Cable;
    status_text(in, s); CHECK_STR(s.c_str(), "Charger, no sink");
    in.f = facts(false, true, true);
    status_text(in, s); CHECK_STR(s.c_str(), "Cable read");
    in.tab = Tab::Sink; in.f = facts(true, true, true);
    status_text(in, s); CHECK_STR(s.c_str(), "Device inline");
    in.f = facts(false, true, true, Topology::Unknown, true);   // seen on CC but not inline any more
    status_text(in, s); CHECK_STR(s.c_str(), "Sink seen on CC");
    in.f = facts(false, false, false);
    status_text(in, s); CHECK_STR(s.c_str(), "No charger, no cable read");
    // An action message wins; the spoof note shows only with a charger already attached.
    in.op = "Reading cable...";
    status_text(in, s); CHECK_STR(s.c_str(), "Reading cable...");
    in.op = ""; in.spoof_armed = true; in.tab = Tab::Cable; in.f = facts(false, true, true);
    status_text(in, s); CHECK_STR(s.c_str(), "Armed. Replug to apply");
    in.f = facts(false, false, true);
    status_text(in, s); CHECK_STR(s.c_str(), "Cable read");               // nothing attached: the identity applies at the next attach
    // Fits the footer (the longest state + topology word).
    in.spoof_armed = false; in.tab = Tab::Source; in.f = facts(false, false, false, Topology::CableSingleCc);
    status_text(in, s); CHECK_EQ(s.view().size() <= 24, 1);
}

// A survey driven to its end with every action answered as `o` (the actions the plan hands out are answered at once).
static void finish_survey(pd::Survey &s, const pd::SvCtx &c, pd::SvOutcome o) {
    std::uint32_t now = 1000;
    s.start(c, now);
    for (int guard = 0; guard < 400 && s.running(); guard++) {
        const pd::SvAct a = s.poll(now, true, true);
        now += 10;
        if (a == pd::SvAct::None) continue;
        switch (a) {
        case pd::SvAct::Caps: s.set(pd::SvField::Caps, o); break;
        case pd::SvAct::Wire:
            for (pd::SvField f : {pd::SvField::Identity, pd::SvField::Svids, pd::SvField::Modes, pd::SvField::CapsExt, pd::SvField::MfrInfo}) s.set(f, o);
            break;
        case pd::SvAct::Epr: s.set(pd::SvField::EprList, o); break;
        case pd::SvAct::Cable: s.set(pd::SvField::Cable, o); break;
        default: break;
        }
        s.finish(now);
    }
}

static const pd::SvCtx kLive{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = false, .epr_capable = true};

// The hint, the progress and the summary of a Refresh in the status bar; the strings fit the 27-cell footer.
static void test_status_survey() {
    StrBuf<40> s;
    StatusIn in;
    in.tab = Tab::Source; in.f = facts(false, true, true);
    pd::Survey sv;
    in.sv = &sv;
    status_text(in, s); CHECK_STR(s.c_str(), "Not asked. Reset & re-read");   // nothing asked yet (no auto read ran): the hint, per tab
    in.tab = Tab::Cable;
    status_text(in, s); CHECK_STR(s.c_str(), "Cable not fully read yet");
    in.tab = Tab::Sink; in.f = facts(true, true, true);
    status_text(in, s); CHECK_STR(s.c_str(), "Device inline");              // the sink side is passive: nothing for Refresh to read
    in.tab = Tab::Source; in.f = facts(false, false, false);
    status_text(in, s); CHECK_STR(s.c_str(), "No sink, no cable read");                 // an empty tab has no fields to ask
    in.f = facts(false, true, true);

    sv.start(kLive, 1000);                                                  // running: progress, resolved / planned
    CHECK_EQ(int(sv.planned()), 8);
    status_text(in, s); CHECK_STR(s.c_str(), "Reading charger 0/8");
    sv.poll(1000, true, true);
    sv.set(pd::SvField::Caps, pd::SvOutcome::Answered);
    sv.finish(1010);
    status_text(in, s); CHECK_STR(s.c_str(), "Reading charger 1/8");
    in.op = "Rescanning...";
    status_text(in, s); CHECK_STR(s.c_str(), "Rescanning...");              // an action message still wins
    in.op = "";

    pd::Survey ok;
    in.sv = &ok;
    finish_survey(ok, kLive, pd::SvOutcome::Answered);
    status_text(in, s); CHECK_STR(s.c_str(), "Read: 8 got");
    pd::Survey mix;
    in.sv = &mix;
    finish_survey(mix, kLive, pd::SvOutcome::Refused);
    status_text(in, s); CHECK_STR(s.c_str(), "Read: 0 got, 8 unsupported");
    pd::Survey quiet;
    in.sv = &quiet;
    finish_survey(quiet, kLive, pd::SvOutcome::Silent);
    status_text(in, s); CHECK_STR(s.c_str(), "Read: 0 got, 8 no answer");
    CHECK_EQ(s.view().size() <= 27, 1);

    pd::Survey blocked;                                                     // a blocked sink: reasons in the rows, no hint, no summary
    in.sv = &blocked;
    pd::SvCtx c = kLive; c.inline_sink = true;
    blocked.start(c, 1000);
    status_text(in, s); CHECK_STR(s.c_str(), "Charger");
    in.sv = nullptr;
    status_text(in, s); CHECK_STR(s.c_str(), "Charger");
}

// A row says why it is empty: one word per status, each fits the 19-cell value column.
static void test_survey_words() {
    using pd::SvState; using pd::SvWhy;
    CHECK_STR(sv_word({SvState::NotAsked, SvWhy::None}), "not asked");
    CHECK_STR(sv_word({SvState::Pending, SvWhy::None}), "asking...");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::NoSvids}), "no SVIDs");
    CHECK_STR(sv_word({SvState::Got, SvWhy::None}), "");
    CHECK_STR(sv_word({SvState::NotSupported, SvWhy::None}), "not supported");
    CHECK_STR(sv_word({SvState::NoAnswer, SvWhy::None}), "no answer");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::Inline}), "inline: blocked");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::ChargerTest}), "protocol scan");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::XiaomiChain}), "Xiaomi chain");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::Pd20}), "not in PD 2.0");
    CHECK_STR(sv_word({SvState::Blocked, SvWhy::NoEpr}), "no EPR bit");
    for (unsigned st = 0; st <= unsigned(SvState::Blocked); st++)
        for (unsigned w = 0; w <= unsigned(SvWhy::NoSvids); w++)
            CHECK_EQ(std::strlen(sv_word({SvState(st), SvWhy(w)})) <= 19, 1);
    // Which fields a tab shows: Source everything the wire answers, Cable its own, Sink none.
    CHECK_EQ(tab_shows(Tab::Source, pd::SvField::MfrInfo), true);
    CHECK_EQ(tab_shows(Tab::Source, pd::SvField::Cable), false);
    CHECK_EQ(tab_shows(Tab::Cable, pd::SvField::Cable), true);
    CHECK_EQ(tab_shows(Tab::Cable, pd::SvField::Identity), false);
    CHECK_EQ(tab_shows(Tab::Sink, pd::SvField::Identity), false);
}

static void test_actions() {
    std::array<Item, kMaxItems> it{};
    ActFacts a;
    a.attached = true; a.caps_valid = true; a.cable_valid = true;
    int n = actions(Tab::Source, a, it);
    CHECK_EQ(n, 3);                                                         // Refresh, Details, Share (QR)
    CHECK_STR(it[0].label, "Refresh");
    CHECK_EQ(int(it[1].act), int(Act::Details));
    CHECK_STR(it[1].label, "Details");
    CHECK_EQ(it[1].enabled, true);
    CHECK_STR(it[2].label, "Share (QR)");
    CHECK_EQ(it[2].enabled, true);
    a.more = true;                                                          // on the second page the same item goes back
    actions(Tab::Source, a, it);
    CHECK_STR(it[1].label, "Main page");
    a.more = false;
    a.attached = false;
    actions(Tab::Source, a, it);
    CHECK_EQ(it[1].enabled, false);                                         // no source: no details
    CHECK_STR(it[1].why, "No charger");
    CHECK_EQ(it[0].enabled, true);
    a.attached = true;
    a.caps_valid = false;
    actions(Tab::Source, a, it);
    CHECK_EQ(it[2].enabled, false);                                         // nothing to share yet

    a.caps_valid = true;
    n = actions(Tab::Cable, a, it);
    CHECK_EQ(n, 6);                                                         // the existing items keep their place, Refresh is last
    CHECK_STR(it[0].label, "Read cable");
    CHECK_STR(it[1].label, "Save cable");
    CHECK_EQ(it[1].enabled, true);
    CHECK_STR(it[2].label, "Spoof as...");
    CHECK_EQ(it[2].enabled, true);
    CHECK_STR(it[3].label, "Library");
    CHECK_STR(it[4].label, "Share (QR)");
    CHECK_EQ(it[4].enabled, true);
    CHECK_EQ(int(it[5].act), int(Act::Refresh));
    CHECK_EQ(it[5].enabled, true);
    a.inline_sink = true;                                                    // a live sink: Spoof is greyed with the reason
    actions(Tab::Cable, a, it);
    CHECK_EQ(it[2].enabled, false);
    CHECK_STR(it[2].why, "Live sink. Unplug load");
    CHECK_EQ(it[0].enabled, true);                                           // Read cable stays (inline the driver refuses it, no confirm)
    CHECK_EQ(it[5].enabled, true);                                           // Refresh stays: the survey blocks its own fields
    a.cable_valid = false;
    actions(Tab::Cable, a, it);
    CHECK_EQ(it[1].enabled, false);                                          // nothing to save / share without a read
    CHECK_EQ(it[4].enabled, false);

    n = actions(Tab::Sink, a, it);
    CHECK_EQ(n, 2);
    CHECK_STR(it[0].label, "Identify");
    CHECK_EQ(it[0].enabled, true);
    CHECK_EQ(int(it[1].act), int(Act::Refresh));
    a.attached = false;
    actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_STR(it[0].why, "No sink seen");
    CHECK_EQ(it[1].enabled, true);
    for (int t = 0; t < kTabs; t++) {                                         // every label fits the pop-up row (title at x 10, <= 24 chars)
        ActFacts all;
        all.attached = all.caps_valid = all.cable_valid = true;
        const int c = actions(static_cast<Tab>(t), all, it);
        for (int i = 0; i < c; i++) {
            CHECK_EQ(k2::strpack::cells_rt(it[std::size_t(i)].label) <= 24, 1);
            CHECK_EQ(k2::strpack::cells_rt(it[std::size_t(i)].why) <= 24, 1);
        }
    }
}

// ROADMAP 2026-11-10, Row C: the no-PD gate. The copy fits the kit (the message block wraps at 26 cells
// into at most 6 lines; the title fits the 28-cell small line; the refusal fits the 24-cell pop-up "why"),
// and Identify is refused with the same words when the settled verdict is no-PD - except the alone path
// (a dual-role phone alone is PD-capable).
static void test_no_pd_gate() {
    // Copy fits: the band word and the one line are width-checked in text/connection.hpp; the refusal fits the pop-up "why".
    CHECK_EQ(std::strlen(kWhyNoPd) <= 24, 1);
    CHECK_STR(no_pd_line(Tab::Sink, pd::PdNoneWhy::SinkSilentSourceOffered), text::conn::kNoPdUnansweredL);
    CHECK_STR(no_pd_line(Tab::Sink, pd::PdNoneWhy::SourceNeverOffered), text::conn::kNoPdNeverL);
    CHECK_STR(no_pd_line(Tab::Source, pd::PdNoneWhy::SourceNeverOffered), text::conn::kNoPdNeverL);
    // The gate: Identify refused with the tab's own words when the verdict is no-PD and a device is on the line.
    std::array<Item, kMaxItems> it{};
    ActFacts a;
    a.attached = true;
    a.pd_none = true;
    actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_STR(it[0].why, kWhyNoPd);
    CHECK_STR(it[0].why, "No PD from this device");
    // The alone path stays offered (a dual-role phone alone is PD-capable).
    a.alone = true;
    actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, true);
    // No device at all: the old word.
    a.alone = false; a.attached = false;
    actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_STR(it[0].why, "No sink seen");
    // Verdict present: unchanged behaviour.
    a.attached = true; a.pd_none = false;
    actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, true);
    // The other tabs do not read the flag.
    a.pd_none = true;
    const int ns = actions(Tab::Source, a, it);
    CHECK_EQ(ns, 3);
    CHECK_EQ(it[1].enabled, true);
    const int nc = actions(Tab::Cable, a, it);
    CHECK_EQ(nc, 6);
    CHECK_EQ(it[0].enabled, true);
}

static void test_protocol() {
    CHECK_STR(protocol_name(0x2717), "Xiaomi PD");
    CHECK_STR(protocol_name(0x22D9), "OPPO PD");
    CHECK_STR(protocol_name(0x22B8), "Motorola PD");
    CHECK_STR(protocol_name(0x29CF), "Richtek DC");
    CHECK_STR(protocol_name(0x413C), "Dell PD");
    CHECK_STR(protocol_name(0x17EF), "Lenovo PD");
    CHECK_STR(protocol_name(0x0B05), "ASUS PD");
    CHECK_STR(protocol_name(0x05AC), "Apple PD");
    CHECK_EQ(protocol_name(0xFF01) == nullptr, true);                        // DisplayPort is not a protocol line
    CHECK_EQ(protocol_name(0x8087) == nullptr, true);                        // neither is Thunderbolt
    CHECK_EQ(protocol_name(0x1234) == nullptr, true);
    StrBuf<40> s;
    const std::uint16_t none[] = {0xFF00, 0xFF01, 0x8087};
    CHECK_EQ(protocol_text(none, s), false);
    CHECK_STR(s.c_str(), "");
    const std::uint16_t some[] = {0xFF01, 0x2717, 0x22D9, 0x2717};
    CHECK_EQ(protocol_text(some, s), true);
    CHECK_STR(s.c_str(), "Xiaomi PD, OPPO PD");                               // names only, once each, no hex
    CHECK_EQ(std::string(s.c_str()).find("0x") == std::string::npos, true);
    k2::pd::VdmInfo v;
    StrBuf<20> r;
    conn::rating_text(v, r);
    CHECK_STR(r.c_str(), "");
    v.rating = 0x30360041; v.rating_svid = 0x22B8;
    conn::rating_text(v, r);
    CHECK_STR(r.c_str(), "06?A");
    r.clear();
    v.rating = (1100u << 16) | 130u; v.rating_svid = 0x22D9;
    conn::rating_text(v, r);
    CHECK_STR(r.c_str(), "11 V 6.50 A");
}

// The Sink tab's ID row: a sniffed identity is marked "sniff VID:PID" (an inline K2 never asks),
// an asked one shows the vendor name when it fits the value column whole.
static void test_id_value() {
    StrBuf<28> s;
    conn::id_value(s, 19, false, 0x05C6, 0x209E, "OnePlus");
    CHECK_STR(s.c_str(), "sniff 05C6:209E");                                  // the vendor is dropped for the mark
    conn::id_value(s, 19, true, 0x05AC, 0x1A2B, "Apple");
    CHECK_STR(s.c_str(), "05AC:1A2B Apple");
    conn::id_value(s, 19, true, 0x05AC, 0x1A2B, nullptr);
    CHECK_STR(s.c_str(), "05AC:1A2B");
    conn::id_value(s, 19, true, 0x2B01, 0x0000, "Unknown");                    // the fallback name is no name: the ids alone
    CHECK_STR(s.c_str(), "2B01:0000");
    conn::id_value(s, 19, true, 0x18D1, 0x4EE1, "VeryLongVendorName");        // kept whole or left out
    CHECK_STR(s.c_str(), "18D1:4EE1");
    conn::id_value(s, 19, false, 0x05C6, 0x209E, nullptr);
    CHECK_STR(s.c_str(), "sniff 05C6:209E");
    conn::id_value(s, 14, false, 0x05C6, 0x209E, nullptr);                     // a narrow column: no room for the mark
    CHECK_STR(s.c_str(), "05C6:209E");
    conn::id_value(s, 19, true, 0x0000, 0x0000, "Unknown");                    // a placeholder VID is no identity
    CHECK_STR(s.c_str(), "none");
    conn::id_value(s, 19, false, 0xFFFF, 0x1234, nullptr);
    CHECK_STR(s.c_str(), "none");
}

static void test_place_actions() {
    std::array<Item, kMaxItems> it{};
    ActFacts a;
    a.attached = true; a.caps_valid = true; a.cable_valid = true;

    CHECK_EQ(int(act_slot(Act::ResetLink, false, false)), int(sl::Reset));
    CHECK_EQ(int(act_slot(Act::ResetLink, false, true)), int(sl::ResetShare));

    // Source (Charger): 0 = Reset & re-read, 1 = Spec & offers, 2.. = Charger bench actions, last = Log.
    int n = place_actions(Tab::Source, a, it);
    CHECK_EQ(n, 3 + bench::actions(bench::Place::Charger).n);
    CHECK_EQ(int(act_slot(Act::ProbeLog, false, false)), int(sl::View));
    CHECK_EQ(int(it[0].act), int(Act::ResetLink));
    CHECK_STR(it[0].label, "Reset & re-read");
    CHECK_STR(it[0].tag, "Link");
    CHECK_EQ(it[0].caution, false);
    CHECK_EQ(int(it[1].act), int(Act::Details));
    CHECK_STR(it[1].label, "Spec & offers");
    CHECK_EQ(int(it[2].act), int(Act::Bench));
    CHECK_EQ(int(it[n - 1].act), int(Act::ProbeLog));
    CHECK_STR(it[n - 1].label, "Log");
    for (int i = 0; i < n; i++) CHECK(it[std::size_t(i)].act != Act::Refresh);
    a.reset_inline = true;
    place_actions(Tab::Source, a, it);
    CHECK_EQ(it[0].caution, true);
    a.reset_inline = false;

    // Cable: 0 = Reset & re-read, 1 = Read e-marker (a good read opens the chip details), bench actions, then Save cable, Saved cables, Spoof as...
    a.inline_sink = false;
    n = place_actions(Tab::Cable, a, it);
    const int cb_n = bench::actions(bench::Place::Cable).n;
    CHECK_EQ(n, 2 + cb_n + 3);
    CHECK_EQ(int(it[0].act), int(Act::ResetLink));
    CHECK_EQ(int(it[1].act), int(Act::ReadCable));
    CHECK_STR(it[1].label, "Read e-marker");
    { char b[64]; const std::string exp = std::string("Actions: ") + std::string(strpack::unpack(it[1].label, b)); CHECK_STR(tx::kCableNoneL, exp.c_str()); }
    CHECK_STR(tx::kOffersNone, "No offers read");
    for (int i = 0; i < n; i++) CHECK(it[std::size_t(i)].act != Act::Details);   // Read e-marker is the way to the chip sheet
    for (int i = 0; i < cb_n; i++) CHECK_EQ(int(it[std::size_t(2 + i)].act), int(Act::Bench));
    const int save_i = 2 + cb_n;
    CHECK_EQ(int(it[std::size_t(save_i)].act), int(Act::SaveCable));
    CHECK_STR(it[std::size_t(save_i)].label, "Save cable");
    CHECK_EQ(int(it[std::size_t(save_i + 1)].act), int(Act::SavedCables));
    CHECK_STR(it[std::size_t(save_i + 1)].label, "Library");
    CHECK_EQ(int(it[std::size_t(save_i + 2)].act), int(Act::SpoofAs));
    CHECK_STR(it[std::size_t(save_i + 2)].label, "Spoof as...");
    CHECK_EQ(it[std::size_t(save_i + 2)].enabled, true);
    CHECK_STR(it[std::size_t(save_i + 2)].tag, "");
    a.inline_sink = true;
    place_actions(Tab::Cable, a, it);
    CHECK_EQ(it[0].caution, true);                                            // Reset & re-read inline carries caution
    CHECK_EQ(it[std::size_t(save_i + 2)].enabled, false);
    CHECK_STR(it[std::size_t(save_i + 2)].why, kWhyLiveSink);
    CHECK_STR(it[std::size_t(save_i + 2)].tag, "load");
    a.inline_sink = false;

    // Sink (Device): standalone omits ResetLink -> 0 = Ask device (Act::Identify), 1 = Sink details, 2.. = Twin / Device bench actions.
    n = place_actions(Tab::Sink, a, it);
    CHECK(n >= 2);
    CHECK_EQ(int(it[0].act), int(Act::Identify));
    CHECK_STR(it[0].label, "Ask device");
    CHECK_EQ(it[0].enabled, true);
    CHECK_EQ(int(it[1].act), int(Act::Details));
    CHECK_STR(it[1].label, "Sink details");
    a.pd_none = true;
    place_actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_STR(it[0].why, kWhyNoPd);
    a.alone = true;
    place_actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, true);
    a.alone = false; a.attached = false; a.drp_source = true;
    place_actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);   // pd_none still blocks when not alone
    a.pd_none = false;
    place_actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, true);    // drp_source keeps Ask device enabled
    a.drp_source = false;
    place_actions(Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_STR(it[0].why, "No device seen");

    // Inline Sink keeps ResetLink at row 0, Sink details at row 1, Ask device at row 2.
    a.inline_sink = true; a.attached = true;
    n = place_actions(Tab::Sink, a, it);
    CHECK(n >= 3);
    CHECK_EQ(int(it[0].act), int(Act::ResetLink));
    CHECK_EQ(int(it[1].act), int(Act::Details));
    CHECK_EQ(int(it[2].act), int(Act::Identify));
    CHECK_EQ(it[2].enabled, true);
    a.inline_sink = false;

    // A blocked row carries a lower-case tail word (the blocked-row rule), an enabled one none
    a = ActFacts{};
    a.attached = true; a.caps_valid = true; a.cable_valid = false;
    place_actions(Tab::Cable, a, it);
    CHECK_STR(it[std::size_t(save_i)].tag, "no cable");
    a.cable_valid = true;
    place_actions(Tab::Cable, a, it);
    CHECK_STR(it[std::size_t(save_i)].tag, "");
    for (bool seen : {false, true}) {
        ActFacts s;
        s.attached = seen; s.pd_none = seen;
        place_actions(Tab::Sink, s, it);
        const char *want = seen ? "no PD" : "no sink";
        CHECK_EQ(it[0].enabled, false);
        CHECK_STR(it[0].tag, want);                                           // Ask device
#if K2_TWIN
        for (int i = 0; i < kMaxItems; i++)
            if (it[std::size_t(i)].act == Act::TwinSave) { CHECK_EQ(it[std::size_t(i)].enabled, false); CHECK_STR(it[std::size_t(i)].tag, "no sink"); }   // a charger alone is no device to save
#endif
    }
}

static void test_debounced_port_sense() {
    DebouncedSense ds;
    // First sample commits immediately.
    CHECK_EQ(int(ds.commit(PortSense::NoCharger, 1000)), int(PortSense::NoCharger));
    // Rapid flaps < 600 ms across idle states never change the committed state.
    CHECK_EQ(int(ds.commit(PortSense::ChargerWaiting, 1100)), int(PortSense::NoCharger));
    CHECK_EQ(int(ds.commit(PortSense::DualRolePort, 1300)), int(PortSense::NoCharger));
    CHECK_EQ(int(ds.commit(PortSense::SourceAsleep, 1500)), int(PortSense::NoCharger));
    CHECK_EQ(int(ds.commit(PortSense::LineInUse, 1700)), int(PortSense::NoCharger));
    CHECK_EQ(int(ds.commit(PortSense::ChargerWaiting, 1900)), int(PortSense::NoCharger));
    CHECK_EQ(int(ds.commit(PortSense::ChargerWaiting, 2499)), int(PortSense::NoCharger));   // 599 ms: still held
    CHECK_EQ(int(ds.commit(PortSense::ChargerWaiting, 2500)), int(PortSense::ChargerWaiting));   // 600 ms: commits
    // Real attach commits immediately without waiting 600 ms.
    CHECK_EQ(int(ds.commit(PortSense::Attached, 2510)), int(PortSense::Attached));
    // Projection onto Facts restores the debounced idle state.
    Facts f = facts(true, false, false, Topology::Unknown, false, raguard::WaitKind::DualRolePort);
    CHECK_EQ(int(classify_port_sense(f)), int(PortSense::LineInUse));
    apply_port_sense(f, PortSense::ChargerWaiting);
    CHECK_EQ(int(classify_port_sense(f)), int(PortSense::ChargerWaiting));
    CHECK_EQ(f.inline_sink, false);
    apply_port_sense(f, PortSense::SourceAsleep);
    CHECK_EQ(int(classify_port_sense(f)), int(PortSense::SourceAsleep));
    CHECK_EQ(source_asleep(f), true);
}

// The Charger overview wakes a dark port by itself once per page open, and once more per port change: an attach edge (the
// port looked empty, then a device's evidence: a waiting Rp, a dual-role toggle, the standby signature or a lit rail) seen
// outside the K2's own wake. The wake's own Rd, attach and release (and AutoWake::kSettleMs after them) move no edge.
static constexpr PortSense kEmpty = PortSense::NoCharger, kDrp = PortSense::DualRolePort;

// Ticks `sense` + `step` from t0 to t1 (100 ms) with a fixed port; returns the wakes asked.
static int run(AutoWake &w, std::uint32_t t0, std::uint32_t t1, PortSense ps, bool lit = false, bool own = false) {
    int n = 0;
    for (std::uint32_t t = t0; t < t1; t += 100) {
        w.sense(ps, lit, own, t);
        n += w.step(ps != PortSense::Attached, true, false, t);
    }
    return n;
}

static void test_auto_wake_once_per_page_open() {
    AutoWake w;
    CHECK_EQ(run(w, 1000, 1100, kDrp), 1);
    CHECK_EQ(run(w, 1100, 120000, kDrp), 0);                           // no loop on a silent port
    w.reset();                                                          // the page is opened again
    CHECK_EQ(run(w, 130000, 131000, kDrp), 1);
}

static void test_auto_wake_needs_asleep_page_and_no_block() {
    AutoWake w;
    CHECK_EQ(w.step(false, true, false, 1000), false);   // not asleep
    CHECK_EQ(w.step(true, false, false, 1100), false);   // another view or tab
    CHECK_EQ(w.step(true, true, true, 1200), false);     // a tool, a test or an inline link owns the port
    CHECK_EQ(w.step(true, true, false, 1300), true);     // the block cleared: not tried yet, so it goes
    CHECK_EQ(w.step(true, true, false, 1400), false);
}

// A real replug inside the old 15 s gap: the bank is pulled (the port reads empty) and plugged back (it toggles again).
static void test_auto_wake_replug_rearms() {
    AutoWake w;
    CHECK_EQ(run(w, 1000, 5000, kDrp), 1);
    CHECK_EQ(run(w, 5000, 6500, kEmpty), 0);                           // detach
    CHECK_EQ(run(w, 6500, 9000, kDrp), 1);                             // attach: one more try, at once
    CHECK_EQ(run(w, 9000, 60000, kDrp), 0);
    AutoWake e;                                                         // an empty port was tried, then a bank is plugged in
    CHECK_EQ(run(e, 1000, 5000, kEmpty), 1);
    CHECK_EQ(run(e, 5000, 8000, PortSense::ChargerWaiting), 1);
    AutoWake c;                                                         // an awake charger is pulled, a dark bank goes in
    CHECK_EQ(run(c, 1000, 3000, PortSense::Attached, true), 0);
    CHECK_EQ(run(c, 3000, 4000, kEmpty), 1);                           // the empty port itself is tried on open
    CHECK_EQ(run(c, 8000, 9000, kEmpty), 0);
    CHECK_EQ(run(c, 9000, 12000, kDrp), 1);
}

// The wake worked: our Rd lit the rail, the re-read's linger ended with our release, the bank dozed and toggles again.
// Its passage through "empty" inside the settle window is the K2's own doing: no second try.
static void test_auto_wake_same_episode_does_not_retry() {
    AutoWake w;
    CHECK_EQ(run(w, 1000, 1100, kDrp), 1);
    CHECK_EQ(run(w, 1100, 2000, kDrp, false, true), 0);                // our Rd is on
    CHECK_EQ(run(w, 2000, 32000, PortSense::Attached, true, true), 0); // the rail is up, the read and its linger run
    CHECK_EQ(run(w, 32000, 33500, kEmpty), 0);                         // released: the bank drops its rail and Rp ...
    CHECK_EQ(run(w, 33500, 200000, kDrp), 0);                          // ... and toggles again
    AutoWake f;                                                         // a failed try with no own flag: the try opens the window
    CHECK_EQ(run(f, 1000, 1100, kDrp), 1);
    CHECK_EQ(run(f, 1100, 2000, kEmpty), 0);
    CHECK_EQ(run(f, 2000, 60000, kDrp), 0);
}

// A dark attach on the bias net (the link flips attached with VBUS 0) says nothing about a device: no edge, so no loop.
static void test_auto_wake_dark_attach_is_no_edge() {
    AutoWake w;
    CHECK_EQ(run(w, 1000, 5000, kEmpty), 1);
    for (std::uint32_t t = 5000; t < 200000; t += 4000) {
        CHECK_EQ(run(w, t, t + 1000, PortSense::Attached, false), 0);
        CHECK_EQ(run(w, t + 1000, t + 4000, kEmpty), 0);
    }
}

// A port that flips between looking empty and toggling by itself reads like replugs: kMaxTries per page open bounds it.
static void test_auto_wake_flips_are_capped() {
    AutoWake w;
    int n = 0;
    for (std::uint32_t t = 1000; t < 400000; t += 10000) {
        n += run(w, t, t + 5000, kDrp);
        n += run(w, t + 5000, t + 10000, kEmpty);
    }
    CHECK_EQ(n, int(AutoWake::kMaxTries));
}

// A manual Refresh / Reset & re-read spends the page's try (and opens the settle window); a replug after it still re-arms.
static void test_auto_wake_manual_refresh() {
    AutoWake m;
    m.spend(500);
    CHECK_EQ(run(m, 600, 100000, kDrp), 0);
    CHECK_EQ(run(m, 100000, 102000, kEmpty), 0);
    CHECK_EQ(run(m, 102000, 104000, kDrp), 1);
}

// Wake anything connected: the bank that idles dark (VBUS 0, CC1 8 mV, CC2 1.55 V) has no standby signature, and an empty port
// reads the same bias levels, so the verdict is the absence of every other fact. It leaves PortSense and the words alone.
static void test_wake_candidate() {
    Facts bank = facts(false, false, false);
    bank.vbus_mv = 0;
    CHECK_EQ(wake_candidate(bank), true);
    CHECK_EQ(source_asleep(bank), false);
    CHECK_EQ(int(classify_port_sense(bank)), int(PortSense::NoCharger));          // the page still says "No charger"
    Facts f = bank;
    f.inline_sink = true;           CHECK_EQ(wake_candidate(f), false);           // a live sink is inline
    f = bank; f.sink_seen = true;   CHECK_EQ(wake_candidate(f), false);           // a sink's frames were decoded
    f = bank; f.charger = true;     CHECK_EQ(wake_candidate(f), false);           // already attached
    f = bank; f.vbus_mv = -1;       CHECK_EQ(wake_candidate(f), false);           // no VBUS monitor: nothing known
    f = bank; f.vbus_mv = 5000;     CHECK_EQ(wake_candidate(f), false);           // the rail is up
    f = bank; f.vbus_mv = raguard::kVbusAttachedMv - 1; CHECK_EQ(wake_candidate(f), true);
    f = bank; f.wake_port_off = false; CHECK_EQ(wake_candidate(f), true);         // Wake sleeping port on, but no hold covers this port
    f.idle_rd_held = true;             CHECK_EQ(wake_candidate(f), false);        // its idle Rd hold is already waking it
    f.idle_rd_held = false; f.open_cc_mv = 2950; CHECK_EQ(wake_candidate(f), false);   // a standby line: the hold's own (its 600 ms re-read gap too)
    f = bank; f.cross = raguard::CrossKind::Crossed; CHECK_EQ(wake_candidate(f), false);   // two parties on the lines
    f = bank; f.cross = raguard::CrossKind::Hint;    CHECK_EQ(wake_candidate(f), false);
    f = bank; f.wait = raguard::WaitKind::ChargerWaiting; CHECK_EQ(wake_candidate(f), true);    // Rp at standby level, VBUS off (Xiaomi idle)
    f = bank; f.wait = raguard::WaitKind::DualRolePort;   CHECK_EQ(wake_candidate(f), false);   // DRP is NOT auto-woken (phones stay off OTG; explicit Reset & re-read wakes it)
    f.inline_sink = true;                                 CHECK_EQ(wake_candidate(f), false);
    f = bank; f.open_cc_mv = 2950;  CHECK_EQ(wake_candidate(f), true);            // the standby signature is one more case, not required
}

int main() {
    test_wake_candidate();
    test_auto_wake_once_per_page_open();
    test_auto_wake_needs_asleep_page_and_no_block();
    test_auto_wake_replug_rearms();
    test_auto_wake_same_episode_does_not_retry();
    test_auto_wake_dark_attach_is_no_edge();
    test_auto_wake_flips_are_capped();
    test_auto_wake_manual_refresh();
    test_default_tab();
    test_tab_empty();
    test_topology_word();
    test_empty_states();
    test_empty_states_when_possibly_inline();
    test_empty_footer_never_repeats_the_band();
    test_source_tab_reads_the_waiting_classifier();
    test_sink_tab_dual_role_port();
    test_bar_reads_the_waiting_classifier();
    test_the_three_readers_agree();
    test_crossed_cc_reads_on_the_tab_and_the_bar();
    test_source_asleep_hint_on_the_tab_and_the_bar();
    test_silent_cable_chip_words();
    test_wrap();
    test_status_text();
    test_status_diag_verdict();
    test_status_survey();
    test_survey_words();
    test_actions();
    test_place_actions();
    test_debounced_port_sense();
    test_no_pd_gate();
    test_protocol();
    test_id_value();
    return test_report("test_ui_connection");
}
