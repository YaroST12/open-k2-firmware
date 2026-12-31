// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Connection (page level, real Ui): which tab it opens on, the passive port topology it senses from the CC
// lines, the tab switching and the action pop-up (greyed Spoof while a device is inline), the Tools shortcut
// to Spoof, and that merely showing an empty state never drives the lines.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "repaint_cover.h"
#include "k2/core/held.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "ui_nav.h"

using namespace k2;

#define CHECK(c) CHECK_EQ(int(!!(c)), 1)

// A new Ui every time: init() keeps the submenu stack and the link state of the previous case.
static Ui *g_ui = nullptr;   // the last fresh_ui(): the Overview's section geometry
static Ui &fresh_ui() {
    static std::unique_ptr<Ui> ui;
    ui = std::make_unique<Ui>();
    g_ui = ui.get();
    g_stub = StubState();
    g_stub.ms = 10000;
    g_stub.cc = 0;                    // the stub's default (CC1 active) would make a charger "attached"
    g_stub.pm.vbus_mv = 0;
    ui->init(g_stub.ms);
    ui->set_rotation(0, g_stub.ms);
    for (uint32_t t = 10100; t <= 11500; t += 100) ui->tick(t);   // the link starts attached; VBUS down + no CC detaches it
    g_stub.ms = 12000;
    return *ui;
}

// A load behind the K2: the link goes inline once it sees VBUS and current flowing through.
static void make_inline(Ui &ui, uint32_t t) {
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 19700;
    g_stub.pm.current_ma = 2000;
    for (int i = 0; i < 3; i++) ui.tick(t + 100u * i);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
}

static const ConnectionPage &cp(const Ui &ui) { return ui.connection_page(); }
// The Overview section i's top (0..2: Charger, Cable, Sink; 3: the list's end; 4: the pinned contract box's top), as last painted.
static int sec_y(int i) { return cp(*g_ui).section_y(i); }
static int sec_rows_end(int i) { return sec_y(i + 1) - kit::kSecGapH; }
static constexpr int kPinHead = 2 + 0;   // the contract box: its heading starts under the outline and the pad

// CC levels the ADC averages: both lines at Rp = a receptacle charger straight on the top plug, one = a cable
// in between, none = nothing.
static void set_cc(int cc1, int cc2) {
    adc::Reading r;
    r.cc1_mv = static_cast<uint16_t>(cc1);
    r.cc2_mv = static_cast<uint16_t>(cc2);
    g_stub.adc = r;
}

// Open Connection on `tab_alias` and let the topology window fill (ten-hertz ticks, ~1 s).
static uint32_t open_and_settle(Ui &ui, uint8_t page, uint32_t t) {
    ui.goto_page(page, t);
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    return t;
}

// Every active CC / PD operation the stub counts (the link's own inline state is not one: it only reads).
static int acts() {
    return g_stub.ra_ons + g_stub.ra_offs + g_stub.rd_pauses + g_stub.scans + g_stub.cc_detaches + g_stub.rescans +
           g_stub.force_line + g_stub.identifies + g_stub.getcaps + g_stub.requests + g_stub.probes + g_stub.hard_resets +
           g_stub.new_sources + g_stub.clear_sources + g_stub.unit_detaches + g_stub.unit_attaches + g_stub.releases +
           g_stub.rd_releases + g_stub.rd_run_changes;
}

static void test_place_aliases_pick_tab() {
    Ui &ui = fresh_ui();
    CHECK(ui.goto_page(kConnTabAlias + 2, 20000));
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
    CHECK(ui.goto_page(kConnTabAlias + 1, 20100));
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
    CHECK(ui.goto_page(kConnTabAlias, 20200));
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
}

static void test_topology_from_the_cc_lines() {
    struct Case { int cc1, cc2; raguard::Topology want; const char *name; };
    const Case cases[] = {
        {3300, 3300, raguard::Topology::DirectReceptacle, "Rp on both lines"},
        {3300, 0, raguard::Topology::CableSingleCc, "Rp on one line"},
        {0, 3300, raguard::Topology::CableSingleCc, "Rp on the other line"},
        {0, 0, raguard::Topology::NoSource, "nothing"},
    };
    for (const Case &c : cases) {
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 0;
        set_cc(c.cc1, c.cc2);
        open_and_settle(ui, kConnTabAlias, 20000);
        if (cp(ui).facts().topo != c.want) std::printf("topology case: %s\n", c.name);
        CHECK_EQ(int(cp(ui).facts().topo), int(c.want));
    }
}

// The remote session block reads the same classifier without the page: Ui::passive_facts() is the one
// implementation the page paints from (conn::sense_passive), so with the page open and settled both agree on the
// topology, the waiting classifier and the standby evidence, and the call works with no page on screen.
static void test_passive_facts_are_the_pages_facts() {
    struct Case { int cc1, cc2, vbus; };
    const Case cases[] = {{3300, 3300, 0}, {3300, 0, 0}, {0, 3300, 0}, {0, 0, 0}, {3300, 3300, 5000}};
    for (const Case &c : cases) {
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = c.vbus;
        set_cc(c.cc1, c.cc2);
        for (int i = 0; i < 12; i++) ui.tick(g_stub.ms += 100);   // the analog snapshot lands with no page open
        const conn::Facts off = ui.passive_facts();               // no Connection page on screen
        open_and_settle(ui, kConnTabAlias, 20000);
        const conn::Facts on = cp(ui).facts();
        CHECK_EQ(int(off.topo), int(on.topo));
        CHECK_EQ(int(off.wait), int(on.wait));
        CHECK_EQ(int(off.cross), int(on.cross));
        CHECK_EQ(int(off.open_cc_mv), int(on.open_cc_mv));
        CHECK_EQ(int(off.charger), int(on.charger));
        CHECK_EQ(int(off.vbus_mv), int(on.vbus_mv));
    }
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 0;
    set_cc(3300, 3300);
    for (int i = 0; i < 12; i++) ui.tick(g_stub.ms += 100);
    CHECK_EQ(int(ui.passive_facts().topo), int(raguard::Topology::DirectReceptacle));
}

static void test_topology_unknown_unless_passive_and_dead() {
    {   // VBUS up: the lines are not a waiting charger any more
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 5000;
        set_cc(3300, 3300);
        open_and_settle(ui, kConnTabAlias, 20000);
        CHECK_EQ(int(cp(ui).facts().topo), int(raguard::Topology::Unknown));
    }
    {   // no ADC reading at all
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 0;
        g_stub.adc.reset();
        open_and_settle(ui, kConnTabAlias, 20000);
        CHECK_EQ(int(cp(ui).facts().topo), int(raguard::Topology::Unknown));
    }
    {   // a device inline (VBUS and current flowing through)
        Ui &ui = fresh_ui();
        set_cc(3300, 3300);
        make_inline(ui, 20000);
        open_and_settle(ui, kConnTabAlias, 20400);
        CHECK_EQ(int(cp(ui).facts().topo), int(raguard::Topology::Unknown));
    }
    {   // the K2 holds Rd itself (self-powered run): not passive, whatever the lines show
        Ui &ui = fresh_ui();
        g_stub.self_powered = true;
        set_cc(3300, 3300);
        open_and_settle(ui, kConnTabAlias, 20000);
        CHECK_EQ(int(cp(ui).facts().topo), int(raguard::Topology::Unknown));
    }
}

// Showing every empty state on every topology only reads: no Rd, Ra, scan, rescan, request or line force.
static void test_empty_states_are_passive() {
    const int ccs[][2] = {{3300, 3300}, {3300, 0}, {0, 0}};
    for (const auto &cc : ccs) {
        for (int tab = 0; tab < 3; tab++) {
            Ui &ui = fresh_ui();
            g_stub.pm.vbus_mv = 0;
            set_cc(cc[0], cc[1]);
            const int base = acts();
            const uint32_t t = open_and_settle(ui, kConnTabAlias + uint8_t(tab), 20000);
            CHECK_EQ(int(cp(ui).tab()), tab);
            ui.tick(t + 100);
            if (acts() != base) std::printf("active op: cc=%d/%d tab=%d ra=%d/%d scans=%d rescans=%d detach=%d\n", cc[0], cc[1], tab,
                                            g_stub.ra_ons, g_stub.ra_offs, g_stub.scans, g_stub.rescans, g_stub.cc_detaches);
            CHECK_EQ(acts(), base);
        }
    }
}

// Which actions each page lists, in order: the ones that act on this partner alone, the tools are in Tools.
static void check_acts(Ui &ui, std::initializer_list<conn::Act> want) {
    CHECK_EQ(cp(ui).item_count(), int(want.size()));
    int i = 0;
    for (const conn::Act a : want) { CHECK_EQ(int(cp(ui).item(i).act), int(a)); i++; }
}
static void test_place_items_per_tab() {
    using A = conn::Act;
    for (const bool inl : {false, true}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        if (inl) make_inline(ui, t);
        ui.goto_page(kConnTabAlias, t += 100);
        ui.tick(t += 50);
        CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
        check_acts(ui, {A::ResetLink});
        CHECK_EQ(cp(ui).item(0).enabled, true);
        CHECK_EQ(cp(ui).actions_mode(), true);                       // the page itself: the actions, the facts under them
        ui.goto_page(kConnTabAlias + 1, t += 100);
        ui.tick(t += 50);
        CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
        check_acts(ui, {A::ReadCable, A::SaveCable});   // no Reset: that is the charger's (and the sink's inline)
        ui.goto_page(kConnTabAlias + 2, t += 100);
        ui.tick(t += 50);
        CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
#if K2_TWIN
        if (inl) check_acts(ui, {A::ResetLink, A::Identify, A::TwinSave});
        else check_acts(ui, {A::Identify, A::TwinSave});
#else
        if (inl) check_acts(ui, {A::ResetLink, A::Identify});
        else check_acts(ui, {A::Identify});
#endif
        if (!inl) CHECK_EQ(cp(ui).item(0).enabled, false);           // no device attached
        ui.on_button(Button::Back, ButtonEvent::Short, t += 50);     // up one level: the Overview, opened by name or not
        CHECK_EQ(cp(ui).overview_mode(), true);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 50);     // then out, to the page it was opened over
        CHECK_EQ(on_pd(ui), 0);
    }
}

// Cable > Save says what the library did: a new entry, one that took the full read, answers that did not fit, no room.
namespace k2::storage { extern bool k2_stub_volume_full; }
static void test_save_cable_says_what_happened() {
    constexpr int save_i = 1;
    using E = emlib::Err;
    using T = k2::FooterTone;
    struct Want { emlib::Result r; bool volume_full; const char *text; T tone; };
    const Want want[] = {
        {{E::Ok, 3, false, false, 0}, false, "Cable saved", T::Ok},
        {{E::Ok, 3, true, false, 0}, false, "Already saved", T::Info},
        {{E::Ok, 3, false, true, 0}, false, "Cable updated", T::Ok},
        {{E::Ok, 3, false, false, 3}, false, "Saved. Answers cut: 3", T::Caution},
        {{E::Ok, 3, false, true, 1}, false, "Updated. Answers cut: 1", T::Caution},
        {{E::Full, 3, false, true, 0}, false, "Storage full. Not updated", T::Error},
        {{E::Full, 4, false, false, 0}, true, "Storage full", T::Error},
        {{E::Full, 4, false, false, 0}, false, "Library full", T::Error},
    };
    for (const Want &w : want) {
        Ui &ui = fresh_ui();
        g_stub.em.valid = true;   // a read cable: Save is enabled
        g_stub.em.num_vdos = 5;
        g_stub.em.spec_rev = 2;
        ui.goto_page(kConnTabAlias + 1, 20100);
        ui.tick(20150);
        g_stub.lib_current = w.r;
        storage::k2_stub_volume_full = w.volume_full;
        CHECK_EQ(cp(ui).actions_mode(), true);
        for (int i = 0; i < save_i; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 20200 + 10 * i);
        ui.on_button(Button::Ok, ButtonEvent::Short, 20500);
        CHECK_STR(ui.context().toast.view().data(), w.text);
        CHECK_EQ(int(ui.context().toast.tone), int(w.tone));
    }
    storage::k2_stub_volume_full = false;
    g_stub.lib_current.reset();
}

// The QR code of the cable on the port carries the answers of its full read, as a saved cable's does.
static void test_cable_share_carries_the_full_read() {
    namespace rec = qrshare::records;
    cable_full::Full read;
    read.valid = true;
    read.p1.svids_ack = true;
    read.p1.nsvid = 1;
    read.p1.svid[0] = 0x8087;
    const std::array<uint32_t, 5> vdos = {0xFF00A041, 0x180005AC, 0x00001234, 0x12340101, 0x00024643};
    for (bool full : {false, true}) {
        Ui &ui = fresh_ui();
        g_stub.em.valid = true;
        g_stub.em.num_vdos = 5;
        g_stub.em.spec_rev = 2;
        std::copy(vdos.begin(), vdos.end(), g_stub.em.raw_vdos.begin());
        g_stub.cable_full = full ? read : cable_full::Full{};
        ui.goto_page(kConnTabAlias + 1, 20100);
        ui.tick(20150);
        ui.on_button(Button::Ok, ButtonEvent::Long, 20200);
        CHECK(ui.menu() == Menu::Share);
        static emk_quirk::Quirks q;
        emk_full::to_quirks(full ? read : cable_full::Full{}, q);
        std::array<uint8_t, rec::kMaxEmarker> v1{}, v2{};
        const std::size_t n = rec::emarker(emrec::make(vdos, 2, "Live cable"), "Live cable", &q, v1);
        const std::size_t n2 = rec::pack_v2(qrshare::Type::Emarker, {v1.data(), n}, v2);
        const std::span<const uint8_t> got = ui.share().record();
        CHECK_EQ(got.size(), n2);
        CHECK(std::equal(got.begin(), got.end(), v2.begin()));
    }
    g_stub.cable_full = {};
}

// ---- which side a VDM answer belongs to (the engine files them by the sender's power role) ----

static std::vector<uint16_t> frame() { return std::vector<uint16_t>(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT); }

static void settle(Ui &ui, uint32_t &t);
// Down past the last action: the facts get the whole page. Stays on the last action when they all fit under it.
static void open_facts(Ui &ui, uint32_t &t) {
    for (int i = 0; i <= cp(ui).act_count() && !cp(ui).facts_mode(); i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 20);
    ui.context().toast.clear();   // a greyed action's reason, passed on the way
    settle(ui, t);
}
// Every text the page draws from its top to the last fact.
static std::string facts_text(Ui &ui, uint32_t &t) {
    static std::string all;
    all.clear();
    trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { all += s; all += '\n'; });
    const_cast<ConnectionPage &>(cp(ui)).invalidate();
    settle(ui, t);
    open_facts(ui, t);
    for (int i = cp(ui).result_rows(); i > ConnectionPage::kPlaceRows; i--) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 20); settle(ui, t); }
    trunc::set_text_hook(nullptr);
    return all;
}

// The slice's facts as the user sees them after the page had a second to settle.
static std::vector<uint16_t> show(Ui &ui, uint8_t tab, uint32_t &t) {
    ui.goto_page(static_cast<uint8_t>(kConnTabAlias + tab), t += 100);
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    open_facts(ui, t);
    if (const char *dir = std::getenv("K2_DUMP")) {
        static int n = 0;
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_side%02d_tab%d.panel", dir, n++, tab);
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
    return frame();
}

static void set_id(k2::pd::VdmInfo &v, uint16_t vid, uint16_t pid, const char *vendor) {
    v.identity.valid = true; v.identity.vid = vid; v.identity.pid = pid; v.identity.vendor = vendor;
    v.identity.id_header = 0x80000000u | vid;
}

// A charger and a phone behind the K2, as on the bench: the charger answered Discover Identity as the source, the phone
// answered the charger's own Discover Identity as the sink. The Source tab shows the charger, the Sink tab the phone, and
// neither tab moves when the other side's answer changes.
static void test_each_tab_shows_its_own_side() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;   // a Source_Capabilities arrived: the page is no longer waiting
    g_stub.pd_seen_attach = true;                  // caps are PD messages (the driver sets this on any decode)
    g_stub.ol_facts.far_pd_message = true;         // the phone answered the charger's own Discover Identity
    uint32_t t = 21000;
    ui.tick(t);
    set_id(g_stub.vdm, 0x2B01, 0x0000, "Unknown");
    set_id(g_stub.sink_vdm, 0x18D1, 0x4EE1, "Google");
    const auto src_a = show(ui, 0, t);
    const auto snk_a = show(ui, 2, t);
    CHECK(src_a != snk_a);

    set_id(g_stub.sink_vdm, 0x05AC, 0x1A2B, "Apple");   // another phone answers: only the Sink tab moves
    const auto src_b = show(ui, 0, t);
    const auto snk_b = show(ui, 2, t);
    CHECK(src_b == src_a);
    CHECK(snk_b != snk_a);

    set_id(g_stub.vdm, 0x05AC, 0x1A2B, "Apple");        // another charger answers: only the Source tab moves
    const auto src_c = show(ui, 0, t);
    const auto snk_c = show(ui, 2, t);
    CHECK(src_c != src_b);
    CHECK(snk_c == snk_b);

    // A vendor SVID is a protocol of the side that listed it, never a shared Alt entry.
    g_stub.vdm.num_svids = 1; g_stub.vdm.svids[0] = 0x2717;
    const auto src_d = show(ui, 0, t);
    const auto snk_d = show(ui, 2, t);
    CHECK(src_d != src_c);                              // the Source tab gains its Proto row
    CHECK(snk_d == snk_c);                              // the Sink tab does not
    g_stub.vdm.num_svids = 0;
    g_stub.sink_vdm.num_svids = 1; g_stub.sink_vdm.svids[0] = 0x2717;
    CHECK(show(ui, 0, t) == src_c);                     // the Source tab is back to what it was
    CHECK(show(ui, 2, t) != snk_c);
    g_stub.vdm = {};
    g_stub.sink_vdm = {};
}

// A sink that negotiated behind the K2 (a sniffed Request: the engine's contract) stays "seen" after the
// inline latch expires (2 s quiet, no current, no new Request): the Sink tab then shows the sink's rows,
// not the NO DEVICE empty state. The empty frame is captured on the same page first, nothing attached.
static void test_sink_tab_not_empty_when_a_sink_was_seen() {
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
    uint32_t t = 20000;
    const auto empty = show(ui, 2, t);              // Sink tab, nothing attached, no sink seen: the empty state
    // A Request was sniffed on CC; set before the attach so the attach edge itself does not count it as
    // a "new" Request for the inline detector.
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 1; g_stub.contract.mv = 9000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.contract.requests = 1;
    g_stub.pd_seen_attach = true;                  // the sniffed Request is a decoded PD message
    g_stub.ol_facts.far_pd_message = true;         // ... sent by the sink: it answered
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    g_stub.cc = 1; g_stub.pm.current_ma = 2000;     // attach with a load behind the K2: inline latches
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
    g_stub.pm.current_ma = 0;                       // the sink goes quiet: the latch expires after the quiet window
    for (uint32_t i = 0; i < k2::pd::kInlineQuietMs / 100 + 10; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    const auto seen = show(ui, 2, t);               // same tab, a sink was seen on CC
    CHECK(seen != empty);                           // rows, not the empty state
    g_stub.contract = {};
}

// A non-PD source (attached, but Source_Capabilities never arrive): the "PD present" verdict stays Pending
// for the settle window (the Source tab still shows "Waiting for caps..."), settles to None at attach+1.5 s
// and the tab then says there is no PD (ROADMAP 2026-11-10, Row C); the caps wait itself still ends after
// pd::kWaitingCapsMs.
static void dump_panel(const char *name);
static void test_source_tab_leaves_waiting_after_timeout() {
    Ui &ui = fresh_ui();                    // detached: cc 0, VBUS 0
    g_stub.pm.vbus_mv = 5000;              // a plain 5 V port, no PD traffic at all
    g_stub.cc = 1;                         // attach: CC back with VBUS up; the caps counter never moves
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    CHECK_EQ(int(ui.link().waiting()), 1);
    ui.goto_page(kConnTabAlias, t += 100);
    for (int i = 0; i < 8; i++) ui.tick(t += 100);     // t = 21200: still inside the 1.5 s settle window
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::Pending));
    const auto waiting_frame = frame();                // Source tab: "Waiting for caps..."
    dump_panel("k2_source_waiting_caps");
    for (int i = 0; i < 6; i++) ui.tick(t += 100);     // past attach+1500: the verdict settles
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
    CHECK_EQ(int(ui.link().pd_none_why()), int(pd::PdNoneWhy::SourceNeverOffered));
    const auto after = frame();
    CHECK(after != waiting_frame);                     // the tab now says there is no PD
    CHECK_EQ(int(ui.link().waiting()), 1);             // the caps wait itself is unchanged
    for (int i = 0; i < 45; i++) ui.tick(t += 100);    // 5.5 s with no caps
    CHECK_EQ(int(ui.link().waiting()), 0);             // the timeout ended the wait
}

// Place-page list geometry (Option B 208x240, x offset +16 for left OppRail in rot 0): rows from the page's facts_y() (kPlaceListY without the actions), pitch 21, value at logical x 52 (panel x 68).
static bool place_row_value_is(int idx, const char *text, uint16_t colour = kText) {
    constexpr int kValX = kOppRailThickness + 52, kPitch = 21;
    const int kRowY0 = cp(*g_ui).facts_y();
    constexpr int W = 204 - 52;
    const int y = kRowY0 + idx * kPitch;
    const int vy = y + kit::row_text_y(kPitch, 16);
    uint16_t saved[W * (kPitch - 1)];
    for (int dy = 1; dy < kPitch; dy++)
        for (int x = 0; x < W; x++) saved[(dy - 1) * W + x] = g_panel[(y + dy) * LCD_WIDTH + kValX + x];
    const Surface s{0, 0, LCD_WIDTH, LCD_HEIGHT};
    gfx_fill(s, kValX, y + 1, W, kPitch - 1, kBg);
    gfx_text(s, kSmall, kValX, vy, text, colour, kBg);
    bool same = true;
    for (int dy = 1; dy < kPitch && same; dy++)
        for (int x = 0; x < W; x++)
            if (g_panel[(y + dy) * LCD_WIDTH + kValX + x] != saved[(dy - 1) * W + x]) { same = false; break; }
    for (int dy = 1; dy < kPitch; dy++)
        for (int x = 0; x < W; x++) g_panel[(y + dy) * LCD_WIDTH + kValX + x] = saved[(dy - 1) * W + x];
    return same;
}

// A row whose value is two runs: the volts, then the tail (a current, or the watts of an AVS) in its own colour.
static bool place_row_split_is(int idx, const char *head, const char *tail, uint16_t hc, uint16_t tc) {
    constexpr int kValX = kOppRailThickness + 52, kPitch = 21;
    const int kRowY0 = cp(*g_ui).facts_y();
    constexpr int W = 204 - 52;
    const int y = kRowY0 + idx * kPitch;
    const int vy = y + kit::row_text_y(kPitch, 16);
    uint16_t saved[W * (kPitch - 1)];
    for (int dy = 1; dy < kPitch; dy++)
        for (int x = 0; x < W; x++) saved[(dy - 1) * W + x] = g_panel[(y + dy) * LCD_WIDTH + kValX + x];
    const Surface s{0, 0, LCD_WIDTH, LCD_HEIGHT};
    gfx_fill(s, kValX, y + 1, W, kPitch - 1, kBg);
    gfx_text(s, kSmall, kValX, vy, head, hc, kBg);
    gfx_text(s, kSmall, kValX + int(std::strlen(head)) * kSmall.adv, vy, tail, tc, kBg);
    bool same = true;
    for (int dy = 1; dy < kPitch && same; dy++)
        for (int x = 0; x < W; x++)
            if (g_panel[(y + dy) * LCD_WIDTH + kValX + x] != saved[(dy - 1) * W + x]) { same = false; break; }
    for (int dy = 1; dy < kPitch; dy++)
        for (int x = 0; x < W; x++) g_panel[(y + dy) * LCD_WIDTH + kValX + x] = saved[(dy - 1) * W + x];
    return same;
}

static bool nopd_row_value_is(int idx, const char *text, uint16_t colour = kText) {
    return place_row_value_is(idx, text, colour);
}

// A source without PD still advertises its Rp on the active CC line: once the no-PD verdict has settled
// (ROADMAP 2026-11-10, Row C), the Source tab shows the no-PD message plus a Type-C row whenever an Rp is
// there -- a default-USB Rp (CC 0.41 V) included -- with the measured VBUS in the row (never a hardcoded 5 V).
static void test_source_tab_typec_advertisement() {
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 5000;               // a plain 5 V port, no PD traffic at all
    g_stub.cc = 1;                          // attach: CC back with VBUS up; the caps counter never moves
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    for (int i = 0; i < 16; i++) ui.tick(t += 100);    // past the 1.5 s settle: the verdict is None
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
    set_cc(408, 1);                         // a default-USB Rp on the active line
    ui.tick(t += 100);
    show(ui, 0, t);
    CHECK_EQ(cp(ui).result_rows(), 1);                  // the Type-C row
    CHECK(nopd_row_value_is(0, "5V USB default"));
    // A 3 A Rp while VBUS sits at 20.2 V: the same row, now showing the measured voltage (and the
    // longest wording still fits the 19-cell column -- the trunc check at the end of main).
    set_cc(1678, 3300);
    g_stub.pm.vbus_mv = 20250;
    ui.tick(t += 100);
    show(ui, 0, t);
    CHECK_EQ(cp(ui).result_rows(), 1);
    CHECK(nopd_row_value_is(0, "20.2V 3A"));
    // Default-USB Rp at 20.2 V: the longest possible Type-C row ("20.2V USB default", 17 cells).
    set_cc(408, 1);
    ui.tick(t += 100);
    show(ui, 0, t);
    CHECK_EQ(cp(ui).result_rows(), 1);
    CHECK(nopd_row_value_is(0, "20.2V USB default"));
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);   // every Type-C row above fit the 19-cell column
#endif
    g_stub.pm.vbus_mv = 5000;
}

// Dock -> K2 -> laptop with no PD traffic of its own (hardware 2026-11-09). A sink's Rd on the far side no longer says anything
// (user decision 2026-11-15: only a load or a sink's Request latches); once the laptop draws, the Link calls it inline, the
// Source tab's "PD none" row says the line is in use, and the Sink tab is not the NO DEVICE empty state.
static void test_source_and_sink_tabs_say_in_use_when_possibly_inline() {
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 5000;                          // 5 V alone is a standalone K2; a load is what says "inline"
    g_stub.cc = 1;
    g_stub.pd_seen_attach = true;                      // a decoded PD message: the verdict is Present, the rows body stays
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    for (int i = 0; i < 55; i++) ui.tick(t += 100);   // the waiting-for-caps window is over
    set_cc(1676, 3303);
    ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    const auto src_alone = show(ui, 0, t);
    const auto snk_alone = show(ui, 2, t);
    ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);         // the sink-band level alone latches nothing
    CHECK(show(ui, 0, t) == src_alone);
    g_stub.pm.current_ma = 400;                        // the laptop draws: certain evidence
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
    CHECK(show(ui, 0, t) != src_alone);                // "PD none, line in use"
    CHECK(show(ui, 2, t) != snk_alone);                // the Sink tab leaves the empty state
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.pm.current_ma = 0;
    g_stub.pm.vbus_mv = 5000;
}

// The Legacy row of the no-PD Source tab lists D+/D- fast-charge protocols only: a PD-family verdict
// (Pd, PdPe, PdMtk, PdLikely) never gets a row there (ROADMAP 2026-11-10, Row C: the no-PD body keeps the
// Type-C row and adds Legacy when D+/D- answered).
static void test_source_tab_legacy_row_skips_pd_verdicts() {
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 5000;
    g_stub.cc = 1;
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    for (int i = 0; i < 16; i++) ui.tick(t += 100);    // past the settle: the verdict is None
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
    set_cc(1678, 3300);
    g_stub.fc = fastcharge::Protocol::Qc2_5V;           // a D+/D- protocol: the Legacy row appears
    ui.tick(t += 100);
    show(ui, 0, t);
    const int rows_qc = cp(ui).result_rows();           // Type-C, Legacy
    CHECK_EQ(rows_qc, 2);
    CHECK(nopd_row_value_is(1, "QC2", kEnergy));                 // fc_pill_text for Qc2_5V
    for (fastcharge::Protocol p : {fastcharge::Protocol::Pd, fastcharge::Protocol::PdPe,
                                   fastcharge::Protocol::PdMtk, fastcharge::Protocol::PdLikely}) {
        g_stub.fc = p;                                  // a PD verdict: no Legacy row
        ui.tick(t += 100);
        show(ui, 0, t);
        CHECK_EQ(cp(ui).result_rows(), rows_qc - 1);
    }
    g_stub.fc = fastcharge::Protocol::Pending;
}

// The Sink tab omits the Data row when the data line says nothing (the bug-9 rule): no "Data -"
// placeholder. Rows here: ID, Request, State, Pwr, USB, Caps -- six fact rows.
static void test_sink_tab_omits_empty_data_row() {
    Ui &ui = fresh_ui();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 1;
    g_stub.contract.mv = 5000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // the Request is PD traffic, answered by the sink
    uint32_t t = 20000;
    show(ui, 2, t);                                     // Sink tab, a sink was seen on CC
    CHECK_EQ(cp(ui).result_rows(), 6);                  // no Data row: nothing is known about the data line
    g_stub.ul.family = usblink::Family::Usb32; g_stub.ul.mbps = 5000;
    g_stub.ul.conf = usblink::Confidence::Negotiated;
    ui.tick(t += 100);
    show(ui, 2, t);
    CHECK_EQ(cp(ui).result_rows(), 6);                  // a plain "5G" would only repeat the USB row
    g_stub.ul = {}; g_stub.contract = {}; g_stub.pd_seen_attach = false; g_stub.ol_facts.far_pd_message = false;
}

// The Proto row must survive the 9-row cap: when the Alt row would only show "-", it is dropped and the
// protocol name takes its slot. Ten rows are built here (ID, PD, Fixed, Fixed, PPS, PPS, Used, USB, Alt,
// Proto), so without the fix the Proto row spills and adding an SVID changes nothing on the panel.
static void test_proto_row_survives_the_row_cap() {
    Ui &ui = fresh_ui();
    ui.debug_link(true, 20000);            // attached, not waiting
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 5;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.pdos[3] = {pd::PdoType::Pps, 3300, 11000, 5000, 0, 55000};
    g_stub.caps.pdos[4] = {pd::PdoType::Pps, 3300, 21000, 3250, 0, 68250};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 5; g_stub.contract.mv = 21000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
    set_id(g_stub.vdm, 0x2B01, 0x0000, "Unknown");
    uint32_t t = 21000;
    ui.tick(t);
    g_stub.vdm.num_svids = 0;
    const auto no_proto = show(ui, 0, t);
    g_stub.vdm.num_svids = 1; g_stub.vdm.svids[0] = 0x2717;   // a vendor protocol SVID: the Proto row appears
    const auto with_proto = show(ui, 0, t);
    CHECK(with_proto != no_proto);
    // The rating a Motorola charger names joins its row ("Motorola PD 068A"): a short list, scrolled to its end.
    g_stub.caps.num_pdos = 1; g_stub.contract.pos = 1; g_stub.contract.mv = 5000;
    g_stub.vdm.svids[0] = 0x22B8;
    const auto shown = [&] {
        (void)show(ui, 0, t);
        for (int i = 0; i < 3; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        for (int i = 0; i < 12 || ui.painting(); i++) ui.tick(t += 100);
        return frame();
    };
    const auto named = shown();
    g_stub.vdm.rating = 0x30363841; g_stub.vdm.rating_svid = 0x22B8;
    CHECK(shown() != named);
    g_stub.vdm = {}; g_stub.contract = {}; g_stub.caps = {};
}

// Thunderbolt and DisplayPort: the Source tab gains TBT, TB max and DP rows for a partner that lists them (the
// Cable tab its TB max row), and the longest values are drawn whole.
static void test_thunderbolt_and_dp_rows() {
    Ui &ui = fresh_ui();
    ui.debug_link(true, 20000);
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.vid = 0; em.speed_str = "USB4 Gen4 (80G)"; em.max_current_a = 5; em.max_voltage_v = 50; em.max_power_w = 240;
    em.type_c_plug = true; em.raw_vdos[4] = 0x000A2644;
    g_stub.ul.family = usblink::Family::Usb32; g_stub.ul.mbps = 10000; g_stub.ul.conf = usblink::Confidence::Advertised;
    uint32_t t = 21000;
    ui.tick(t);
    const auto plain = show(ui, 0, t);
    const int rows_plain = cp(ui).result_rows();
    show(ui, 1, t);
    const int cable_plain = cp(ui).result_rows();
    g_stub.ul.tbt_adv = g_stub.ul.dp_adv = true;
    g_stub.ul.tbt_seen = g_stub.ul.dp_seen = usblink::AltSeen::Read;
    g_stub.ul.dp_mode = 0x00003C46; g_stub.ul.tbt_mode = 1; g_stub.ul.cable = 1 | 4 << 2;
    CHECK(show(ui, 0, t) != plain);
    CHECK_EQ(cp(ui).result_rows(), rows_plain + 3);
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), cable_plain + 1);
    // the outcome alone repaints the row
    const auto read = show(ui, 0, t);
    g_stub.ul.tbt_seen = usblink::AltSeen::Silent;
    g_stub.ul.dp_mode = 0x00003F46;   // all six pin assignments
    CHECK(show(ui, 0, t) != read);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.caps = {}; g_stub.ul = {};
}

// The Data row only appears when it says something the USB row does not: a plain rate that would just
// repeat the USB row ("5G" with no cable read) is omitted; "5G of 10G" (the cable carries more) stays.
static void test_data_row_only_when_it_adds_something() {
    Ui &ui = fresh_ui();
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 1;
    g_stub.contract.mv = 5000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000; g_stub.contract.requests = 1;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // the Request is PD traffic, answered by the sink
    make_inline(ui, 30000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.ul.family = usblink::Family::Usb32; g_stub.ul.mbps = 5000; g_stub.ul.conf = usblink::Confidence::Negotiated;
    uint32_t t = 31000;
    ui.tick(t);
    show(ui, 2, t);                                   // Sink tab, no cable read: Data would be plain "5G"
    const int rows_plain = cp(ui).result_rows();
    g_stub.em.valid = true; g_stub.em.raw_vdos[4] = 2;  // a 10G cable: Data "5G of 10G" says something
    g_stub.em.max_power_w = 100;
    show(ui, 2, t);
    const int rows_cable = cp(ui).result_rows();
    CHECK_EQ(rows_cable, rows_plain + 1);             // the Data row appeared exactly there
    g_stub.em = {}; g_stub.contract = {}; g_stub.caps = {}; g_stub.ul = {};
}

// A change that never reaches the screen (the Request counter, the VDM request counter) writes no pixel;
// a displayed change still runs match_live (the page builds its cells every tick since the input sigs went).
static void test_non_displayed_inputs_do_not_run_match_live() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 3; g_stub.contract.mv = 8880; g_stub.contract.op_ma = g_stub.contract.max_ma = 2050;
    uint32_t t = 51000;
    ui.tick(t);
    show(ui, 0, t);
    for (int i = 0; i < 10; i++) ui.tick(t += 100);          // settled
    const uint32_t base = g_match_live_calls;
    const unsigned px0 = g_lcd_pixels;
    g_stub.contract.requests += 5;                            // counters, never rendered
    g_stub.vdm.requests += 3;
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    (void)base;                                               // built every tick: the pixels are the contract
    CHECK_EQ(int(g_lcd_pixels - px0), 0);
    g_stub.contract.mv += 60;                                 // a displayed input: exactly one run
    const uint32_t c0 = g_match_live_calls;
    ui.tick(t += 100);
    CHECK(g_match_live_calls - c0 >= 1u);
    g_stub.contract = {};
}

// True when the value column of list row `idx` shows exactly `text`: the band the page painted is saved,
// the candidate is drawn the same way the row draws it (kSmall at kValX, kText on kBg) and compared pixel
// for pixel, then the page's band is restored. The row geometry is ui_connection_page.cpp's (kRowY0 =
// kit::kBodyY + 18, pitch 20, value at x 64).
static bool row_value_is(int idx, const char *text, uint16_t ink = kText) {
    return place_row_value_is(idx, text, ink);
}

// A plain 5 V source without PD (only its Rp advertises the current) plus a sink seen on CC: the Sink
// tab's Pwr row is the Type-C default budget, labelled as a budget ("up to 2.5W" for a 500 mA Rp,
// "up to 15W" for 3 A) -- never a bare "2W"/"15W" that reads as a measurement. With a decoded PD
// contract the row is what the sink asks ("18W").
static void test_sink_tab_pwr_row_is_a_budget_without_pd() {
    {   // default-USB Rp (CC 0.41 V -> 500 mA): "up to 2.5W"
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 5000;
        g_stub.cc = 1;                        // attach: CC back with VBUS up, no PD traffic at all
        g_stub.contract.valid = true;         // a sink was seen on CC: the Sink tab shows rows, not the empty state
        g_stub.pd_seen_attach = true;         // the sniffed Request is a decoded PD message...
        g_stub.ol_facts.far_pd_message = true;  // ... sent by the sink: the verdict is Present, the rows body stays
        uint32_t t = 20000;
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        CHECK_EQ(int(ui.link().attached()), 1);
        set_cc(408, 1);                       // the Rp advertisement on the active line: 500 mA
        ui.tick(t += 100);
        show(ui, 2, t);                       // Sink tab
        CHECK_EQ(cp(ui).result_rows(), 5);    // ID, Request, Pwr, USB, Caps
        CHECK(row_value_is(2, "up to 2.5W"));
        CHECK(!row_value_is(2, "2W"));        // the old integer-math reading is gone
        g_stub.contract = {};
    }
    {   // 3 A Rp (CC 1.68 V): "up to 15W"
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 5000;
        g_stub.cc = 1;
        g_stub.contract.valid = true;
        g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;
        uint32_t t = 20000;
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        CHECK_EQ(int(ui.link().attached()), 1);
        set_cc(1678, 1);
        ui.tick(t += 100);
        show(ui, 2, t);
        CHECK_EQ(cp(ui).result_rows(), 5);
        CHECK(row_value_is(2, "up to 15W"));
        CHECK(!row_value_is(2, "15W"));
        g_stub.contract = {};
    }
    {   // a decoded PD contract: the watts asked; the page's line names the offer
        Ui &ui = fresh_ui();
        g_stub.pm.vbus_mv = 5000; g_stub.cc = 1;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;   // a Source_Capabilities arrived
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
        g_stub.contract.pos = 1; g_stub.contract.mv = 9000; g_stub.contract.op_ma = g_stub.contract.max_ma = 2000;
        uint32_t t = 20000;
        g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;
        ui.tick(t);
        show(ui, 2, t);                       // Sink tab
        CHECK_EQ(cp(ui).result_rows(), 6);    // ID, Request, State, Pwr, USB, Caps
        CHECK(row_value_is(3, "18W"));
        CHECK(!row_value_is(3, "up to 15W"));
        g_stub.caps = {}; g_stub.contract = {};
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);   // every Pwr row above fit the 19-cell value column whole
#endif
}

// ---- every row fits the 19-cell value column, worst case on every tab (test_report fails on any cut) ----

static void test_worst_case_rows_fit() {
    Ui &ui = fresh_ui();
    make_inline(ui, 30000);
    g_stub.pm_online = true;
    // A charger with the full 11 PDOs, a PPS last, and a sink that asked for it at its most digits.
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 11;
    for (int i = 0; i < 10; i++) g_stub.caps.pdos[i] = {pd::PdoType::Fixed, uint16_t(5000 + 1000 * i), uint16_t(5000 + 1000 * i), 3000, 0, uint32_t(15000 + 3000 * i)};
    g_stub.caps.pdos[10] = {pd::PdoType::Pps, 3300, 21120, 3250, 0, 68640};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // without these the Source and Sink tabs read "No PD"
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 11; g_stub.contract.mv = 21120; g_stub.contract.op_ma = 3250; g_stub.contract.max_ma = 3250;
    g_stub.contract.flags = pd::kRdoFGiveBack | pd::kRdoFMismatch | pd::kRdoFUsbComm | pd::kRdoFNoSuspend | pd::kRdoFEpr;
    // The widest real vendor name (14 characters, in capitals) on every side, an active TB cable that needs VCONN, a 5 G device with DP.
    set_id(g_stub.vdm, 0x0456, 0x0000, "ANALOG DEVICES");
    set_id(g_stub.sink_vdm, 0x0456, 0x0000, "ANALOG DEVICES");
    g_stub.vdm.num_svids = 3; g_stub.vdm.svids[0] = 0x2717; g_stub.vdm.svids[1] = 0x22D9; g_stub.vdm.svids[2] = 0x1D45;
    g_stub.sink_vdm = g_stub.vdm;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.is_active = true; em.vid = 0x2B01; em.pid = 0x0000; em.vendor_str = "ANALOG DEVICES";
    em.speed_str = "USB 3.2 Gen2 (10G)"; em.latency_str = "50-60 ns (~6 m)";
    em.max_current_a = 5; em.max_voltage_v = 50; em.max_power_w = 250; em.epr_capable = true;
    em.vdo2_valid = true; em.usb_lanes = 2; em.usb4_supported = true; em.vconn_required = true; em.type_c_plug = true;
    g_stub.cable_tb = true;
    g_stub.cable_ans = emk_variant::answered_from(2, 1);   // "B, PD3, SVDM 1.0": the ninth row (VCONN required) of the Cable tab
    g_stub.ul.family = usblink::Family::Usb32; g_stub.ul.mbps = 5000; g_stub.ul.dp = true;
    g_stub.ul.conf = usblink::Confidence::Negotiated;
    uint32_t t = 31000;
    ui.tick(t);
    show(ui, 0, t); show(ui, 1, t); show(ui, 2, t);
    // The longest name a table row can take (16 characters) must still draw inside every band.
    set_id(g_stub.vdm, 0x2B01, 0x0000, "SIXTEEN CHARS OK");
    set_id(g_stub.sink_vdm, 0x2B01, 0x0000, "SIXTEEN CHARS OK");
    em.vendor_str = "SIXTEEN CHARS OK";
    show(ui, 0, t); show(ui, 1, t); show(ui, 2, t);
    // The thin-cable case: a 3 A cable under a 100 W offer, sink unknown, draws nothing yet.
    em.max_current_a = 3; em.max_power_w = 60; em.vconn_required = false;
    g_stub.contract = {};
    g_stub.ul.mbps = 10000;
    show(ui, 1, t); show(ui, 2, t);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.vdm = {}; g_stub.sink_vdm = {}; g_stub.ul = {}; g_stub.cable_tb = false; g_stub.cable_ans = {};
}

// The Cable tab's last row names how the cable answered the read, in the short form with commas (the font has no
// middle dot): "B, PD3, SVDM 1.0" for the Baseus cable, "A, PD3, SVDM 2.0" for the CUKTECH one. No answer (a clone,
// an older reading) = no row.
static void test_cable_tab_answered_row() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100;
    uint32_t t = 51000;
    ui.tick(t);
    show(ui, 1, t);
    const int rows_without = cp(ui).result_rows();   // ID, Speed, Current, Voltage, EPR, Type, Length
    CHECK_EQ(rows_without, 7);
    g_stub.cable_ans = emk_variant::answered_from(2, 1); g_stub.cable_seq++;
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), rows_without + 1);
    auto tick_paint = [&]() { for (int i = 0; i < 12; i++) ui.tick(t += 100); while (ui.painting()) ui.tick(t += 2); };
    // Scroll down to see the 8th fact row (Answered) on the 7-row viewport.
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);   // unfocus action row -> first_ = 0
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);    // scroll down 6 rows -> row 7 at slot 1
    tick_paint();
    CHECK(row_value_is(7 - cp(ui).window_first(), "B, PD3, SVDM 1.0", kDim));
    g_stub.cable_ans = emk_variant::answered_from(1, 0); g_stub.cable_seq++;
    tick_paint();
    CHECK(row_value_is(7 - cp(ui).window_first(), "A, PD3, SVDM 2.0", kDim));
    g_stub.cable_ans = emk_variant::answered_from(1, 2); g_stub.cable_seq++;
    tick_paint();
    CHECK(row_value_is(7 - cp(ui).window_first(), "A, PD2, SVDM 1.0", kDim));
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.cable_ans = {};
}

// The Cable tab after a full read: an active, optical Thunderbolt cable with every SVID answered, and a SOP'' plug. The
// list is longer than the window, so the walk scrolls to the end; every row painted must fit (test_report fails on a cut).
static void test_cable_full_rows() {
    Ui &ui = fresh_ui();
    make_inline(ui, 52000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.is_active = true; em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 3.2 Gen2 (10G)";
    em.latency_str = "<10 ns (~1 m)"; em.max_current_a = 5; em.max_voltage_v = 50; em.max_power_w = 250; em.epr_capable = true;
    em.vdo_version = 3; em.vdo2_valid = true; em.usb_lanes = 2; em.usb_gen2 = true; em.usb4_supported = true;
    em.optical_isolated = true; em.type_c_plug = true;
    em.max_temp_c = 70; em.shutdown_temp_c = 85; em.u3_power = 3;
    em.raw_vdos[5] = 70u << 24 | 85u << 16 | 3u << 12 | 1u << 10 | 1u << 9 | 2u << 6 | 1u << 1;   // optical retimer, 2 hubs
    cable_full::Full &f = g_stub.cable_full;
    f.valid = true;
    f.p1.svids_ack = true; f.p1.nsvid = 4; f.p1.mode_ack = 0xF;
    f.p1.svid = {0x8087, 0xFF01, 0xFF02, 0x1D45};
    f.p1.mode[0] = 3u << 16 | 1u << 19 | 1u << 21 | 1u << 22 | 1u << 23 | 1u << 25 | 1u;   // 10/20G, rounded, optical, retimer, uni
    f.p1.mode[1] = 3u << 2 | 2u << 28 | 0x3Fu << 8;                                        // UHBR20, re-driver, pins A..F
    f.p1.mode[2] = 0x0000AB12u; f.p1.mode[3] = 0xFFFFFFFFu;
    f.id2_ack = true; f.id2_n = 5; f.id2[0] = 0x2E99; f.id2[2] = 0x1234u << 16;
    f.p2.svids_ack = true; f.p2.nsvid = 2; f.p2.mode_ack = 0x3; f.p2.svid = {0xFF02, 0x1D45, 0, 0};
    f.p2.mode[0] = 0x0000AB12u; f.p2.mode[1] = 0xFFFFFFFFu;
    g_stub.cable_seq++;
    uint32_t t = 53000;
    ui.tick(t);
    show(ui, 1, t);
    // ID, Speed, Current, Voltage, EPR, Type, Length (7), Temp, U3 pwr, Build, USB, Lanes (12), SVIDs, TBT3, TBT ext, DP,
    // DP pins (17), Plug 2, SVIDs 2 (19); undecoded mode words and SVID numbers are the shell's (k2_remote emarker)
    CHECK_EQ(cp(ui).result_rows(), 19);
    static const char *const want[] = {"max 70C off 85C", "0.5-1mW", "Optical retimer iso", "USB2 USB3 USB4", "2 lanes Gen2+ hub 2",
                                       "INTEL/TB +3", "10/20G active rnd", "optical retimer uni", "UHBR20 redriver",
                                       "A B C D E F", "2E99:1234", "2 unnamed"};
    bool seen[sizeof want / sizeof *want] = {};
    auto look = [&]() {
        for (std::size_t k = 0; k < sizeof want / sizeof *want; k++)
            for (int i = 0; i < 9; i++)
                if (row_value_is(i, want[k])) seen[k] = true;
    };
    auto tick_paint = [&]() { for (int i = 0; i < 12; i++) ui.tick(t += 100); while (ui.painting()) ui.tick(t += 2); };
    auto dump = [&](int n) {   // K2_DUMP: the windows as panel files (tools/panel2png.py)
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cable_full_%02d.panel", dir, n);
            if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
        }
    };
    look();
    dump(0);
    for (int p = 0, last = -1; p < 40 && cp(ui).window_first() != last; p++) {   // one row per press
        last = cp(ui).window_first();
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        tick_paint();
        look();
        if (p % 8 == 7) dump(1 + p / 8);
    }
    dump(9);
    for (std::size_t k = 0; k < sizeof want / sizeof *want; k++) {
        if (!seen[k]) std::printf("not seen: %s\n", want[k]);
        CHECK(seen[k]);
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.cable_full = {};
}

// The remote's held EPR list (Remote::debug_epr_info) is the one the Offers page shows after the live list is gone:
// an SPR-mode EPR list held as words, or a run's EPR caps.
static void test_held_epr_list_outlives_the_live_one() {
    Ui &ui = fresh_ui();
    make_inline(ui, 56000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0A81912Cu, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0x000641F4u, 100000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    std::array<uint32_t, 11> out{};
    uint32_t t = 57000;
    ui.tick(t);
    show(ui, 0, t);
    CHECK_EQ(held::held_epr(out), 0u);                 // no EPR list heard: nothing
    g_stub.epr_info_caps = g_stub.caps;                // the SPR-mode answer: 2 SPR words, padding, EPR 28 V at 8
    g_stub.epr_info_caps.num_pdos = 8; g_stub.epr_info_caps.epr = true;
    for (int k = 2; k < 7; k++) g_stub.epr_info_caps.pdos[k] = {};
    g_stub.epr_info_caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0x0008C1F4u, 140000};
    show(ui, 0, t);
    g_stub.epr_info_caps = {};                         // the run's re-attach clears it
    show(ui, 0, t);
    CHECK_EQ(held::held_epr(out), 8u);
    CHECK_EQ(out[7], 0x0008C1F4u);
    CHECK_EQ(out[0], 0x0A81912Cu);
    g_stub.caps = {}; g_stub.epr_info_caps = {};
    g_stub.pm.vbus_mv = 0;
    held::reset();
}

// The Charger tab keeps the offers after the charger goes quiet (VBUS off, Rd dropped), and follows another list, of less power or
// more, after 800 ms.
static void test_charger_tab_keeps_the_offers() {
    Ui &ui = fresh_ui();
    make_inline(ui, 56000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    uint32_t t = 57000;
    ui.tick(t);
    show(ui, 0, t);
    const int rows = cp(ui).result_rows();
    CHECK(rows >= 3);
    CHECK_EQ(held::shown_caps().num_pdos, 3);
    const pd::SourceCaps three = g_stub.caps;
    g_stub.caps = {};                                  // the driver's list is gone: the charger sleeps
    g_stub.pm.vbus_mv = 0;
    show(ui, 0, t);
    CHECK_EQ(cp(ui).result_rows(), rows);              // the same rows, not the empty band
    g_stub.caps = three;                               // the same offers again, a new message
    g_stub.caps.raw_header = 0x1381; g_stub.caps.rx_count += 2;
    g_stub.pm.vbus_mv = 5000;
    show(ui, 0, t);
    CHECK_EQ(cp(ui).result_rows(), rows);
    g_stub.caps.num_pdos = 2;                          // lower power (27 W < 55 W)
    g_stub.caps.raw_header = 0x1581; g_stub.caps.rx_count++;
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().num_pdos, 2);
    g_stub.caps = three;                               // higher power (100 W > 55 W)
    g_stub.caps.num_pdos = 4;
    g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.raw_header = 0x1781; g_stub.caps.rx_count++;
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().num_pdos, 4);
    g_stub.caps = {};
    g_stub.pm.vbus_mv = 0;
    show(ui, 0, t);
    CHECK(held::showing_held());
    CHECK_EQ(held::shown_caps().num_pdos, 4);          // the new list is held now
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.caps = {};
}

// A source that answers the sink's vendor chain with another list, one of less power: that list is what it offers now.
static void test_charger_tab_shows_the_list_after_the_vendor_chain() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    const uint32_t before[] = {0x0A01912Cu, 0x0006412Cu, 0xC9A45A3Cu};   // 5 V, 20 V 3 A, PPS 4.5-21 V 3 A (63 W)
    const uint32_t after[] = {0x0A01912Cu, 0x0006412Cu, 0xC9902D37u};    // PPS 4.5-20 V 2.75 A (55 W)
    const auto offer = [](const uint32_t (&raw)[3]) {
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
        for (std::size_t i = 0; i < 3; i++) g_stub.caps.pdos[i] = pd::decode_pdo(raw[i]);
    };
    offer(before);
    g_stub.pd_seen_attach = true;
    uint32_t t = 57000;
    ui.tick(t);
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().pdos[2].raw, before[2]);
    // The sink's record of its chain (test_pd_sink_xiaomi drives the sink to it): no other list yet.
    for (std::size_t i = 0; i < 3; i++) g_stub.xm.opened[i] = before[i];
    g_stub.xm.n_opened = 3;
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().pdos[2].raw, before[2]);
    offer(after);
    g_stub.xm.relisted = true;
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().pdos[2].raw, after[2]);
    g_stub.caps.num_pdos = 2;                            // and a later, smaller one
    g_stub.caps.pdos[1] = pd::decode_pdo(0x0004B12Cu);   // 15 V 3 A
    show(ui, 0, t);
    CHECK_EQ(held::shown_caps().num_pdos, 2);
    g_stub.caps = {};
    g_stub.xm = {};
}

// The Charger and Cable pages with nothing held, as a charger waits on the line and as nothing is plugged: all four rotations
// (K2_DUMP writes the panels).
static void test_empty_pages_say_what_fills_them() {
    const struct { const char *name; int cc1, cc2; } scenes[] = {{"idle", 0, 0}, {"waiting", 3300, 3300}};
    for (const auto &sc : scenes)
        for (uint8_t rot = 0; rot < rotations(); rot++) {
            Ui &ui = fresh_ui();
            ui.set_rotation(rot, g_stub.ms);
            set_cc(sc.cc1, sc.cc2);
            uint32_t t = 13000;
            for (int i = 0; i < 12; i++) ui.tick(t += 100);
            for (uint8_t tab = 0; tab < 2; tab++) {
                show(ui, tab, t);
                CHECK_EQ(cp(ui).result_rows(), 0);                          // the identity block alone, no fact rows
                if (const char *dir = std::getenv("K2_DUMP")) {
                    char path[4096];
                    std::snprintf(path, sizeof path, "%s/k2_empty_%s_%s_rot%u.panel", dir, sc.name, tab ? "cable" : "charger", unsigned(rot));
                    if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
                }
            }
#ifdef K2_TRUNC_LOG
            CHECK_EQ(k2::trunc::failures(), 0);
#endif
        }
}

// A read cable stays on the Cable tab after the driver forgets it (detach, a read starting), in full colour, until a read
// returns a different cable; the same cable read again without SVIDs keeps the SVIDs it had.
static void test_cable_tab_keeps_a_read_cable() {
    Ui &ui = fresh_ui();
    make_inline(ui, 54000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100; em.raw_vdos[3] = 0x11;
    cable_full::Full &f = g_stub.cable_full;
    f.valid = true; f.p1.svids_ack = true; f.p1.nsvid = 1; f.p1.svid[0] = 0xFF01;
    uint32_t t = 55000;
    ui.tick(t);
    show(ui, 1, t);
    const int with_svids = cp(ui).result_rows();
    CHECK(with_svids > 7);
    CHECK(row_value_is(1, "2.0"));
    g_stub.em = {}; g_stub.cable_full = {}; g_stub.cable_ans = {}; g_stub.cable_seq++;   // unplugged: the driver's copy is gone
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), with_svids);
    CHECK(row_value_is(1, "2.0"));                    // not dimmed
    em.valid = true; em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100; em.raw_vdos[3] = 0x11;
    g_stub.cable_seq++;                               // the same cable read again: identity only
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), with_svids);
    em.raw_vdos[3] = 0x12;                            // another cable: the old SVIDs are not its own
    g_stub.cable_seq++;
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), 7);
    g_stub.em = {}; g_stub.cable_seq++;
    show(ui, 1, t);
    CHECK_EQ(cp(ui).result_rows(), 7);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.cable_full = {};
}

// ---- a live link repaints the rows that changed, not the whole tab ----

// A PPS phone behind the K2 re-requests every second or two (volts and amps move by a step): the Request and Pwr rows
// change, the rest of the tab must not be touched.
static void test_live_request_repaints_only_its_rows() {
    Ui &ui = fresh_ui();
    make_inline(ui, 40000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // caps + a sink Request: the verdict is Present
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 3; g_stub.contract.mv = 8880; g_stub.contract.op_ma = 2050; g_stub.contract.max_ma = 2050;
    uint32_t t = 41000;
    ui.tick(t);
    for (uint8_t tab = 0; tab < 3; tab++) {
        show(ui, tab, t);
        // A steady link repaints nothing.
        const unsigned still0 = g_lcd_pixels;
        for (int i = 0; i < 10; i++) ui.tick(t += 100);
        CHECK_EQ(int(g_lcd_pixels - still0), 0);
        // The sink steps its request: only the changed rows repaint, well under the 45 k px of the body.
        g_stub.contract.mv += 60; g_stub.contract.op_ma += 50; g_stub.contract.max_ma += 50;
        const unsigned px0 = g_lcd_pixels;
        for (int i = 0; i < 10; i++) ui.tick(t += 100);
        const unsigned moved = g_lcd_pixels - px0;
        std::printf("[live-request] tab %d: %u px for one request step\n", tab, moved);
        CHECK(moved < 20000);   // identity block + changed row, well under a full repaint
        // What is on the panel equals a whole-body repaint of the same data.
        const auto partial = frame();
        const auto full = show(ui, tab, t);
        CHECK(partial == full);
    }
    // A tab change repaints the whole body.
    const unsigned p0 = g_lcd_pixels;
    show(ui, 0, t);
    CHECK(g_lcd_pixels - p0 > 30000);
    g_stub.contract = {};
}

// Refresh goes through the rescan module (a live contract asks for the caps instead of cycling CC; the cycle and its marker are the
// module's business, tests/test_rescan_bridge.cpp), and a refused one (a negotiation in flight) is said on the page.
static void test_refresh_goes_through_the_rescan_module() {
    Ui &ui = fresh_ui();
    ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), 20000);
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 9000; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 9000;   // a charger that is up: no Rd wake
    for (int i = 0; i < 3; i++) ui.tick(20010 + 20u * i);
    g_stub.rescan_result = rescan::Result::Asked;
    CHECK_EQ(ui.run_action(Action::PdRescan, 20100), true);
    CHECK_EQ(g_stub.rescan_requests, 1);
    CHECK_EQ(g_stub.rescans, 0);                 // no CC cycle behind a Get_Source_Cap
    g_stub.rescan_result = rescan::Result::Cycled;
    CHECK_EQ(ui.run_action(Action::PdRescan, 20200), true);
    CHECK_EQ(g_stub.rescan_requests, 2);
    g_stub.rescan_result = rescan::Result::Busy;
    CHECK_EQ(ui.run_action(Action::PdRescan, 20300), false);   // a negotiation in flight: nothing happened, ask again
    CHECK_EQ(g_stub.rescan_requests, 3);
}

// A source that holds VBUS off (standby signature on the open line, no Rd of ours): the Charger overview wakes it once.
static void asleep_port(Ui &ui) {
    g_stub.pm.vbus_mv = 0;
    set_cc(3300, 0);
    g_stub.open_cc_mv[0] = 2950;
    g_stub.rescan_result = rescan::Result::Cycled;
    (void)ui;
}

// A power bank on the top port that idles dark (2026-11-23, Baseus 100 W): VBUS 0, CC1 8 mV, CC2 1.55 V steady. No standby
// signature (the empty port's own CC2 bias net reads 1.64-1.71 V, so no level tells the two apart): the wake still goes.
static void bank_port(Ui &ui) {
    g_stub.pm.vbus_mv = 0;
    set_cc(8, 1550);
    g_stub.rescan_result = rescan::Result::Cycled;
    (void)ui;
}

// The Who's attached overview on its Charger tab, the way the ring opens it (the page aliases open the Charger page itself).
static uint32_t open_overview(Ui &ui, uint32_t t) {
    ui.open_place(bench::Place::Charger, t);
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    return t;
}

static uint32_t run_ticks(Ui &ui, uint32_t t, int n) {
    for (int i = 0; i < n; i++) ui.tick(t += 100);
    return t;
}

// One wake ask, whichever path made it: a dark port with no contract presents Rd (reread_start), anything else is the Refresh's rescan.
static int wake_asks() { return g_stub.rescan_requests + g_stub.reread_starts; }

// The hand-back's replug hint (k2/core/handback.hpp): the Sink slice's second line appears with the flag and goes with it,
// without a cut (every UI test fails on a truncation), and showing it sends nothing.
static void test_replug_hint_on_the_sink_slice() {
    Ui &ui = fresh_ui();
    set_cc(3300, 3300);
    make_inline(ui, 20000);
    g_stub.pm.vbus_mv = 5000;                                    // the far sink on Type-C current after the hand-back
    uint32_t t = open_overview(ui, 20400);                       // the Who's attached overview: its Sink slice
    CHECK_EQ(int(cp(ui).view()), int(ConnectionPage::View::Overview));
    std::vector<uint16_t> before(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
    const int base = acts();
    ui.set_replug_hint(true);
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    CHECK_EQ(std::equal(before.begin(), before.end(), g_panel), false);   // the hint line painted
    ui.set_replug_hint(false);
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    CHECK_EQ(std::equal(before.begin(), before.end(), g_panel), true);    // and gone again
    CHECK_EQ(acts(), base);
}

static void settle(Ui &ui, uint32_t &t);

// After `pd detach` the overview says so and opening it does nothing; Reset & re-read (a key press) attaches.
static void test_reset_link_attaches_after_pd_detach() {
    Ui &ui = fresh_ui();
    bank_port(ui);
    g_stub.cmd_detached = true;
    static std::string drawn;
    drawn.clear();
    trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
        drawn += text;
        drawn += '\n';
    });
    uint32_t t = open_overview(ui, 20000);
    trunc::set_text_hook(nullptr);
    dump_panel("k2_link_detached");
    CHECK_COND(drawn.find("Detached by USB") != std::string::npos);
    CHECK_COND(drawn.find("Use Reset & re-read") != std::string::npos);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(wake_asks(), 0);
    ui.open_connection(conn::Tab::Source, t += 100);
    settle(ui, t);
    CHECK_EQ(int(cp(ui).item(cp(ui).action_row()).act), int(conn::Act::ResetLink));
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(g_stub.unit_attaches, 1);
    CHECK_EQ(g_stub.cmd_detached, false);
    CHECK_EQ(wake_asks(), 0);
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Waking charger");
}

static void attach_charger(Ui &ui, uint32_t &t);

// The K2's own contract above 5 V with nothing else connected is no second device (hardware 2026-12-23: "Live draw" at 9 V PPS,
// 0.00 A, host powered). Another device only on certain evidence: with no contract of the K2's own the same VBUS still reads live.
static void test_own_contract_is_no_sink_on_the_slice() {
    for (const bool own : {true, false}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        attach_charger(ui, t);
        g_stub.self_powered = false;
        g_stub.sink = {};
        if (own) { g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 2; g_stub.sink.mv = 9000; g_stub.sink.ma = 1000; }
        static std::string drawn;
        drawn.clear();
        trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
            drawn += text;
            drawn += '\n';
        });
        (void)open_overview(ui, t);
        trunc::set_text_hook(nullptr);
        CHECK_COND((drawn.find("Live draw") != std::string::npos) != own);
        CHECK_COND((drawn.find("No sink") != std::string::npos) == own);
        int bars = 0;   // the live bar on the K2's own offer too
        for (int y = sec_y(0) + kit::kSecHeadH + 7; y < sec_rows_end(0); y += kit::kSecRowH)
            bars += g_panel[y * LCD_WIDTH + kOppRailThickness + kit::kSecLiveX] == kInk;
        CHECK_EQ(bars, int(own));
        g_stub.sink = {};
    }
}

static void test_auto_wake_once_on_the_charger_overview() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    uint32_t t = open_overview(ui, 20000);
    CHECK_EQ(int(cp(ui).view()), int(ConnectionPage::View::Overview));
    CHECK_EQ(wake_asks(), 1);                        // the Refresh path, by itself
    CHECK_EQ(g_stub.survey_link_resets, 1);
    g_stub.pm.vbus_mv = 5000;                                   // our own cycle lit the rail for a blip ...
    t = run_ticks(ui, t, 10);
    g_stub.pm.vbus_mv = 0;                                      // ... and it fell asleep again: still the same episode
    t = run_ticks(ui, t, 100);                                  // 10 s of a charger that stays silent: no second try
    CHECK_EQ(wake_asks(), 1);
    t = run_ticks(ui, t, 60);
    g_stub.pm.vbus_mv = 5000;                                   // the rail came up after the try: the wake worked ...
    t = run_ticks(ui, t, 10);
    g_stub.pm.vbus_mv = 0;                                      // ... and the woken attach is released ~30 s later, the port dark again
    t = run_ticks(ui, t, 600);
    CHECK_EQ(wake_asks(), 1);                                   // no wake / read / release loop: the page is done until reopened
    ui.goto_page(uint8_t(Page::Home), t += 100);
    t = open_overview(ui, t += 100);
    t = run_ticks(ui, t, 10);
    CHECK_EQ(wake_asks(), 2);                                   // a reopened page (or Refresh) tries again
}

// A page opened on a sleeping port waits out the 600 ms sense hold, then says what it does.
static void test_auto_wake_settles_then_toasts() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    uint32_t t = 20000;
    ui.open_place(bench::Place::Charger, t);
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(wake_asks(), 0);
    for (int i = 0; i < 8 && wake_asks() == 0; i++) ui.tick(t += 100);
    CHECK_EQ(wake_asks(), 1);
    CHECK(ui.context().toast.active(t));
    CHECK_STR(ui.context().toast.view().data(), "Waking charger");
}

// The direct-plug line fallback moves our Rd on its own: no second wake over it.
static void test_auto_wake_waits_for_the_line_trial() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    g_stub.trial_live = true;
    g_stub.trial_line = 1;
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 30);
    CHECK_EQ(wake_asks(), 0);
    g_stub.trial_live = false;
    t = run_ticks(ui, t, 5);
    CHECK_EQ(wake_asks(), 1);
}

// pattern vbus-cut-rp-stays: the charger cut VBUS and kept its Rp, the driver holds our Rd on the line. A wake's Rd cycle would
// restart the charger and cut its other port with it (NOVOO C2, 2026-12-16): the overview never wakes over the hold.
static void test_auto_wake_never_over_a_vbus_cut_hold() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    g_stub.trial_cut = 1;
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 60);
    CHECK_EQ(wake_asks(), 0);
    g_stub.trial_cut = 0;                                       // the port is up again or the Rp left: the normal rules
    t = run_ticks(ui, t, 10);
    CHECK_EQ(wake_asks(), 1);
}

static void test_auto_wake_not_on_other_tabs_or_views() {
    {
        Ui &ui = fresh_ui();
        asleep_port(ui);
        open_and_settle(ui, kConnTabAlias + 1, 20000);          // the Cable tab's fact sheet
        CHECK_EQ(wake_asks(), 0);
        open_and_settle(ui, kConnTabAlias, 22000);              // the Charger's fact sheet (Spec view)
        CHECK_EQ(wake_asks(), 0);
    }
    {
        Ui &ui = fresh_ui();
        asleep_port(ui);
        g_stub.ra_on = true;                                    // blocked while the page opens, so nothing fires yet
        uint32_t t = open_overview(ui, 20000);
        CHECK_EQ(wake_asks(), 0);
        for (int i = 0; i < 4 && cp(ui).view() == ConnectionPage::View::Overview; i++) ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK(cp(ui).view() != ConnectionPage::View::Overview);
        g_stub.ra_on = false;
        run_ticks(ui, t, 20);
        CHECK_EQ(wake_asks(), 0);                    // Spec / Actions: no wake behind the user's back
    }
}

static void test_auto_wake_honours_the_auto_read_block() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    g_stub.ra_on = true;
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 50);
    CHECK_EQ(wake_asks(), 0);
    g_stub.ra_on = false;                                       // the block clears: not tried yet, so it goes once
    t = run_ticks(ui, t, 5);
    CHECK_EQ(wake_asks(), 1);
}

static void attach_charger(Ui &ui, uint32_t &t);

// HW 2026-12-03 (Baseus 140W, 1.3.0-811): the charger was read, then its woken attach was released (VBUS 0): the page shows the
// held list as LAST. Those held offers are not the port's sense: a reopened overview still wakes the dark port.
static void test_auto_wake_over_held_offers() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    t = open_overview(ui, t);
    g_stub.caps.valid = false;                                  // the attach is released: the port goes dark
    g_stub.sink.state = pd::SinkState::Idle;
    asleep_port(ui);
    t = run_ticks(ui, t, 20);
    CHECK(held::showing_held());
    ui.goto_page(uint8_t(Page::Home), t += 100);
    const int before = wake_asks();
    t = open_overview(ui, t += 100);
    t = run_ticks(ui, t, 10);
    CHECK_EQ(wake_asks(), before + 1);
}

// The same with the page left open: the charger is unplugged and plugged back in (dark, waiting Rp). The held list is no
// port sense, so the replug is an attach edge and the open page wakes it once more.
static void test_auto_wake_replug_under_held_offers() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    t = open_overview(ui, t);
    g_stub.caps.valid = false;
    g_stub.sink.state = pd::SinkState::Idle;
    asleep_port(ui);
    t = run_ticks(ui, t, 100);                                  // the woken attach released; any wake of this episode is spent
    CHECK(held::showing_held());
    const int before = wake_asks();
    t = run_ticks(ui, t, 50);
    CHECK_EQ(wake_asks(), before);                              // no loop
    set_cc(0, 0);                                               // unplugged
    g_stub.open_cc_mv[0] = -1;
    t = run_ticks(ui, t, 30);
    asleep_port(ui);                                            // plugged back in, dark
    t = run_ticks(ui, t, 60);
    CHECK_EQ(wake_asks(), before + 1);
}

// HW 2026-12-03 (1.3.0-817, Baseus 140W, replug with the overview open): the direct-plug line trial put our Rd on the new
// attach for ~4 s, got no VBUS and let go; the trial counted as our own wake, so the replug edge was swallowed and the page
// never woke the charger. A trial that ends on a dark port leaves the replug to the overview's wake.
static void test_auto_wake_after_a_failed_line_trial() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    t = open_overview(ui, t);
    g_stub.caps.valid = false;
    g_stub.sink.state = pd::SinkState::Idle;
    asleep_port(ui);
    t = run_ticks(ui, t, 100);
    const int before = wake_asks();
    set_cc(0, 0);                                               // unplugged
    g_stub.open_cc_mv[0] = -1;
    t = run_ticks(ui, t, 30);
    asleep_port(ui);                                            // plugged back in: the line trial takes it first
    g_stub.trial_live = true;
    g_stub.trial_line = 2;
    t = run_ticks(ui, t, 40);
    CHECK_EQ(wake_asks(), before);                              // never over the trial
    g_stub.trial_live = false;                                  // no VBUS: the trial lets go
    g_stub.trial_line = 0;
    t = run_ticks(ui, t, 60);
    CHECK_EQ(wake_asks(), before + 1);
}

// A spoof armed (the user's pick, kept across boots): the overview's wake presents it (Ra + gap + re-attach), never a plain Rd
// the charger reads no cable on. A spoof armed with no identity row to present stays blocked.
static void test_auto_wake_presents_the_armed_spoof() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    const emrec::Record rec = emrec::builtin_cable(1);
    emk_spoof::arm(rec, {});
    g_stub.eekeep_user = {ctcable::Kind::Builtin, 1};   // the boot re-armed it
    const int gaps = g_stub.gap_begins, before = wake_asks();
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 5);
    CHECK_EQ(g_stub.gap_begins, gaps + 1);                     // presented: the Rd-off gap with the Ra up
    CHECK(ui.present_active());
    CHECK_EQ(wake_asks(), before);                              // no plain wake beside it
    while (ui.present_active() && t < 60000) ui.tick(t += 100);
    emk_spoof::disarm();
    g_stub.eekeep_user = {};
    g_stub.ra_on = false;
}

static void test_auto_wake_needs_the_live_facts_too() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    g_stub.ra_on = true;
    uint32_t t = open_overview(ui, 20000);
    CHECK_EQ(wake_asks(), 0);
    g_stub.ra_on = false;                                       // the block clears on the tick the line is no longer asleep:
    g_stub.pm.vbus_mv = 5000;                                   // the debounced sense still says asleep for 600 ms
    ui.tick(t += 100);
    CHECK_EQ(wake_asks(), 0);
}

// Wake anything connected: a dark port with no inline / sink evidence gets one wake per episode, whatever its CC lines read.
static void test_wake_any_bank_idle_port_wakes_once() {
    Ui &ui = fresh_ui();
    bank_port(ui);
    uint32_t t = open_overview(ui, 20000);
    CHECK_EQ(wake_asks(), 1);
    CHECK_EQ(g_stub.survey_link_resets, 1);
    CHECK_STR(ui.context().toast.view().data(), "Waking charger");
    t = run_ticks(ui, t, 300);                                  // 30 s of a bank that stays silent: no second try, no loop
    CHECK_EQ(wake_asks(), 1);
    CHECK_EQ(int(conn::classify_port_sense(cp(ui).facts())), int(conn::PortSense::NoCharger));   // the fallback view is unchanged
    CHECK_EQ(int(cp(ui).view()), int(ConnectionPage::View::Overview));
}

// An empty port is the same fixture: one attempt, then the plain "No charger" view.
static void test_wake_any_empty_port_one_attempt() {
    Ui &ui = fresh_ui();
    g_stub.rescan_result = rescan::Result::Cycled;
    set_cc(8, 1690);
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 200);
    CHECK_EQ(wake_asks(), 1);
}

static void test_wake_any_never_inline_or_blocked() {
    {
        Ui &ui = fresh_ui();
        make_inline(ui, 20000);                                 // a load behind the K2
        g_stub.rescan_result = rescan::Result::Cycled;
        uint32_t t = open_overview(ui, 20500);
        run_ticks(ui, t, 50);
        CHECK_EQ(wake_asks(), 0);
    }
    {
        Ui &ui = fresh_ui();
        bank_port(ui);
        g_stub.ra_on = true;                                    // a tool owns the port
        uint32_t t = open_overview(ui, 20000);
        run_ticks(ui, t, 50);
        CHECK_EQ(wake_asks(), 0);
    }
    {
        Ui &ui = fresh_ui();
        bank_port(ui);
        g_stub.sink_seen.valid = true;                          // a sink's Sink_Capabilities was decoded on CC
        uint32_t t = open_overview(ui, 20000);
        run_ticks(ui, t, 50);
        CHECK_EQ(wake_asks(), 0);
    }
    {
        Ui &ui = fresh_ui();
        bank_port(ui);
        g_stub.idle_wake = true;                                // Wake sleeping port is already holding an Rd
        g_stub.idle_wake_hold = 2;
        uint32_t t = open_overview(ui, 20000);
        run_ticks(ui, t, 50);
        CHECK_EQ(wake_asks(), 0);
    }
}

// The Baseus 100 W bank idles as a dual-role port (2026-11-23: VBUS ~0, CC1 ~2.0 V / CC2 ~2.7 V toggling). Our Rd makes it
// source, which is the point: one wake through the Rd path, never the CC cycle that cannot wake it.
static uint32_t drp_ticks(Ui &ui, uint32_t t, int n) {
    for (int i = 0; i < n; i++) {
        t += 100;
        if ((t / 100) % 2 == 0) set_cc(2000, 2700); else set_cc(0, 0);
        ui.tick(t);
    }
    return t;
}

// A DualRolePort (phone/laptop/bank toggling Rp) is NOT auto-woken when opening Link -> Charger so phones aren't
// forced into OTG reverse-charging; explicit Charger -> Reset & re-read still wakes it via Rd.
static void test_wake_any_dual_role_bank_wakes_once() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.rescan_result = rescan::Result::Cycled;
    uint32_t t = drp_ticks(ui, 12000, 15);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
    ui.open_place(bench::Place::Charger, t);
    t = drp_ticks(ui, t, 12);
    CHECK_EQ(g_stub.reread_starts, 0);
    CHECK_EQ(wake_asks(), 0);
    t = drp_ticks(ui, t, 40);
    CHECK_EQ(wake_asks(), 0);
    CHECK_EQ(int(ui.link_reset(false, t += 100)), int(Ui::LinkResetResult::Cycled));
    CHECK_EQ(g_stub.reread_starts, 1);
    CHECK_EQ(g_stub.survey_link_resets, 1);
    CHECK_EQ(g_stub.rescan_requests, 0);
}

// Nothing plugged in, CC2 floating at 3.3 V (hardware 2026-12-08): the scan's Rd probe found it floating, so it is no waiting
// charger (the Source tab, the bar and the remote state read this verdict).
static void test_a_floating_cc_line_is_no_waiting_charger() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.rescan_result = rescan::Result::Cycled;
    g_stub.floating_cc = 2;
    set_cc(6, 3285);
    uint32_t t = run_ticks(ui, 12000, 10);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::NoSource));
    t = run_ticks(ui, t, 30);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::NoSource));
    (void)t;
    g_stub.floating_cc = 0;
}

// A charger idling with its Rp at standby level and VBUS off (a Xiaomi-ID'd brick reads charger-waiting) is woken the same way.
static void test_wake_any_charger_waiting_wakes_once() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.rescan_result = rescan::Result::Cycled;
    set_cc(3300, 8);                                            // steady Rp, no standby signature on the open reading
    uint32_t t = run_ticks(ui, 12000, 10);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::ChargerWaiting));
    t = open_overview(ui, t);
    CHECK_EQ(g_stub.reread_starts, 1);
    CHECK_EQ(g_stub.rescan_requests, 0);
    t = run_ticks(ui, t, 100);
    CHECK_EQ(wake_asks(), 1);
}

// A real replug inside the old 15 s gap re-arms the wake: a waiting charger is pulled (the port reads its empty bias net) and plugged back.
static void test_wake_any_replug_rearms() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.rescan_result = rescan::Result::Cycled;
    set_cc(3300, 8);
    uint32_t t = run_ticks(ui, 12000, 15);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::ChargerWaiting));
    ui.open_place(bench::Place::Charger, t);
    t = run_ticks(ui, t, 40);                                   // the try, then 4 s of a waiting charger
    CHECK_EQ(g_stub.reread_starts, 1);
    set_cc(8, 1690);
    t = run_ticks(ui, t, 30);                                   // pulled: 3 s of an empty port
    CHECK_EQ(g_stub.reread_starts, 1);
    set_cc(3300, 8);
    t = run_ticks(ui, t, 30);                                   // plugged back, 10 s after the first try
    CHECK_EQ(g_stub.reread_starts, 2);
    t = run_ticks(ui, t, 200);
    CHECK_EQ(g_stub.reread_starts, 2);                          // one try per replug
}

// The wake worked: our Rd lit the rail, the re-read's linger ended with our release and the charger goes back to waiting.
// That passage through "empty" is the K2's own doing, not a replug: no second wake.
static void test_wake_any_own_release_is_not_a_replug() {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true;
    g_stub.rescan_result = rescan::Result::Cycled;
    set_cc(3300, 8);
    uint32_t t = run_ticks(ui, 12000, 15);
    ui.open_place(bench::Place::Charger, t);
    t = run_ticks(ui, t, 12);
    CHECK_EQ(g_stub.reread_starts, 1);
    g_stub.rd_run = true;                                       // our Rd: the source powers up
    g_stub.cc = 1; g_stub.pm.vbus_mv = 5000; set_cc(1650, 0);
    t = run_ticks(ui, t, 50);
    g_stub.rd_run = false; g_stub.reread_hold = true;           // the read is done, its PDO 1 contract lingers
    t = run_ticks(ui, t, 250);
    g_stub.reread_hold = false;                                 // released: the rail and Rp drop ...
    g_stub.cc = 0; g_stub.pm.vbus_mv = 0; set_cc(8, 1690);
    t = run_ticks(ui, t, 15);
    set_cc(3300, 8);
    t = run_ticks(ui, t, 600);                                  // ... and waiting Rp returns for a minute
    CHECK_EQ(wake_asks(), 1);
}

// Wake sleeping port on, but its idle Rd hold is not on this port (it only holds a standby-signature line): the page wakes it.
static void test_wake_any_idle_setting_without_a_hold() {
    Ui &ui = fresh_ui();
    bank_port(ui);
    g_stub.idle_wake = true;
    g_stub.idle_wake_hold = 0;
    uint32_t t = open_overview(ui, 20000);
    run_ticks(ui, t, 50);
    CHECK_EQ(wake_asks(), 1);
}

// Scrolling the ring past the Charger page is not opening it: no cycle, no toast holding the ring.
static void test_wake_any_not_while_the_ring_passes() {
    Ui &ui = fresh_ui();
    bank_port(ui);
    uint32_t t = 20000;
    ui.open_place(bench::Place::Meter, t);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 20);
    t = ring_to(ui, ring::Pos::Link, t, 20);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    run_ticks(ui, t, 50);
    CHECK_EQ(wake_asks(), 0);
}

// A dark attach blip on the empty port's bias net (the link flips attached with VBUS still 0) is not a charger: the three-try
// cap does not reset on it, so a silent port is cycled at most three times and never forever.
static void test_wake_any_dark_attach_blips_do_not_loop() {
    Ui &ui = fresh_ui();
    bank_port(ui);
    uint32_t t = open_overview(ui, 20000);
    for (int i = 0; i < 12; i++) {
        g_stub.cc = 2;                                          // the scan latches CC2 on the bias net ...
        t = run_ticks(ui, t, 10);
        g_stub.cc = 0;                                          // ... and drops it again
        t = run_ticks(ui, t, 160);                              // past the 15 s retry gap each round
    }
    CHECK(wake_asks() <= int(conn::AutoWake::kMaxTries));
}

// Reset & re-read on a K2-owned contract sends a sink Hard Reset; a bank that answers it by going to sleep never brings VBUS back, so
// one PdRescan (the wake path) follows after the recover window. A source that returns, or an inline link, is left alone.
static Ui &ready_contract_ui(uint32_t &t) {
    Ui &ui = fresh_ui();
    g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 9000;
    g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 9000;
    g_stub.self_powered = false;
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.sink.mv = 9000;
    g_stub.em.valid = true;
    g_stub.em.max_current_a = 5;
    g_stub.cable_seq++;
    t = 90000;
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    return ui;
}
static void hr_set_vbus(int mv) { g_stub.pm.vbus_mv = mv; g_stub.pm_fast_mv = mv; }

static void test_link_reset_sleeping_source_falls_back_to_one_wake() {
    uint32_t t;
    Ui &ui = ready_contract_ui(t);
    CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::HardReset));
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.survey_link_resets, 1);
    CHECK_EQ(wake_asks(), 0);
    hr_set_vbus(0);                                             // the bank drops VBUS and goes to sleep
    g_stub.sink.state = pd::SinkState::Idle;
    t = run_ticks(ui, t, 15);                                   // 1.5 s: still inside tPSHardReset + tSafe0V + tSrcRecover + tSrcTurnOn
    CHECK_EQ(wake_asks(), 0);
    t = run_ticks(ui, t, 10);                                   // past the window
    CHECK_EQ(wake_asks(), 1);
    CHECK_EQ(g_stub.reread_starts, 1);                          // the Rd-presenting path: a CC cycle never woke this bank
    CHECK_EQ(g_stub.rescan_requests, 0);
    t = run_ticks(ui, t, 200);
    CHECK_EQ(wake_asks(), 1);                        // once
}

static void test_link_reset_returning_source_no_fallback() {
    uint32_t t;
    Ui &ui = ready_contract_ui(t);
    CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::HardReset));
    hr_set_vbus(0);
    t = run_ticks(ui, t, 8);
    hr_set_vbus(5000);                                          // a charger within spec is back after tSrcRecover
    t = run_ticks(ui, t, 100);
    hr_set_vbus(0);                                             // a later sag is not this reset's business
    t = run_ticks(ui, t, 100);
    CHECK_EQ(wake_asks(), 0);
}

static void test_link_reset_inline_never_falls_back() {
    Ui &ui = fresh_ui();
    uint32_t t = 92000;
    make_inline(ui, t);
    CHECK_EQ(ui.link_reset_inline(), true);
    CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::NeedConfirm));
    CHECK_EQ(int(ui.link_reset(true, t += 50)), int(Ui::LinkResetResult::HardReset));
    hr_set_vbus(0);
    t = run_ticks(ui, t, 60);
    CHECK_EQ(wake_asks(), 0);
}

static void test_link_reset_live_ready_without_cable_cycles_cc_and_wakes() {
    // 1. Live Ready contract with no cable read: cycles CC via unit_detach() + kRdOffGapMs + rd_gap_end() + reread_start().
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 9000;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 9000;
        g_stub.self_powered = false;
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.sink.mv = 9000;
        uint32_t t = 93000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(g_stub.em.valid, false);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::Cycled));
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(g_stub.unit_detaches, 1);
        CHECK_EQ(ui.port_owner_busy(), true);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::Busy));
        CHECK_EQ(ui.wake_source(), false);
        CHECK_EQ(g_stub.gap_ends, 0);
        CHECK_EQ(g_stub.reread_starts, 0);
        t += pd::kRdOffGapMs - 200;
        ui.tick(t);
        CHECK_EQ(g_stub.gap_ends, 0);
        CHECK_EQ(g_stub.reread_starts, 0);
        t += 200;
        ui.tick(t);
        CHECK_EQ(g_stub.gap_ends, 1);
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(g_stub.survey_link_resets, 2);   // 1 at link_reset + 1 when reread_start re-arms
        CHECK_EQ(ui.port_owner_busy(), false);
    }
    // 2. Live Ready contract with a stale cable read also triggers the CC cycle (and inline mid-gap cancels cleanly).
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 9000;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 9000;
        g_stub.self_powered = false;
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.sink.mv = 9000;
        g_stub.em.valid = true;
        g_stub.em.max_current_a = 5;
        g_stub.cable_seq++;
        uint32_t t = 96000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link().cable_stale(), false);
        // Simulate a failed scan leaving cable_stale() true while em.valid is held/restored.
        g_stub.em = {};
        g_stub.scan_result = false;
        ui.run_action(Action::EmarkerScan, t += 100);
        ui.tick(t += 100);
        CHECK_EQ(ui.link().cable_stale(), true);
        g_stub.em.valid = true;
        g_stub.em.max_current_a = 5;
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::Cycled));
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(g_stub.unit_detaches, 1);
        CHECK_EQ(ui.port_owner_busy(), true);
        // Inline sink appearing mid-gap cancels the CC cycle and closes the gap without waking.
        g_stub.inl = true;
        ui.tick(t += 100);
        CHECK_EQ(g_stub.gap_ends, 1);
        CHECK_EQ(g_stub.reread_starts, 0);
        CHECK_EQ(ui.port_owner_busy(), false);
    }
}

// A dark port with no contract is woken by presenting Rd (fusb302::reread_start, the remote's pd-reread), never by the CC cycle that
// cannot wake a bank in DRP idle: the automatic wake, Refresh and Reset & re-read alike. A live contract, a lit rail or a refusal keeps
// the rescan.
static void test_wake_presents_rd_on_a_dark_port() {
    {   // the automatic wake
        Ui &ui = fresh_ui();
        bank_port(ui);
        const uint32_t t = open_overview(ui, 20000);
        (void)t;
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(g_stub.rescan_requests, 0);
        CHECK_EQ(g_stub.survey_link_resets, 1);
        CHECK(ui.context().toast.active(t));
        CHECK_STR(ui.context().toast.view().data(), "Waking charger");
    }
    {   // Refresh with no contract
        Ui &ui = fresh_ui();
        bank_port(ui);
        ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), 20000);
        CHECK_EQ(ui.run_action(Action::PdRescan, 20100), true);
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(g_stub.rescan_requests, 0);
        CHECK_EQ(g_stub.survey_link_resets, 1);
    }
    {   // Reset & re-read with no contract: no Hard Reset, the same wake
        Ui &ui = fresh_ui();
        bank_port(ui);
        ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), 20000);
        CHECK_EQ(int(ui.link_reset(false, 20100)), int(Ui::LinkResetResult::Cycled));
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(g_stub.rescan_requests, 0);
    }
    {   // the driver refuses (a run in flight): the rescan still answers the press
        Ui &ui = fresh_ui();
        bank_port(ui);
        g_stub.reread_start_ok = false;
        ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), 20000);
        CHECK_EQ(ui.run_action(Action::PdRescan, 20100), true);
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(g_stub.rescan_requests, 1);
    }
    {   // a lit rail (a charger that is there) and a live contract keep the rescan
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 5000;
        g_stub.rescan_result = rescan::Result::Cycled;
        ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), 20000);
        for (int i = 0; i < 3; i++) ui.tick(20000 + 100u * (i + 1));
        CHECK_EQ(ui.run_action(Action::PdRescan, 20400), true);
        CHECK_EQ(g_stub.reread_starts, 0);
        CHECK_EQ(g_stub.rescan_requests, 1);
        g_stub.pm.vbus_mv = 0; g_stub.pm_fast_mv = 0;
        g_stub.sink.state = pd::SinkState::Ready;   // a stale contract is still a contract: Get_Source_Cap, not Rd
        for (int i = 0; i < 3; i++) ui.tick(20500 + 100u * i);
        CHECK_EQ(ui.run_action(Action::PdRescan, 20900), true);
        CHECK_EQ(g_stub.reread_starts, 0);
        CHECK_EQ(g_stub.rescan_requests, 2);
    }
    {   // inline: never
        Ui &ui = fresh_ui();
        uint32_t t = 92000;
        make_inline(ui, t);
        g_stub.pm.vbus_mv = 0; g_stub.pm_fast_mv = 0; g_stub.pm_fast_set = true;
        g_stub.rescan_result = rescan::Result::Passive;
        CHECK_EQ(ui.link_reset_inline(), true);
        CHECK_EQ(ui.run_action(Action::PdRescan, t + 500), true);
        CHECK_EQ(g_stub.reread_starts, 0);
    }
}

// The comeback of a bridged Refresh lands on Connection -> Source, whatever page the boot opened.
static void test_the_rescan_comeback_lands_on_the_source_tab() {
    Ui &ui = fresh_ui();
    ui.goto_page(uint8_t(Page::Home), 20000);
    CHECK_EQ(ui.menu() == Menu::Connection, false);
    CHECK_EQ(ui.land_rescanned(20100), true);
    CHECK_EQ(ui.menu() == Menu::Connection, true);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
    ui.open_connection(conn::Tab::Cable, 20150);   // from another tab: back on Source
    CHECK_EQ(ui.land_rescanned(20200), true);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
    // On the facts, so that an OK pressed over the dark screen runs no action again: it only brings the actions back.
    CHECK_EQ(cp(ui).facts_mode(), true);
    uint32_t t = 20300;
    const int rescans = g_stub.rescan_requests, rereads = g_stub.reread_starts;
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    ui.tick(t += 100);
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_EQ(g_stub.rescan_requests, rescans);
    CHECK_EQ(g_stub.reread_starts, rereads);
    CHECK_EQ(ui.land_rescanned(t += 100), true);    // on that very page already
    CHECK_EQ(cp(ui).facts_mode(), true);
    ui.goto_page(uint8_t(Page::Home), t += 100);
    CHECK_EQ(ui.open_connection(conn::Tab::Source, t += 100), true);   // opened by name: the first action, as before
    CHECK_EQ(cp(ui).action_row(), 0);
}

// ---- the survey on the page: nothing asked until Refresh, a hint, progress, a summary, a Details page ----

static const pd::SvCtx kSurveyCtx{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = false, .epr_capable = true};

// A PD charger behind a plain attach (no load, so not inline): the Source tab has rows.
static void attach_charger(Ui &ui, uint32_t &t) {
    g_stub.cc = 1; g_stub.pm.vbus_mv = 9000; g_stub.pm.current_ma = 0; g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;   // the caps themselves are PD messages
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
}

static void settle(Ui &ui, uint32_t &t) {
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
}

// Link "Ask for 5A/EPR offers" on a host-powered K2: the identity and the Ra, the Rd-off gap with the path open, the re-read's attach,
// then the Ra and the forced line go and the Refresh survey reads the new contract; the toast says what the charger did.
// talk: 1 = the charger keeps talking to the spoofed cable for a while (the Refresh waits), 2 = it never stops (no Refresh).
// five: the charger lists a 5 A level once it has read the cable.
static void present_run(Ui &ui, uint32_t &t, bool asked, bool five, const char *want, int talk = 0) {
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.caps_this_attach = true;
    ui.open_connection(conn::Tab::Source, t);
    settle(ui, t);
    const int gaps = g_stub.gap_begins, ends = g_stub.gap_ends, rr = g_stub.reread_starts, req = g_stub.rescan_requests;
    CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Started));
    CHECK(emk_spoof::active());
    CHECK(g_stub.ra_on);
    CHECK_EQ(g_stub.gap_begins, gaps + 1);
    CHECK_EQ(int(g_stub.eekeep_armed.kind), int(ctcable::Kind::Builtin));   // remembered like a Spoof-page pick
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::ChargerTest));
    CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Busy));
    g_stub.log_text.clear();
    CHECK(!ui.run_action(Action::PdRescan, t));   // Busy to the remote, and the log names what runs (hardware 2026-12-19: status 4 alone)
    CHECK(g_stub.log_text.find("[LINK] present refused: a re-read runs") != std::string::npos);
    const uint32_t t0 = t;
    while (t - t0 < pd::kRdOffGapMs - 100) ui.tick(t += 100);
    CHECK_EQ(g_stub.gap_ends, ends);
    ui.tick(t += 200);
    CHECK_EQ(g_stub.gap_ends, ends + 1);
    CHECK_EQ(g_stub.reread_starts, rr + 1);
    if (asked) g_stub.spoof_requests++;   // the charger's SOP' Discover Identity at its fresh attach
    if (five) g_stub.caps.pdos[1].max_ma = 5000;
    if (talk) {
        g_stub.sop_quiet = false;
        const uint32_t t1 = t;
        while (t - t1 < (talk == 2 ? pd::kPresentWaitMs + 200 : 3000)) ui.tick(t += 100);
        CHECK_EQ(g_stub.rescan_requests, req);        // never a question over the charger's cable talk
        if (talk == 2) {
            CHECK(!g_stub.ra_on);                     // the wait's bound: the Ra goes, nothing is asked
            settle(ui, t);
            CHECK(!ui.present_active());
            CHECK_STR(std::string(cp(ui).status_line()).c_str(), want);
            g_stub.sop_quiet = true;
            emk_spoof::disarm();
            return;
        }
        CHECK(g_stub.ra_on);
        g_stub.sop_quiet = true;
    }
    for (int i = 0; i < 12; i++) ui.tick(t += 100);   // the contract settles
    CHECK(!g_stub.ra_on);
    CHECK_EQ(g_stub.rescan_requests, req + 1);        // the Refresh survey
    CHECK(emk_spoof::active());                       // the identity stays armed
    settle(ui, t);
    CHECK(!ui.present_active());
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), want);
    emk_spoof::disarm();
}

// Refresh with a spoof armed whose present is refused (here the Ra: a contract): the toast names why, the plain Refresh runs.
static void test_refresh_refused_present_says_why() {
    Ui &ui = fresh_ui();
    uint32_t t = 30000;
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.caps_this_attach = true;
    emk_spoof::arm(emrec::builtin_cable(1), {});
    g_stub.eekeep_user = {ctcable::Kind::Builtin, 1};
    ui.open_connection(conn::Tab::Source, t);
    settle(ui, t);
    g_stub.ra_refuse = true;
    const int req = g_stub.rescan_requests, gaps = g_stub.gap_begins;
    const uint32_t gen = emk_spoof::generation();
    ui.run_action(Action::PdRescan, t);
    CHECK_EQ(emk_spoof::generation(), gen);              // the armed identity was not touched, so its name stays
    CHECK_EQ(g_stub.gap_begins, gaps);                   // nothing presented
    CHECK_EQ(g_stub.rescan_requests, req + 1);           // the plain Refresh
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Spoof not shown. Contract");
    g_stub.ra_refuse = false;
    g_stub.eekeep_user = {};
    emk_spoof::disarm();
}

static void test_present_read() {
    { Ui &ui = fresh_ui(); uint32_t t = 30000; present_run(ui, t, true, true, "EPR cable read"); }
    { Ui &ui = fresh_ui(); uint32_t t = 30000; present_run(ui, t, true, false, "Charger kept 3A"); CHECK(ui.cable_kept_3a()); }
    { Ui &ui = fresh_ui(); uint32_t t = 30000; present_run(ui, t, false, false, "Cable not asked"); CHECK(!ui.cable_kept_3a()); }
    { Ui &ui = fresh_ui(); uint32_t t = 30000; present_run(ui, t, true, true, "EPR cable read", 1); CHECK(!ui.cable_kept_3a()); }
    { Ui &ui = fresh_ui(); uint32_t t = 30000; present_run(ui, t, true, false, "Cable busy. Retry", 2); CHECK(!ui.cable_kept_3a()); }
    {   // inline: nothing armed, nothing sent
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        attach_charger(ui, t);   // VBUS up, no K2 contract: a sink behind the K2
        const int gaps = g_stub.gap_begins;
        CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Inline));
        CHECK(!g_stub.ra_on);
        CHECK_EQ(g_stub.gap_begins, gaps);
    }
    {   // a K2 the charger powers: the bridged Refresh carries the identity
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        attach_charger(ui, t);
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.self_powered = true;
        g_stub.usb_configured = false;
        const int gaps = g_stub.gap_begins;
        CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Comeback));
        CHECK_EQ(g_stub.rescan_presents, 1);
        CHECK_EQ(int(g_stub.rescan_present_cable.seq), 1);
        CHECK_EQ(g_stub.gap_begins, gaps);
        emk_spoof::disarm();
        // The marker is not written: the identity armed before (here over USB) comes back, named as the user's arm again.
        g_stub.rescan_present_ok = false;
        const ctcable::Choice mine = ctcable::canonical({ctcable::Kind::Builtin, 0});
        emk_spoof::arm(emrec::builtin_cable(mine.seq), {});
        g_stub.eekeep_user = mine;
        CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Refused));
        CHECK(emk_spoof::matches(emrec::builtin_cable(mine.seq), {}));
        CHECK(ui.context().cables.armed_choice() == mine);
        CHECK(g_stub.eekeep_armed == mine);
        g_stub.rescan_present_ok = true;
        g_stub.eekeep_user = {};
        emk_spoof::disarm();
    }
}

// ---- Link > Charger on a charger the cable may hold at 3 A: the action, and the CABLE 3A tag -----------------------------
static std::string g_ask_drawn;
static void ask_capture(bool on) {
    if (!on) { trunc::set_text_hook(nullptr); return; }
    g_ask_drawn.clear();
    trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
        g_ask_drawn += text;
        g_ask_drawn += '\n';
    });
}
static bool ask_drew(const char *s) { return g_ask_drawn.find(s) != std::string::npos; }

// A charger of fixed 5/9/top V at `ma` (the top fixed level at `top_ma`) claiming `claim` W (0: not read).
static void held_charger(Ui &ui, uint32_t &t, uint16_t top_mv, uint16_t top_ma, uint8_t claim) {
    attach_charger(ui, t);
    g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, top_mv, top_mv, top_ma, 0, uint32_t(top_mv) * top_ma / 1000u};
    g_stub.caps.rx_count++;
    g_stub.ext.caps_ext = {};
    g_stub.ext.caps_ext.valid = claim != 0;
    g_stub.ext.caps_ext.pdp_w = claim;
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.caps_this_attach = true;
}

// The Charger overview's tag and the first Actions row, painted afresh in the current rotation.
struct Shown { bool tag, action, enabled; };
static Shown ask_shown(Ui &ui, uint32_t &t, const char *dump = nullptr) {
    ui.goto_page(uint8_t(Page::Home), t += 100);
    settle(ui, t);
    ask_capture(true);
    t = open_overview(ui, t += 100);
    ask_capture(false);
    Shown s{ask_drew("CABLE 3A"), false, false};
    char name[64];
    if (dump) { std::snprintf(name, sizeof name, "k2_ask_%s", dump); dump_panel(name); }
    ask_capture(true);
    ui.open_connection(conn::Tab::Source, t += 100);
    settle(ui, t);
    ask_capture(false);
    if (dump) { std::snprintf(name, sizeof name, "k2_ask_%s_actions", dump); dump_panel(name); }
    s.action = cp(ui).item(0).act == conn::Act::ReadEpr;
    s.enabled = s.action && cp(ui).item(0).enabled;
    CHECK_EQ(ask_drew("Ask for 5A/EPR offers"), s.action);   // whole, never cut
    return s;
}
#define CHECK_SHOWN(s, tag_, action_) do { const Shown got_ = (s); CHECK_EQ(got_.tag, tag_); CHECK_EQ(got_.action, action_); } while (0)

static const char *ok_label(Ui &ui);
static void test_ask_for_5a_offers() {
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 3000, 65);   // the Neo, the UGREEN 65W: fixed 20 V 3 A, rated 65 W
        ui.set_rotation(rot, t += 100);
        char dump[16];
        std::snprintf(dump, sizeof dump, "neo_rot%d", rot);
        CHECK_SHOWN(ask_shown(ui, t, dump), true, true);
        CHECK(cp(ui).item(0).enabled);
        CHECK_STR(ok_label(ui), "Ask");
        CHECK(ask_drew("As a 5A cable. VBUS drops"));
        g_stub.usb_configured = false;   // the charger powers the K2: it dies in the gap
        g_stub.self_powered = true;
        std::snprintf(dump, sizeof dump, "self_rot%d", rot);
        CHECK_SHOWN(ask_shown(ui, t, dump), true, true);
        CHECK(ask_drew("As a 5A cable. K2 reboots"));
        ui.set_rotation(0, t += 100);
    }
    {   // a true 60 W charger, and no rating read: the action alone
        for (const uint8_t claim : {uint8_t(60), uint8_t(0)}) {
            Ui &ui = fresh_ui();
            uint32_t t = 30000;
            held_charger(ui, t, 20000, 3000, claim);
            CHECK_SHOWN(ask_shown(ui, t, claim ? "60w" : "noclaim"), false, true);
        }
    }
    {   // a 140 W class charger (the EPR bit)
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 3000, 0);
        g_stub.caps.pdos[0].raw |= 1u << 23;
        g_stub.caps.rx_count++;
        CHECK_SHOWN(ask_shown(ui, t, "epr"), true, true);
    }
    {   // 30 W: neither
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 1500, 30);
        CHECK_SHOWN(ask_shown(ui, t, "30w"), false, false);
    }
    {   // inline: the action stays, blocked; no tag
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 3000, 65);
        make_inline(ui, t += 100);
        t = run_ticks(ui, t, 5);
        const Shown s = ask_shown(ui, t, "inline");
        CHECK_EQ(s.tag, false);
        CHECK_EQ(s.action, true);
        CHECK_EQ(s.enabled, false);
        for (int rot = 1; rot < rotations(); rot++) {
            ui.set_rotation(rot, t += 100);
            CHECK_EQ(ask_shown(ui, t).enabled, false);
        }
        ui.set_rotation(0, t += 100);
    }
    {   // the charger is gone, its offers held as LAST: no tag
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 3000, 65);
        t = open_overview(ui, t);
        g_stub.caps.valid = false;
        g_stub.sink.state = pd::SinkState::Idle;
        g_stub.caps_this_attach = false;
        asleep_port(ui);
        t = run_ticks(ui, t, 20);
        CHECK(held::showing_held());
        CHECK_EQ(ask_shown(ui, t, "stale").tag, false);
    }
    {   // asked, and the charger kept 3 A: the cable was not the limit, the tag goes for this attach; the action stays
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        held_charger(ui, t, 20000, 3000, 65);
        t = open_overview(ui, t);
        const auto kept_read = [&](bool three_a) {
            const int ends = g_stub.gap_ends;
            CHECK_EQ(int(ui.present_cable({ctcable::Kind::Builtin, 1}, t)), int(Ui::PresentResult::Started));
            if (three_a) g_stub.spoof_record[0x25] = uint8_t((g_stub.spoof_record[0x25] & ~0x60) | 0x20);   // cable VDO: 3 A
            for (int i = 0; i < 60 && g_stub.gap_ends == ends; i++) ui.tick(t += 100);
            g_stub.spoof_requests++;
            for (int i = 0; i < 20; i++) ui.tick(t += 100);
            settle(ui, t);
            CHECK(!ui.present_active());
            CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Charger kept 3A");
        };
        kept_read(true);   // a 3 A identity proves nothing about the cable
        CHECK_EQ(ctcable::facts(g_stub.spoof_record).max_ma, 3000);
        CHECK_SHOWN(ask_shown(ui, t), true, true);
        kept_read(false);
        CHECK_SHOWN(ask_shown(ui, t, "kept"), false, true);
        g_stub.session++;   // another attach: asked afresh
        g_stub.caps.rx_count++;
        t = run_ticks(ui, t, 5);
        CHECK_SHOWN(ask_shown(ui, t), true, true);
        emk_spoof::disarm();
        g_stub.eekeep_user = {};
    }
    g_stub.ext.caps_ext = {};
}

// The Ask says VBUS drops, so it takes over a 5 V contract of the K2's own that nobody holds any more (hardware 2026-12-23:
// `pd attach`, the Charger test page passed in the ring, the Ask refused "contract"). A real owner keeps refusing with its
// reason, and a refused Ask leaves the spoof as it found it.
static void test_ask_takes_over_a_leftover_contract() {
    const auto rig = [](uint32_t &t) -> Ui & {
        Ui &ui = fresh_ui();
        held_charger(ui, t, 20000, 3000, 65);
        g_stub.model_ra = true;   // the driver's own rule (emkra::check) judges the sink
        g_stub.sink.pos = 1;
        g_stub.sink.mv = 5000;
        return ui;
    };
    const auto press = [](Ui &ui, uint32_t &t) {
        CHECK(ask_shown(ui, t).enabled);
        t = run_ticks(ui, t, 650);   // Link open for over a minute
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    };
    for (const bool held : {false, true}) {   // released by a page or `pd release`; a 5 V level somebody asked for
        uint32_t t = 30000;
        Ui &ui = rig(t);
        g_stub.sink.held = held;
        const int gaps = g_stub.gap_begins;
        press(ui, t);
        CHECK(g_stub.ra_on);
        CHECK(emk_spoof::active());
        CHECK_EQ(g_stub.gap_begins, gaps + 1);
        CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Asking for 5A/EPR offers");
        for (int i = 0; i < 200; i++) ui.tick(t += 100);
        emk_spoof::disarm();
    }
    {   // the remote's `action epr-read` is the same press
        uint32_t t = 30000;
        Ui &ui = rig(t);
        CHECK_EQ(int(ui.ask_epr_offers(t)), int(Ui::PresentResult::Started));
        for (int i = 0; i < 200; i++) ui.tick(t += 100);
        emk_spoof::disarm();
    }
    struct Owner { const char *what; uint8_t pos; uint32_t mv; bool epr; };
    for (const Owner o : {Owner{"9 V trigger", 2, 9000, false}, Owner{"EPR", 1, 5000, true}}) {
        enum class Was { Off, Other, Same, Remote };   // nothing armed; the user's 5 A pick; the asked EPR identity; that one armed over USB
        for (const Was was : {Was::Off, Was::Other, Was::Same, Was::Remote}) {
            const bool armed = was != Was::Off;
            uint32_t t = 30000;
            Ui &ui = rig(t);
            const ctcable::Choice mine = ctcable::canonical({ctcable::Kind::Builtin, uint16_t(was == Was::Other ? 0 : 1)});
            if (was == Was::Remote) {   // the page was not told: only eekeep knows the name
                emk_spoof::arm(emrec::builtin_cable(mine.seq), {});
                g_stub.eekeep_user = mine;
            } else if (armed) {
                ctcable::Facts f{};
                char name[emlib::kNameMax + 1] = {};
                CHECK_EQ(int(ui.context().cables.arm(mine, f, name)), int(CableIdentityList::ArmErr::Ok));
            }
            g_stub.sink.pos = o.pos;
            g_stub.sink.mv = o.mv;
            g_stub.sink.epr_mode = o.epr;
            g_stub.sink.held = true;
            const uint32_t gen = emk_spoof::generation();
            press(ui, t);
            CHECK(!g_stub.ra_on);
            CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Ra refused. Contract live");
            CHECK_EQ(emk_spoof::generation(), gen);   // eekeep names an arm by its generation: a re-arm would lose the name
            CHECK_EQ(emk_spoof::active(), armed);
            (void)ui.context().cables.sync();   // as every page with the list does: a remote arm gets its row
            CHECK_EQ(ui.context().cables.armed(), armed);
            if (armed) CHECK(ui.context().cables.armed_choice() == mine);
            emk_spoof::disarm();
            g_stub.eekeep_user = {};
        }
    }
    {   // the bench supply holds its 5 V: refused, nothing armed
        uint32_t t = 30000;
        Ui &ui = rig(t);
        g_stub.sink.held = true;
        guard::Facts facts{};
        facts.cap_mv = 36000;
        facts.meter = true;
        (void)guard::hw::service().poll(facts);
        CHECK_EQ(int(guard::hw::service().supply_set(5000, 1000, false)), int(guard::Res::Ok));
        press(ui, t);
        CHECK(!g_stub.ra_on);
        CHECK(!emk_spoof::active());
        CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Supply on. Stop it");
        CHECK_EQ(int(ui.ask_epr_offers(t)), int(Ui::PresentResult::Busy));
        stub_guard_reset();
    }
}

// Refresh / Reset & re-read with a spoof armed is a press too: it takes over the 5 V contract nobody holds and shows the armed identity.
// A level somebody asked for and the supply's 5 V stay: the plain rescan runs, and the page says the spoof was not shown. The page's own wake
// (present_armed as it is) takes nothing over.
static void test_refresh_with_a_spoof_takes_over_a_leftover_contract() {
    struct Case { const char *what; uint8_t pos; uint32_t mv; bool held, supply, shown; };
    for (const Case k : {Case{"leftover", 1, 5000, false, false, true}, Case{"5 V asked for", 1, 5000, true, false, false},
                         Case{"9 V trigger", 2, 9000, true, false, false}, Case{"supply", 1, 5000, false, true, false}}) {
        uint32_t t = 30000;
        Ui &ui = fresh_ui();
        held_charger(ui, t, 20000, 3000, 65);
        g_stub.model_ra = true;
        g_stub.sink.pos = k.pos;
        g_stub.sink.mv = k.mv;
        g_stub.sink.held = k.held;
        ctcable::Facts f{};
        char name[emlib::kNameMax + 1] = {};
        CHECK_EQ(int(ui.context().cables.arm({ctcable::Kind::Builtin, 1}, f, name)), int(CableIdentityList::ArmErr::Ok));
        (void)ask_shown(ui, t);
        t = run_ticks(ui, t, 650);
        int row = 0;
        while (row < 8 && cp(ui).item(row).act != conn::Act::ResetLink) row++;
        CHECK(row < 8);
        CHECK_EQ(int(ui.present_armed(t)), int(Ui::PresentResult::Refused));
        CHECK(!g_stub.ra_on);
        if (k.supply) {
            guard::Facts facts{};
            facts.cap_mv = 36000;
            facts.meter = true;
            (void)guard::hw::service().poll(facts);
            CHECK_EQ(int(guard::hw::service().supply_set(5000, 1000, false)), int(guard::Res::Ok));
        }
        for (int i = 0; i < row; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        const int gaps = g_stub.gap_begins, req = g_stub.rescan_requests;
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.ra_on, k.shown);
        CHECK_EQ(g_stub.gap_begins, gaps + (k.shown ? 1 : 0));
        CHECK_EQ(g_stub.rescan_requests, req + (k.shown ? 0 : 1));
        CHECK_STR(std::string(cp(ui).status_line()).c_str(), k.shown ? "Rescanning..." : "Spoof not shown. Contract");
        CHECK(emk_spoof::active());
        for (int i = 0; i < 200; i++) ui.tick(t += 100);
        if (k.supply) stub_guard_reset();
        emk_spoof::disarm();
    }
}

// Opening the place pages never asks the charger anything: only Refresh does.
static void test_survey_nothing_active_before_refresh() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    const int base = acts();
    show(ui, 0, t); show(ui, 1, t); show(ui, 2, t); show(ui, 0, t);
    settle(ui, t);
    CHECK_EQ(acts(), base);
    CHECK_EQ(g_stub.survey_refreshes, 0);
}

// Standalone Reset & re-read starts the survey.
static void test_survey_refresh_item_starts_it() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.pm.vbus_mv = 5000;                                 // standalone 5 V charger (no external >5.5 V contract)
    ui.tick(t += 100);
    t = open_and_settle(ui, kConnTabAlias, t += 100);
    g_stub.rescan_result = rescan::Result::Asked;
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);   // activate Reset & re-read
    CHECK_EQ(g_stub.survey_refreshes, 1);
    CHECK_EQ(int(g_stub.survey_last), int(rescan::Result::Asked));
}

// The status line: live survey state at rest and "Reading charger r/p" during an active survey run.
static void test_survey_status_line() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    show(ui, 0, t);
    settle(ui, t);
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Not asked. Reset & re-read");
    show(ui, 1, t);
    show(ui, 0, t);
    g_stub.survey.start(kSurveyCtx, t);
    settle(ui, t);
    char want[40];
    std::snprintf(want, sizeof want, "Reading charger %u/%u", g_stub.survey.resolved(), g_stub.survey.planned());
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), want);
    g_stub.survey.set(pd::SvField::Caps, pd::SvOutcome::Answered);
    settle(ui, t);
    std::snprintf(want, sizeof want, "Reading charger %u/%u", g_stub.survey.resolved(), g_stub.survey.planned());
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), want);
    for (unsigned f = 1; f < pd::kSvFields; f++) g_stub.survey.set(pd::SvField(f), pd::SvOutcome::Silent);
    settle(ui, t);
    CHECK(g_stub.survey.ran());
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Read: 1 got, 7 no answer");
    // Finished survey must NOT pop a "Read: ..." toast on top of the screen (its count is a row).
    CHECK_EQ(ui.context().toast.active(t), false);
}

// The attach's auto read asks only while nothing else holds the link: a tool, the Ra mode or a legacy handshake each block it.
static void test_auto_read_gate() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::Inline));   // a foreign contract on the wire: not the K2's to ask
    g_stub.sink.state = pd::SinkState::Ready;                      // the K2 sent the Request
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));
    g_stub.ra_on = true;
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::ChargerTest));
    g_stub.ra_port = true;                                         // the port's own cable: the charger is read under it
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));
    g_stub.sop_quiet = false;                                      // the charger just asked that cable: still the K2's to read
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));
    g_stub.sop_quiet = true;
    g_stub.ra_port = false;
    g_stub.ra_on = false;
    g_stub.legacy_active = true;
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::ChargerTest));
    g_stub.legacy_active = false;
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));
    // The user's held contract (pd request / pd attach) blocks the attach's read, not the one Reset & re-read re-armed: a Refresh asks
    // under it too. Everything else still blocks that one.
    g_stub.sink.held = true;
    g_stub.sink.auto_hold = false;
    CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::ChargerTest));
    CHECK_EQ(int(ui.auto_read_block(true)), int(pd::SvWhy::None));
    g_stub.ra_on = true;
    CHECK_EQ(int(ui.auto_read_block(true)), int(pd::SvWhy::ChargerTest));
    g_stub.ra_on = false;
    g_stub.sink.epr_mode = true;   // hidden behind PdHold in busy_why: still a block
    CHECK_EQ(int(ui.auto_read_block(true)), int(pd::SvWhy::ChargerTest));
    g_stub.sink.epr_mode = false;
    g_stub.sink.state = pd::SinkState::Requesting;
    CHECK_EQ(int(ui.auto_read_block(true)), int(pd::SvWhy::ChargerTest));
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.sink.held = false;
}

// The Charger place's survey rows say what each field is and show the answers once they are in.
static void test_survey_details_rows_follow_the_survey() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    show(ui, 0, t);
    open_facts(ui, t);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);       // scroll down to survey rows (Caps, Mfr, Ext...)
    settle(ui, t);
    const auto unasked = frame();
    g_stub.survey.start(kSurveyCtx, t);
    for (unsigned f = 0; f < pd::kSvFields; f++) g_stub.survey.set(pd::SvField(f), pd::SvOutcome::Silent);   // "no answer"
    settle(ui, t);
    const auto silent = frame();
    CHECK(silent != unasked);
    g_stub.ext.mfr.valid = true; g_stub.ext.mfr.vid = 0x1234; g_stub.ext.mfr.pid = 0x5678;
    std::strcpy(g_stub.ext.mfr.name, "Fake Charger");
    g_stub.survey.start(kSurveyCtx, t);
    g_stub.survey.set(pd::SvField::MfrInfo, pd::SvOutcome::Answered);
    g_stub.survey.abandon();
    settle(ui, t);
    CHECK(frame() != silent);                                       // the manufacturer row shows its name
}

// The Sink tab's ID row marks an identity that was only heard on the wire: an inline K2 never asks
// (its Identify is refused), so the phone's answer to the charger's own Discover Identity is shown
// as sniffed. Only the ID row may differ between the two renders: no sniffed sink caps and no
// Sink_Cap step, so the wants list is empty either way.
static void test_sink_id_row_marks_a_sniffed_identity() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // caps + the phone's VDM answer: Present
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    uint32_t t = 21000;
    ui.tick(t);
    set_id(g_stub.sink_vdm, 0x05C6, 0x209E, "OnePlus");
    g_stub.ident_current = false;                       // nothing was asked this attach: sniffed
    show(ui, 2, t);
    open_facts(ui, t);   // scroll to top so ID row is visible
    settle(ui, t);
    const auto sniffed = frame();
    g_stub.ident_current = true;                        // a same-session Identify collected it
    g_stub.ident.ok_mask = 0;                           // no Sink_Cap step: the wants list stays empty
    settle(ui, t);
    const auto asked = frame();
    CHECK(sniffed != asked);                            // the ID row differs once the mark is in
    g_stub.sink_vdm = {};
}

// A device ALONE on the K2 (a dual-role phone: Rp toggling on CC2, VBUS dark, no source caps) is offered the
// active Identify on the Sink tab (ROADMAP "Sink Identify inline drops the phone", fix item (2)). Red first:
// the item was enabled only when a charger or a sink was attached.
static void test_sink_tab_offers_identify_when_a_device_is_alone() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;                        // the scan attached on the phone's Rp
    g_stub.pm.vbus_mv = 0;                 // dark: the phone sources nothing while the K2 is passive
    g_stub.caps.valid = false; g_stub.caps_this_attach = false;
    for (uint32_t t = 12000; t <= 13400; t += 100) {   // the dual-role toggle: Rp on CC2 every other 100 ms
        set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0);
        ui.tick(t);
    }
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    ui.goto_page(kConnTabAlias + 2, 13500);                  // Device Spec
    ui.tick(13550);
    CHECK(cp(ui).item_count() >= 2);
    CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::Identify));
    CHECK_EQ(cp(ui).item(0).enabled, true);                  // Ask device offered at row 0: a device is alone on the K2
}

// Row B item 6 (red): the [UI] identify line keeps its fixed phrases in the format string. Today they ride a %s,
// which the device binlog cuts at 12 bytes ("[UI] identify refused: inl", "(device alo").
static void test_identify_log_keeps_fixed_text_in_the_format() {
    {   // inline: refused with the whole reason in the format, no %s
        Ui &ui = fresh_ui();
        make_inline(ui, 20000);
        g_stub.log_fmts.clear();
        CHECK_EQ(ui.run_action(Action::Identify, 20100), false);
        CHECK_EQ(g_stub.log_fmts.find("[UI] identify refused: inline (no TX; the Sink tab shows the sniffed identity)\n") != std::string::npos, true);
    }
    {   // a device alone on the K2: started, the alone note in the format
        Ui &ui = fresh_ui();
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        g_stub.caps.valid = false; g_stub.caps_this_attach = false;
        for (uint32_t t = 12000; t <= 13400; t += 100) {
            set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0);
            ui.tick(t);
        }
        CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
        g_stub.log_fmts.clear();
        CHECK_EQ(ui.run_action(Action::Identify, 13500), true);
        CHECK_EQ(g_stub.log_fmts.find("[UI] identify started (device alone on the K2)\n") != std::string::npos, true);
    }
    {   // a plain attach: started, no suffix - and a refusal with no inline note when the driver refuses
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000; g_stub.cc = 1;
        g_stub.caps.valid = true; g_stub.caps_this_attach = true;
        ui.tick(12000);
        g_stub.log_fmts.clear();
        CHECK_EQ(ui.run_action(Action::Identify, 12100), true);
        CHECK_EQ(g_stub.log_fmts.find("[UI] identify started\n") != std::string::npos, true);
        g_stub.identify_ok = false;
        g_stub.log_fmts.clear();
        CHECK_EQ(ui.run_action(Action::Identify, 12200), false);
        CHECK_EQ(g_stub.log_fmts.find("[UI] identify refused\n") != std::string::npos, true);
    }
}

// ---- ROADMAP 2026-11-10, Row C: the no-PD gate on the Connection page --------------------------------------

static void dump_panel(const char *name) {
    if (const char *dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/%s.panel", dir, name);
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
}

// Ink pixels in a band (rotation 0: logical == physical).
static int ink_in(int y0, int y1) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < 224; x++) {
            const uint16_t p = g_panel[y * LCD_WIDTH + x];
            if (p != kBg && p != kRule) n++;
        }
    return n;
}

// Pixel -> K2 -> SSD with the source's PD offers unanswered: attach with a small load behind the K2, the
// caps counter climbs past the attach edge (repeated Source_Capabilities), the sink never answers
// (far_pd_message false). After the settle window the verdict is None / SinkSilentSourceOffered and the
// Sink tab shows the no-PD body: one message band, then measured rows from y 108 (not the placeholder list
// from y 42), and the pop-up's Identify is greyed with the tab's own words.
static void test_sink_tab_no_pd_offered_unanswered() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.caps.valid = true;
    g_stub.caps.rx_count = 100;
    g_stub.pd_seen_attach = true;          // the caps themselves are PD messages
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);         // attach + the inline latch (the load)
    CHECK_EQ(int(ui.link().attached()), 1);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
    for (int i = 0; i < 4; i++) { g_stub.caps.rx_count++; ui.tick(t += 100); }   // 4 caps this attach, no answer
    CHECK(ui.link().caps_rx_this_attach() >= 3);
    for (int i = 0; i < 14; i++) ui.tick(t += 100);        // past attach + 1500 ms: the settle
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
    CHECK_EQ(int(ui.link().pd_none_why()), int(pd::PdNoneWhy::SinkSilentSourceOffered));
    ui.goto_page(kConnTabAlias + 2, t += 100);             // Sink tab
    settle(ui, t);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
    CHECK_EQ(int(cp(ui).pd_verdict()), int(pd::PdVerdict::None));
    CHECK_EQ(int(cp(ui).pd_none_why()), int(pd::PdNoneWhy::SinkSilentSourceOffered));
    dump_panel("k2_nopd_sink_offered");
    // The no-PD body (rotation 0): identity block + row list from kit::kPlaceListY (68).
    CHECK(ink_in(22, 67) > 100);
    CHECK_EQ(cp(ui).result_rows(), 2);
    CHECK(ink_in(kit::kPlaceListY + 1, kit::kPlaceListY + 40) > 50);
    // Ask device (under Reset) is greyed with the same words the page shows.
    CHECK_EQ(int(cp(ui).item(1).act), int(conn::Act::Identify));
    CHECK_EQ(cp(ui).item(1).enabled, false);
    CHECK_STR(cp(ui).item(1).why, "No PD from this device");
}

// A plain Type-C source (Rp only, never offered PD) with a load behind the K2: after the settle the verdict
// is None / SourceNeverOffered and the Source tab shows the no-PD body in every rotation (the copy wraps at
// 26 cells; test_ui_no_truncation / the trunc log fail on any cut).
static void test_source_tab_no_pd_never_offered_all_rotations() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.pd_seen_attach = false;         // nothing decoded this attach
    g_stub.caps.valid = false;
    g_stub.typec_ma_val = 1500;            // the source's advertised Rp: default USB
    uint32_t t = 30000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    for (int i = 0; i < 16; i++) ui.tick(t += 100);        // past the settle
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
    CHECK_EQ(int(ui.link().pd_none_why()), int(pd::PdNoneWhy::SourceNeverOffered));
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(r, t += 100);
        ui.goto_page(kConnTabAlias, t += 100);             // Source tab
        settle(ui, t);
        CHECK_EQ(int(cp(ui).pd_verdict()), int(pd::PdVerdict::None));
        CHECK_EQ(int(cp(ui).pd_none_why()), int(pd::PdNoneWhy::SourceNeverOffered));
        char name[64];
        std::snprintf(name, sizeof name, "k2_nopd_source_never_rot%d", r);
        dump_panel(name);
        if (r == 0) {
            CHECK(ink_in(22, 67) > 100);
            CHECK_EQ(cp(ui).result_rows(), 1);
            CHECK(ink_in(kit::kPlaceListY + 1, kit::kPlaceListY + 40) > 50);
        }
    }
    ui.set_rotation(0, t += 100);
}

// The attach's auto read as the Source tab shows it, in four rotations: the hint before it, the progress while it runs, the
// summary after it, and the rows an abort blocked. Panels go to K2_DUMP (k2_autoread_<state>_rot<N>.panel); the trunc log fails on a cut.
static void test_auto_read_states_all_rotations() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    show(ui, 0, t);
    settle(ui, t);
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(r, t += 100);
        char name[64];
        g_stub.survey = {};
        settle(ui, t);
        std::snprintf(name, sizeof name, "k2_autoread_hint_rot%d", r);
        dump_panel(name);
        g_stub.survey.start_auto(kSurveyCtx, t);
        settle(ui, t);
        std::snprintf(name, sizeof name, "k2_autoread_running_rot%d", r);
        dump_panel(name);
        CHECK(std::string(cp(ui).status_line()).rfind("Reading charger ", 0) == 0);
        g_stub.survey.abandon();
        settle(ui, t);
        std::snprintf(name, sizeof name, "k2_autoread_done_rot%d", r);
        dump_panel(name);
        g_stub.survey = {};
        g_stub.survey.start_auto(kSurveyCtx, t);
        g_stub.survey.block_open(pd::SvWhy::Inline);
        settle(ui, t);
        std::snprintf(name, sizeof name, "k2_autoread_blocked_rot%d", r);
        dump_panel(name);
    }
    ui.set_rotation(0, t += 100);
    g_stub.survey = {};
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// The widest table name (ANALOG DEVICES, 14) on the charger and the sink, and a 16-capital cable maker string, every tab in all
// four rotations: panels go to K2_DUMP (k2_vendor16_t<tab>_rot<N>.panel) and the trunc log fails on any cut.
static void test_widest_vendor_all_rotations() {
    Ui &ui = fresh_ui();
    make_inline(ui, 30000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 11;
    for (int i = 0; i < 10; i++) g_stub.caps.pdos[i] = {pd::PdoType::Fixed, uint16_t(5000 + 1000 * i), uint16_t(5000 + 1000 * i), 3000, 0, uint32_t(15000 + 3000 * i)};
    g_stub.caps.pdos[10] = {pd::PdoType::Pps, 3300, 21120, 3250, 0, 68640};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
    g_stub.contract.pos = 11; g_stub.contract.mv = 21120; g_stub.contract.op_ma = 3250; g_stub.contract.max_ma = 3250;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;   // a PD charger and a PD sink, so all three tabs have rows
    set_id(g_stub.vdm, 0x0456, 0x0000, "ANALOG DEVICES");   // the widest name in the table (14); the 16 limit goes through the cable head
    g_stub.vdm.num_svids = 3; g_stub.vdm.svids[0] = 0x2717; g_stub.vdm.svids[1] = 0x22D9; g_stub.vdm.svids[2] = 0x1D45;
    g_stub.sink_vdm = g_stub.vdm;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.is_active = true; em.vid = 0x2B01; em.pid = 0x0000; em.vendor_str = "SIXTEEN CHARS OK";
    em.speed_str = "USB 3.2 Gen2 (10G)"; em.latency_str = "50-60 ns (~6 m)";
    em.max_current_a = 5; em.max_voltage_v = 50; em.max_power_w = 250; em.epr_capable = true;
    em.vdo2_valid = true; em.usb_lanes = 2; em.usb4_supported = true; em.vconn_required = true; em.type_c_plug = true;
    g_stub.cable_tb = true;
    uint32_t t = 40000;
    ui.tick(t);
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(r, t += 100);
        for (uint8_t tab = 0; tab < 3; tab++) {
            show(ui, tab, t);
            char name[64];
            std::snprintf(name, sizeof name, "k2_vendor16_t%u_rot%d", unsigned(tab), r);
            dump_panel(name);
        }
    }
    ui.set_rotation(0, t += 100);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.vdm = {}; g_stub.sink_vdm = {}; g_stub.caps = {}; g_stub.contract = {}; g_stub.cable_tb = false;
    g_stub.pd_seen_attach = false; g_stub.ol_facts.far_pd_message = false;
}

// A standalone device read (the Sink tab's headline is the vendor when it fits the head) with the widest table name and a 16
// character name from the device itself: all four rotations, nothing cut. Panels: k2_vendorid_<14|16>_rot<N>.panel.
static void test_widest_vendor_identify_all_rotations() {
    for (const char *name : {"ANALOG DEVICES", "SIXTEEN CHARS OK"}) {
        Ui &ui = fresh_ui();
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        g_stub.caps.valid = false; g_stub.caps_this_attach = false;
        uint32_t t = 12000;
        for (; t <= 13400; t += 100) { set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0); ui.tick(t); }
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t((1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::SinkCap)) | (1u << int(pd::IdStep::Revision)));
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x0456; g_stub.ident_identity.pid = 0x0001;
        g_stub.ident_identity.vendor = name;
        g_stub.ident.revision = 0x31200000u;
        static std::string drawn;
        drawn.clear();
        trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
            drawn += text;
            drawn += '\n';
        });
        for (int r = 0; r < rotations(); r++) {
            ui.set_rotation(r, t += 100);
            ui.goto_page(kConnTabAlias + 2, t += 100);
            settle(ui, t);
            char dump[64];
            std::snprintf(dump, sizeof dump, "k2_vendorid_%zu_rot%d", std::strlen(name), r);
            dump_panel(dump);
        }
        ui.set_rotation(0, t += 100);
        trunc::set_text_hook(nullptr);
        // The identity line joins its two facts with a comma, never a middle dot (the copy rules).
        // The 16 character name leaves the head, so it takes the tag's place on the line.
        CHECK_COND(drawn.find(std::strlen(name) > 14 ? "0456:0001 SIXTEEN CHARS OK" : "0456:0001, standalone") != std::string::npos);
        CHECK_COND(drawn.find("\xC2\xB7") == std::string::npos);
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.ident_current = false; g_stub.ident_identity = {}; g_stub.ident = {};
    }
}

// A dual-role charger alone, before Identify: the Device page says what the Link slice says, and never opens blank.
static void test_dual_role_device_page_agrees_with_link() {
    for (const bool drp : {true, false}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        attach_charger(ui, t);
        if (drp) { g_stub.caps.pdos[0].raw |= 1u << 29; g_stub.caps.rx_count++; }   // PDO1 Dual-Role Power
        static std::string drawn;
        drawn.clear();
        trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
            drawn += text;
            drawn += '\n';
        });
        ui.goto_page(kConnTabAlias + 2, t += 100);
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        settle(ui, t);
        trunc::set_text_hook(nullptr);
        dump_panel(drp ? "device_empty_drp" : "device_empty_none");
        CHECK_COND((drawn.find("Dual-role port") != std::string::npos) == drp);
        CHECK_COND((drawn.find("Ask to read sink caps") != std::string::npos) == drp);
        CHECK_COND((drawn.find("No sink") != std::string::npos) != drp);
        CHECK_EQ(cp(ui).result_rows(), 1);
        CHECK(row_value_is(0, "not asked", kDim));
    }
}

// "Ask device" with a charger alone on the K2 (HW 2026-12-31, Anker A120M: identity, SVIDs, Status and Revision answered, no
// sink caps, PDO1 0x0A01912C): no page shows the charger's identity or data as a sink's, during the read or after it. The same
// answers with a sink side (a power bank attached as the source) show as a device.
static void test_ask_device_with_a_charger_alone() {
    static std::string drawn;
    const auto has = [](const char *s) { return drawn.find(s) != std::string::npos; };
    enum Case { Charger, Bank, SelfPowered };
    for (const Case c : {Charger, Bank, SelfPowered}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        attach_charger(ui, t);
        g_stub.caps_this_attach = true;
        g_stub.caps.pdos[0].raw = 0x0A01912Cu; g_stub.caps.rx_count++;
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ma = 3000;
        g_stub.self_powered = c == SelfPowered;
        g_stub.ident_source = g_stub.ident_current = true;
        g_stub.ident = {};
        g_stub.ident.state = pd::IdState::Running;
        const auto draw = [&](bool link, const char *name) {
            drawn.clear();
            for (int r = 0; r < rotations(); r++) {
                ui.set_rotation(r, t += 100);
                if (link) ui.open_place(bench::Place::Device, t += 100);
                else ui.goto_page(kConnTabAlias + 2, t += 100);
                trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
                    drawn += text;
                    drawn += '\n';
                });
                settle(ui, t);
                trunc::set_text_hook(nullptr);
                char dump[64];
                std::snprintf(dump, sizeof dump, "k2_ask_%s_%s_%s_rot%d", c == Charger ? "charger" : c == Bank ? "bank" : "selfpwr", name,
                              link ? "link" : "page", r);
                dump_panel(dump);
            }
            ui.set_rotation(0, t += 100);
        };
        if (c != SelfPowered)   // still running, nothing told yet: neither a device nor a verdict
            for (const bool link : {false, true}) {
                draw(link, "running");
                CHECK_COND(has("Asking") && has("for a sink side"));
                CHECK_COND(!has("Device read") && !has("standalone") && !has("no sink side"));
            }
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t((1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::Svids)) |
                                        (1u << int(pd::IdStep::Status)) | (1u << int(pd::IdStep::Revision)));
        g_stub.ident.skipped_mask = uint16_t((1u << int(pd::IdStep::Modes)) | (1u << int(pd::IdStep::SinkCap)));
        g_stub.ident.revision = 0x31200000u;
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x2717; g_stub.ident_identity.pid = 0;
        g_stub.ident_identity.vendor = "XIAOMI";
        g_stub.ident_svids[0] = 0x2717; g_stub.ident_num_svids = 1;
        g_stub.ident_ext.status.valid = true; g_stub.ident_ext.status.internal_temp_c = 42;
        g_stub.ext = g_stub.ident_ext;
        if (c == Bank) {   // no toggle seen and bit 29 clear: the answered Get_Sink_Cap is the only sign
            g_stub.ident.dual_role = pd::kIdDrpSinkPdo;
            g_stub.ident.ok_mask |= uint16_t(1u << int(pd::IdStep::SinkCap));
            g_stub.ident.num_sink_pdos = 1;
            g_stub.ident.sink_pdos[0] = 0x1A01912Cu;
        }
        draw(false, "done");
        CHECK_COND(has("Charger only, no sink side") == (c == Charger));
        CHECK_COND(has("XIAOMI") == (c != Charger));
        CHECK_COND(has("2717:0000") == (c != Charger));
        CHECK_COND(has("42C") == (c != Charger));
        CHECK_COND(has("SVIDs") == (c != Charger));
        if (c == Charger) {
            CHECK_COND(has("No sink") && !has("standalone") && !has("not asked"));
            CHECK_EQ(cp(ui).result_rows(), 1);
        }
        if (c == Bank) CHECK_COND(has("standalone") && has("Dual-role"));
        draw(true, "done");
        CHECK_COND(has("Charger only, no sink side") == (c == Charger));
        CHECK_COND(!has("Device read") || c == SelfPowered);
        if (c == Bank) CHECK_COND(has("Dual-role"));
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.self_powered = false; g_stub.ident_source = g_stub.ident_current = false; g_stub.ident_num_svids = 0;
        g_stub.ident = {}; g_stub.ident_identity = {}; g_stub.ident_ext = {}; g_stub.ext = {}; g_stub.sink = {}; g_stub.caps_this_attach = false;
    }
}

// The same inline setup but the sink answered (a GoodCRC / Request this attach): the verdict is Present, the
// Sink tab keeps its rows and the pop-up's Identify stays offered - the no-PD gate does not touch a PD link.
static void test_pd_present_keeps_identify_offered() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.caps.valid = true;
    g_stub.caps.rx_count = 50;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;                 // the sink answered this attach
    uint32_t t = 40000;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::Present));
    ui.goto_page(kConnTabAlias + 2, t += 100);
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    CHECK_EQ(int(cp(ui).pd_verdict()), int(pd::PdVerdict::Present));
    dump_panel("k2_pd_present_sink");
    CHECK_EQ(cp(ui).item(0).enabled, true);                // Ask device stays offered
}

// The inline VOOC monitor sees a live session behind the K2 (a phone that never talks PD): the Sink tab's no-PD body
// gets a third measured row, `VOOC live` (y 200..219; the raw words are the shell's), and loses it when the session ends.
static void test_sink_tab_no_pd_shows_the_raw_vooc_note() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.caps.valid = true;
    g_stub.caps.rx_count = 100;
    g_stub.pd_seen_attach = true;
    uint32_t t = 50000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    for (int i = 0; i < 4; i++) { g_stub.caps.rx_count++; ui.tick(t += 100); }
    for (int i = 0; i < 14; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);
    settle(ui, t);
    CHECK_EQ(int(cp(ui).pd_verdict()), int(pd::PdVerdict::None));
    CHECK_EQ(cp(ui).result_rows(), 2);                       // two rows only: Type-C, Draw
    g_stub.vooc.seen = true;
    g_stub.vooc.r82 = 0x6B;
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    dump_panel("k2_nopd_sink_vooc");
    CHECK_EQ(cp(ui).result_rows(), 3);                       // the VOOC note
    CHECK(nopd_row_value_is(2, "live", kDim));
    g_stub.vooc = {};
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    CHECK_EQ(cp(ui).result_rows(), 2);
    g_stub.vooc = {};
}

static void test_sink_tab_pd_body_shows_the_raw_vooc_note() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.caps.valid = true;
    g_stub.caps.rx_count = 50;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;                 // the sink answered: a PD link, not the no-PD body
    g_stub.vooc = {};
    uint32_t t = 60000;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);
    settle(ui, t);
    CHECK_EQ(int(cp(ui).pd_verdict()), int(pd::PdVerdict::Present));
    const int before = cp(ui).result_rows();
    CHECK(before >= 3 && before <= 8);                     // room for one more row
    g_stub.vooc.seen = true;
    g_stub.vooc.r82 = 0x6F;
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    dump_panel("k2_pd_sink_vooc");
    CHECK_EQ(cp(ui).result_rows(), before + 1);            // the VOOC row
    g_stub.vooc = {};
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 2);
    CHECK_EQ(cp(ui).result_rows(), before);                // the session ended: the row is gone at once
    g_stub.vooc = {};
}

// The place pages: Charger, Cable and Sink are this page locked to one slice. Plus/Minus never switch the slice; a page opens on its
// last action; BACK goes to the Overview, then to the ring.
static const char *ok_label(Ui &ui) { return ui.labels().b[static_cast<int>(Button::Ok)].shrt; }

static void test_single_tools_lock_one_tab() {
    Ui &ui = fresh_ui();
    ui.open_place(bench::Place::Cable, 20000);
    ui.tick(20050);
    CHECK_EQ(int(ui.menu()), int(Menu::Connection));
    CHECK_EQ(int(ui.page()), int(Page::Lines));                       // the Link ring page, entered
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
    CHECK_EQ(cp(ui).overview_mode(), true);                           // opens on 3-slice Overview focused on Cable
    CHECK_EQ(cp(ui).actions_mode(), false);
    CHECK_EQ(cp(ui).action_row(), -1);
    CHECK_STR(ok_label(ui), "Open");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Back)].shrt, "Back");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Back)].lng, "");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Minus)].shrt, "Up");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Minus)].lng, "");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Plus)].shrt, "Dn");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Plus)].lng, "");
    CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
    ui.on_button(Button::Plus, ButtonEvent::Long, 20075);              // Long Plus does nothing (hardware Rd safety)
    CHECK_EQ(cp(ui).overview_mode(), true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 20080);               // Short OK -> the Cable page
    ui.tick(20090);
    CHECK_EQ(cp(ui).actions_mode(), true);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Back)].shrt, "Back");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Back)].lng, "");
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_STR(ok_label(ui), "Read");
    ui.on_button(Button::Plus, ButtonEvent::Short, 20100);             // Dn: Save cable
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));                // never a tab switch
    CHECK_EQ(cp(ui).action_row(), 1);
    CHECK_STR(ok_label(ui), "Save");
    for (int i = 0; i < 10; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 20150 + i * 10);
    CHECK_EQ(cp(ui).action_row(), cp(ui).act_count() - 1);             // no facts to scroll: stops on the last action
    CHECK_STR(ok_label(ui), "Save");
    for (int i = 0; i < 10; i++) ui.on_button(Button::Minus, ButtonEvent::Short, 20300 + i * 10);
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_STR(ok_label(ui), "Read");
    ui.on_button(Button::Back, ButtonEvent::Short, 20450);             // Short Back -> back to 3-slice Overview
    ui.tick(20460);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(cp(ui).action_row(), -1);
    ui.on_button(Button::Back, ButtonEvent::Short, 20500);             // Short Back on Overview -> out to the ring, Pos::Link
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    CHECK_EQ(int(ui.menu()), int(Menu::Connection));

    ui.open_place(bench::Place::Charger, 21000);
    ui.tick(21050);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_STR(ok_label(ui), "Open");
    ui.on_button(Button::Ok, ButtonEvent::Short, 21055);               // Short OK -> the Charger page
    CHECK_EQ(cp(ui).actions_mode(), true);
    CHECK_EQ(cp(ui).action_row(), 0);                                  // row 0 = Reset & re-read
    CHECK_STR(ok_label(ui), "Reset");
    ui.on_button(Button::Minus, ButtonEvent::Short, 21060);
    CHECK_EQ(cp(ui).action_row(), 0);                                  // Actions page: stays clamped on row 0
    CHECK_STR(ok_label(ui), "Reset");
    ui.open_place(bench::Place::Device, 21100);                        // Device slice focused on Overview
    ui.tick(21150);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::Identify));       // standalone Sink: Ask device at row 0
    ui.on_button(Button::Ok, ButtonEvent::Short, 21160);               // Overview -> the Sink page
    CHECK_EQ(cp(ui).actions_mode(), true);
    CHECK_EQ(cp(ui).action_row(), 0);                                  // row 0: Ask device
    CHECK_STR(ok_label(ui), "Ask");
    ui.on_button(Button::Back, ButtonEvent::Short, 21180);             // Short Back -> the Overview
    CHECK_EQ(cp(ui).overview_mode(), true);
    ui.on_button(Button::Back, ButtonEvent::Short, 21200);
    CHECK_EQ(ui.ring_view(), true);                                    // Short Back on Overview leaves to the ring
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
}

// The ring opens the Link page (Home + 3 steps, then OK). The tools left it: Scan protocols opened by name belongs to Tools, and so
// does its BACK.
static void test_tools_rows_open_single_tools() {
    Ui &ui = fresh_ui();
    ui.open_place(bench::Place::Meter, 20000);
    ui.on_button(Button::Back, ButtonEvent::Short, 20010);             // Home entered -> the ring on Home
    CHECK_EQ(ui.ring_view(), true);
    (void)ring_to(ui, ring::Pos::Link, 20100, 10);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    CHECK_EQ(cp(ui).overview_mode(), true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 20500);               // enter Link Overview
    CHECK_EQ(on_pd(ui), 1);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
    ui.on_button(Button::Back, ButtonEvent::Short, 20600);
    CHECK_EQ(ui.ring_view(), true);                                    // Overview -> out to the ring

    ui.goto_page(uint8_t(Page::ChargerTest), 24400);
    CHECK_EQ(int(ui.page()), int(Page::ChargerTest));
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    ui.on_button(Button::Back, ButtonEvent::Short, 24500);
    CHECK_EQ(int(ui.menu()), int(Menu::Tools));
    CHECK_EQ(ui.ring_view(), false);
    for (const Menu m : {Menu::Spoof, Menu::Cards, Menu::LoopProbe, Menu::PdSpec, Menu::Twin}) {   // by name, as before
        if (!ui.goto_page(kMenuPageBase + uint8_t(m), 25000)) continue;
        CHECK_EQ(int(ui.menu()), int(m));
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    }
}

// Hardware 2026-11-15 (OnePlus 120 W, charger test SVOOC ceiling stage, PD-silent legacy session, no contract): the adapter
// answered the K2's SuperVOOC trigger by raising VBUS (4.93 V -> 6.90 V in 20 ms) and the Link took that rise for a sink
// behind the K2 (cause Rise): Rd off, the stage aborted, the brick dropped VBUS. The trigger's own ramp is the K2's doing.
static void test_svooc_trigger_rise_is_not_a_sink() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1; g_stub.pm.vbus_mv = 5270; g_stub.pm.current_ma = 0;
    uint32_t t = 20000;
    for (int i = 0; i < 5; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    g_stub.svooc_run = true;                           // the guarded trigger holds D+/D-
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    g_stub.pm.vbus_mv = 4931; ui.tick(t += 20);        // the dip before the ramp
    for (int mv : {6903, 7879, 7965, 7983}) { g_stub.pm.vbus_mv = mv; ui.tick(t += 20); }
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    g_stub.svooc_run = false;                          // the exit: VBUS back at 5 V inside the hold
    g_stub.pm.vbus_mv = 5100;
    for (int i = 0; i < 5; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    // A rise nobody on this side asked for latches nothing either (user decision 2026-11-15); a load does.
    for (int i = 0; i < 300; i++) ui.tick(t += 100);
    g_stub.pm.vbus_mv = 9000;
    for (int i = 0; i < 30; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    g_stub.pm.current_ma = 400;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
    g_stub.pm.current_ma = 0;
    g_stub.pm.vbus_mv = 5000; g_stub.cc = 0;
}

static void test_device_place_inline_interrogate_and_readout() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    uint32_t t = 21000;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);   // Sink Spec
    settle(ui, t);
    const int before_rows = cp(ui).result_rows();
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);    // row 1 = Ask device
    // First press arms confirmation ("OK again resets the link")
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.iq_starts, 0);
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "OK again resets the link");
    // Second press starts inline interrogation
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.iq_starts, 1);
    CHECK_EQ(g_stub.iq_running, true);
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Asking device...");
    // Populate full answers and finish interrogation
    g_stub.iq_running = false;
    g_stub.iq_status.phase = pd::IqPhase::Done;
    g_stub.iq_status.ok_mask = pd::iq_bit(pd::IqStep::Identity) | pd::iq_bit(pd::IqStep::SinkCap) |
                               pd::iq_bit(pd::IqStep::SinkCapExt) | pd::iq_bit(pd::IqStep::Revision) |
                               pd::iq_bit(pd::IqStep::BatteryCap) | pd::iq_bit(pd::IqStep::BatteryStatus) |
                               pd::iq_bit(pd::IqStep::MfrInfo) | pd::iq_bit(pd::IqStep::BattMfrInfo) |
                               pd::iq_bit(pd::IqStep::Status) | pd::iq_bit(pd::IqStep::Svids) |
                               pd::iq_bit(pd::IqStep::EprSinkCap);
    g_stub.iq_status.id.valid = true; g_stub.iq_status.id.vid = 0x18D1; g_stub.iq_status.id.pid = 0x4EE7; g_stub.iq_status.id.vendor = "Google";
    g_stub.iq_status.mfr.valid = true; std::strcpy(g_stub.iq_status.mfr.name, "Google LLC");
    g_stub.iq_status.revision = 0x31200000u;
    g_stub.iq_status.sink_ext_len = 24;
    g_stub.iq_status.sink_ext[8] = 1; g_stub.iq_status.sink_ext[9] = 2;
    g_stub.iq_status.sink_ext[16] = 0x01; g_stub.iq_status.sink_ext[17] = 0x23;
    g_stub.iq_status.sink_ext[18] = 15; g_stub.iq_status.sink_ext[19] = 27; g_stub.iq_status.sink_ext[20] = 37;
    g_stub.iq_status.battery.valid = true; g_stub.iq_status.battery.design_dwh = 195; g_stub.iq_status.battery.last_full_dwh = 186;
    g_stub.iq_status.battery_status.valid = true; g_stub.iq_status.battery_status.present = true;
    g_stub.iq_status.battery_status.charging = 0; g_stub.iq_status.battery_status.present_dwh = 149;
    g_stub.iq_status.batt_mfr.valid = true; g_stub.iq_status.batt_mfr.vid = 0x18D1; g_stub.iq_status.batt_mfr.pid = 0x0001;
    std::strcpy(g_stub.iq_status.batt_mfr.name, "ATL-4800mAh");
    g_stub.iq_status.status.valid = true; g_stub.iq_status.status.internal_temp_c = 34;
    g_stub.iq_status.status.temp_status = 1; g_stub.iq_status.status.present_input = 0x02;
    g_stub.iq_status.num_svids = 2; g_stub.iq_status.svids[0] = 0xFF01; g_stub.iq_status.svids[1] = 0x18D1;
    g_stub.iq_status.num_epr_pdos = 9;
    settle(ui, t);
    open_facts(ui, t);
    CHECK_STR(std::string(cp(ui).status_line()).c_str(), "Device read");
    // Mfr, Rev, PDP, Sink, Batt, Health, Bat mfr (two rows), Status, SVIDs, EPR all added (+11 rows) with zero truncation
    CHECK_EQ(cp(ui).result_rows(), before_rows + 11);   // the battery maker's name takes its own row
    auto row_visible_is = [&](int row_idx, const char *val, uint16_t ink = kText) {
        while (cp(ui).window_first() > row_idx) {
            ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);
            settle(ui, t);
        }
        for (int k = 0; k < 64 && cp(ui).window_first() + cp(ui).fact_slots() <= row_idx; k++) {
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
            settle(ui, t);
        }
        return row_value_is(row_idx - cp(ui).window_first(), val, ink);
    };
    CHECK(row_visible_is(before_rows + 2, "SPR 27/37W PPS AVS"));
    CHECK(row_visible_is(before_rows + 3, "FW1 HW2 VBUS 1bat"));
    CHECK(row_visible_is(before_rows + 6, "18D1:0001"));
    CHECK(row_visible_is(before_rows + 7, "ATL-4800mAh"));
    dump_panel("device_mfr_rows");
    CHECK(row_visible_is(before_rows + 8, "34C Ext"));
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

static void test_device_place_inline_interrogate_with_sink_pdos() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    uint32_t t = 21000;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);   // Sink Spec
    settle(ui, t);
    const int before_rows = cp(ui).result_rows();   // includes Caps: Not seen (1 row)
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);    // row 1 = Ask device
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);      // arm
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);      // confirm
    g_stub.iq_running = false;
    g_stub.iq_status.phase = pd::IqPhase::Done;
    g_stub.iq_status.ok_mask = pd::iq_bit(pd::IqStep::Identity) | pd::iq_bit(pd::IqStep::SinkCap) |
                               pd::iq_bit(pd::IqStep::SinkCapExt) | pd::iq_bit(pd::IqStep::Revision) |
                               pd::iq_bit(pd::IqStep::BatteryCap) | pd::iq_bit(pd::IqStep::BatteryStatus) |
                               pd::iq_bit(pd::IqStep::MfrInfo) | pd::iq_bit(pd::IqStep::BattMfrInfo) |
                               pd::iq_bit(pd::IqStep::Status) | pd::iq_bit(pd::IqStep::Svids) |
                               pd::iq_bit(pd::IqStep::EprSinkCap);
    g_stub.iq_status.id.valid = true; g_stub.iq_status.id.vid = 0x18D1; g_stub.iq_status.id.pid = 0x4EE7; g_stub.iq_status.id.vendor = "Google";
    g_stub.iq_status.num_sink_pdos = 3;
    g_stub.iq_status.sink_pdos = {0x3601912Cu, 0x0002D12Cu, 0xC0DC323Cu, 0, 0, 0, 0};   // 5V 3A, 9V 3A, PPS 5-11V 3A
    g_stub.iq_status.mfr.valid = true; std::strcpy(g_stub.iq_status.mfr.name, "Google LLC");
    g_stub.iq_status.revision = 0x31200000u;
    g_stub.iq_status.sink_ext_len = 24;
    g_stub.iq_status.sink_ext[8] = 2; g_stub.iq_status.sink_ext[9] = 1;
    g_stub.iq_status.sink_ext[17] = 0x2B;   // PPS | AVS | VBUS | Batt
    g_stub.iq_status.sink_ext[19] = 27; g_stub.iq_status.sink_ext[20] = 37; g_stub.iq_status.sink_ext[23] = 100;
    g_stub.iq_status.battery.valid = true; g_stub.iq_status.battery.design_dwh = 195; g_stub.iq_status.battery.last_full_dwh = 186;
    g_stub.iq_status.battery_status.valid = true; g_stub.iq_status.battery_status.present = true;
    g_stub.iq_status.battery_status.charging = 0; g_stub.iq_status.battery_status.present_dwh = 149;
    g_stub.iq_status.batt_mfr.valid = true; g_stub.iq_status.batt_mfr.vid = 0x04A9; g_stub.iq_status.batt_mfr.pid = 0x5678;
    g_stub.iq_status.status.valid = true; g_stub.iq_status.status.internal_temp_c = 42;
    g_stub.iq_status.status.temp_status = 2; g_stub.iq_status.status.present_input = 0x06; g_stub.iq_status.status.event_flags = 0x08;
    g_stub.iq_status.num_svids = 2; g_stub.iq_status.svids[0] = 0xFF01; g_stub.iq_status.svids[1] = 0x18D1;
    g_stub.iq_status.num_epr_pdos = 9;
    settle(ui, t);
    open_facts(ui, t);
    // Caps: Not seen (1 row) -> grouped Fixed (1 row) + PPS (1 row) (+1 net), plus Mfr, Rev, PDP, Sink, Batt, Health, Bat mfr, Status, SVIDs, EPR (+10) = +11 rows
    CHECK_EQ(cp(ui).result_rows(), before_rows + 11);
    auto row_visible_is = [&](int row_idx, const char *val, uint16_t ink = kText) {
        while (cp(ui).window_first() > row_idx) {
            ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);
            settle(ui, t);
        }
        for (int k = 0; k < 64 && cp(ui).window_first() + cp(ui).fact_slots() <= row_idx; k++) {
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
            settle(ui, t);
        }
        return row_value_is(row_idx - cp(ui).window_first(), val, ink);
    };
    CHECK(row_visible_is(before_rows + 3, "SPR 37W EPR 100W"));
    CHECK(row_visible_is(before_rows + 4, "FW2 HW1 VBUS Batt"));
    CHECK(row_visible_is(before_rows + 7, "04A9:5678"));
    CHECK(row_visible_is(before_rows + 8, "42C Warn OVP AC", kError));
    // Scroll through the remaining rows so every row is painted and checked for truncation
    for (int i = 0; i < 4; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); settle(ui, t); }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

static void test_device_place_standalone_and_self_powered_identify() {
    {   // Standalone DRP Identify: Rp toggling, !request_seen, identify_current() == true
        Ui &ui = fresh_ui();
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        g_stub.caps.valid = false; g_stub.caps_this_attach = false;
        uint32_t t = 12000;
        for (; t <= 13400; t += 100) {
            set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0);
            ui.tick(t);
        }
        CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t((1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::SinkCap)) |
                                        (1u << int(pd::IdStep::Revision)) | (1u << int(pd::IdStep::BatCap)) |
                                        (1u << int(pd::IdStep::BatStatus)));
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x18D1; g_stub.ident_identity.pid = 0x4EE7;
        g_stub.ident_identity.vendor = "Google";
        g_stub.ident.num_sink_pdos = 3;
        g_stub.ident.sink_pdos = {0x3601912Cu, 0x0002D12Cu, 0xC0DC323Cu, 0, 0, 0, 0};
        g_stub.ident.revision = 0x31200000u;
        g_stub.ident_ext.battery.valid = true; g_stub.ident_ext.battery.design_dwh = 195; g_stub.ident_ext.battery.last_full_dwh = 150;
        g_stub.ident_ext.battery_status.valid = true; g_stub.ident_ext.battery_status.present = true;
        g_stub.ident_ext.battery_status.charging = 0; g_stub.ident_ext.battery_status.present_dwh = 120;
        ui.goto_page(kConnTabAlias + 2, t += 100);
        settle(ui, t);
        open_facts(ui, t);
        settle(ui, t);
        // Report card rows only: ID, Fixed, PPS, Rev, Batt, Health (6 rows; no Request/Pwr/USB noise)
        CHECK_EQ(cp(ui).result_rows(), 6);
        CHECK(!row_value_is(0, "n/a"));
        CHECK(!row_value_is(1, "none seen", kFaint));
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        // The same Identify marked it dual-role and read its Sink_Capabilities_Extended: Role, PDP and Sink rows
        // (the existing SKEDB rows, fed from Identify when no inline interrogation ran).
        g_stub.ident.dual_role = pd::kIdDrpToggle | pd::kIdDrpSinkPdo;
        g_stub.ident.ok_mask = uint16_t(g_stub.ident.ok_mask | (1u << int(pd::IdStep::SinkCapExt)));
        g_stub.ident.sink_ext_len = 24;
        g_stub.ident.sink_ext = {};
        g_stub.ident.sink_ext[17] = 0x0B;   // PPS | VBUS | Batt
        g_stub.ident.sink_ext[18] = 5; g_stub.ident.sink_ext[19] = 60; g_stub.ident.sink_ext[20] = 100;
        ui.tick(t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).result_rows(), 9);   // + Role, PDP, Sink
        auto visible_is = [&](int row_idx, const char *val) {
            for (int k = 0; k < 64 && cp(ui).window_first() + cp(ui).fact_slots() <= row_idx; k++) {
                ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
                settle(ui, t);
            }
            return row_value_is(row_idx - cp(ui).window_first(), val);
        };
        auto dump = [&](int n) {   // K2_DUMP: the Sink tab of the bank as panel files (tools/panel2png.py)
            if (const char *dir = std::getenv("K2_DUMP")) {
                char path[4096];
                std::snprintf(path, sizeof path, "%s/k2_drp_bank_%d.panel", dir, n);
                if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
            }
        };
        CHECK(visible_is(4, "Dual-role"));
        dump(0);
        CHECK(visible_is(5, "SPR 60/100W PPS"));
        CHECK(visible_is(6, "VBUS Batt"));
        dump(1);
        for (uint8_t rot = 1; rot < rotations(); rot++) {   // the new rows in every rotation (no cut: the trunc log below)
            ui.set_rotation(rot, t += 100);
            settle(ui, t);
            dump(1 + rot);
        }
        ui.set_rotation(0, t += 100);
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.ident = pd::IdStatus{};
    }
    {   // Self-powered Identify: self_powered == true, identify_current() == true
        Ui &ui = fresh_ui();
        g_stub.self_powered = true;
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        uint32_t t = 20000;
        for (int i = 0; i < 5; i++) ui.tick(t += 100);
        ui.goto_page(kConnTabAlias + 2, t += 100);
        settle(ui, t);
        open_facts(ui, t);
        settle(ui, t);
        CHECK_EQ(cp(ui).result_rows(), 3);   // pre-Identify: ID: K2, Sink: K2 (sink mode OK), USB
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t((1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::SinkCap)) |
                                        (1u << int(pd::IdStep::Revision)) | (1u << int(pd::IdStep::BatCap)) |
                                        (1u << int(pd::IdStep::BatStatus)));
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x18D1; g_stub.ident_identity.pid = 0x4EE7;
        g_stub.ident_identity.vendor = "Google";
        g_stub.ident.num_sink_pdos = 2;
        g_stub.ident.sink_pdos = {0x3601912Cu, 0xC0DC323Cu, 0, 0, 0, 0, 0};
        g_stub.ident.revision = 0x31200000u;
        g_stub.ident_ext.battery.valid = true; g_stub.ident_ext.battery.design_dwh = 195; g_stub.ident_ext.battery.last_full_dwh = 186;
        g_stub.ident_ext.battery_status.valid = true; g_stub.ident_ext.battery_status.present = true;
        g_stub.ident_ext.battery_status.charging = 0; g_stub.ident_ext.battery_status.present_dwh = 149;
        settle(ui, t);
        // Report card rows only: ID, Fixed, PPS, Rev, Batt, Health (6 rows; no Request/Pwr/USB/K2 noise)
        CHECK_EQ(cp(ui).result_rows(), 6);
        CHECK(!row_value_is(0, "K2", kFaint));
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        // pd attach, then Identify: no toggle seen, but it answered Get_Sink_Cap while sourcing and read its SKEDB
        g_stub.ident.dual_role = pd::kIdDrpSinkPdo;
        g_stub.ident.sink_ext_len = 24;
        g_stub.ident.sink_ext = {};
        g_stub.ident.sink_ext[17] = 0x02;   // VBUS powered
        g_stub.ident.sink_ext[19] = 27; g_stub.ident.sink_ext[20] = 45;
        ui.tick(t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).result_rows(), 9);   // + Role, PDP, Sink; the pre-Identify "Sink: K2" row stays gone
        while (cp(ui).window_first() + cp(ui).fact_slots() <= 6) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); settle(ui, t); }
        CHECK(row_value_is(4 - cp(ui).window_first(), "Dual-role"));
        CHECK(row_value_is(5 - cp(ui).window_first(), "SPR 27/45W"));
        CHECK(row_value_is(6 - cp(ui).window_first(), "VBUS"));
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_drp_selfpwr.panel", dir);
            if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
        }
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.ident = pd::IdStatus{};
    }
}

// One page: the actions, the facts under them. Dn past the last action gives the actions' rows to the facts and scrolls them; Up at
// their top, or OK, brings the actions back.
static void test_place_actions_then_facts() {
    {   // an empty Cable page: no facts to scroll, Dn stops on the last action
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        ui.goto_page(kConnTabAlias + 1, t);
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_EQ(cp(ui).result_rows(), 0);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(ui.list_state().count, cp(ui).act_count());
        for (int i = 0; i < 6; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).action_row(), cp(ui).act_count() - 1);
        CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);
    }

    // A read cable with more facts than the room under the actions.
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100;
    g_stub.cable_ans = emk_variant::answered_from(2, 1);
    g_stub.cable_seq++;
    uint32_t t = 51000;
    ui.tick(t);
    const int scans = g_stub.scans;
    ui.goto_page(kConnTabAlias + 1, t += 100);
    settle(ui, t);
    const int res = cp(ui).result_rows(), last = cp(ui).act_count() - 1;
    CHECK(res >= 8);                                 // the read is on the page at once, nothing asked again
    CHECK_EQ(g_stub.scans, scans);
    CHECK_EQ(cp(ui).actions_mode(), true);
    CHECK(cp(ui).fact_slots() >= 4 && cp(ui).fact_slots() < res);
    const int16_t y = cp(ui).facts_y();
    for (int i = 0; i < last; i++) {                 // a cursor step moves no fact
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).facts_y(), y);
        CHECK_EQ(cp(ui).window_first(), 0);
    }
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, false);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).facts_mode(), true);
    CHECK_EQ(cp(ui).fact_slots(), ConnectionPage::kPlaceRows);
    CHECK_EQ(cp(ui).window_first(), 0);
    CHECK_STR(ok_label(ui), "Actions");
    CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
    const int end = std::max(0, res - ConnectionPage::kPlaceRows);
    for (int f = 1; f <= end + 1; f++) {             // one row a press, then it stops
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).window_first(), std::min(f, end));
    }
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);
    for (int f = end - 1; f >= 0; f--) {
        ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).window_first(), f);
    }
    CHECK_EQ(cp(ui).facts_mode(), true);
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);   // Up at the top: the last action
    settle(ui, t);
    CHECK_EQ(cp(ui).action_row(), last);
    const std::vector<uint16_t> back = frame();
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);      // OK brings the actions back too, and runs none
    settle(ui, t);
    CHECK_EQ(cp(ui).action_row(), last);
    CHECK_EQ(int(ui.menu()), int(Menu::Connection));
    CHECK(frame() == back);
    // BACK goes to the Overview, from the facts as from the actions.
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    CHECK_EQ(cp(ui).facts_mode(), true);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(cp(ui).action_row(), -1);
    CHECK_EQ(ui.list_state().count, 0);
    g_stub.em = {}; g_stub.cable_ans = {};
}

// A list that changes under the user: the cursor stays on its action, the scrolled facts on their row.
static void test_changing_lists_keep_their_place() {
    {   // Sink: a load comes inline, Reset & re-read appears over Ask device
        Ui &ui = fresh_ui();
        uint32_t t = open_and_settle(ui, kConnTabAlias + 2, 20000);
        CHECK_EQ(int(cp(ui).item(cp(ui).action_row()).act), int(conn::Act::Identify));
        make_inline(ui, t += 100);
        settle(ui, t += 300);
        CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::ResetLink));
        CHECK_EQ(cp(ui).action_row(), 1);
        CHECK_EQ(int(cp(ui).item(1).act), int(conn::Act::Identify));
    }
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.caps_this_attach = true;
    ui.goto_page(kConnTabAlias, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_EQ(g_panel[cp(ui).facts_y() * LCD_WIDTH + kOppRailThickness + 20], kRule);   // a hairline between the actions and the facts
    open_facts(ui, t);
    CHECK_EQ(cp(ui).facts_mode(), true);
    CHECK_EQ(cp(ui).window_first(), 0);
    const auto new_offer = [&](uint32_t mv) {   // a level with a current of its own: one more row at the top of the list
        g_stub.caps.pdos[g_stub.caps.num_pdos] = {pd::PdoType::Fixed, uint16_t(mv), uint16_t(mv), uint16_t(mv / 10), 0, mv * mv / 10000};
        g_stub.caps.num_pdos++;
        g_stub.caps.rx_count++;
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        settle(ui, t);
    };
    const int rows = cp(ui).result_rows();
    new_offer(15000);
    CHECK_EQ(cp(ui).result_rows(), rows + 1);
    CHECK_EQ(cp(ui).window_first(), 0);              // at the top: the new row shows
    CHECK(cp(ui).result_rows() > ConnectionPage::kPlaceRows + 1);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).window_first(), 2);
    const auto body = [] {
        std::vector<uint16_t> v;
        for (int y = kit::kPlaceListY; y < kit::kPlaceListY + 9 * 21; y++)
            for (int x = kOppRailThickness; x < kOppRailThickness + 200; x++) v.push_back(g_panel[y * LCD_WIDTH + x]);   // not the thumb
        return v;
    };
    const auto before = body();
    new_offer(20000);
    CHECK_EQ(cp(ui).window_first(), 3);              // one row came in above
    CHECK(body() == before);                         // and the user still reads the same rows
    g_stub.caps.num_pdos -= 1;                       // a cut takes it away again
    g_stub.caps.rx_count++;
    for (int i = 0; i < 60; i++) ui.tick(t += 100);  // and the pop-up about the cut is over
    settle(ui, t);
    CHECK_EQ(cp(ui).window_first(), 2);
    CHECK(body() == before);
    g_stub.caps = {};
}

static void test_cable_identity_positive_chips_and_no_trunc() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.epr_capable = false;
    em.vid = 0x2E99; em.vendor_str = "Baseus"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100;
    uint32_t t = 51000;
    ui.tick(t);
    ui.goto_page(kConnTabAlias + 1, t += 100);
    settle(ui, t);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    // Verify the painted identity header matches positive chips only ([100W] [2.0]) and NOT "no EPR".
    const Surface s = ui.context().screen;
    const int bw = s.w, bh = kit::kPlaceListY - kit::kIdY, by = kit::kIdY;
    std::vector<uint16_t> orig(size_t(bw * bh));
    for (int y = 0; y < bh; y++)
        std::memcpy(&orig[size_t(y * bw)], &g_panel[size_t((by + y) * LCD_WIDTH + s.x)], size_t(bw) * sizeof(uint16_t));

    auto matches_ident = [&](const kit::Ident &id) -> bool {
        uint32_t sig = 0;
        kit::paint_ident(s, id, true, sig);
        bool eq = true;
        for (int y = 0; y < bh && eq; y++)
            if (std::memcmp(&orig[size_t(y * bw)], &g_panel[size_t((by + y) * LCD_WIDTH + s.x)], size_t(bw) * sizeof(uint16_t)) != 0)
                eq = false;
        for (int y = 0; y < bh; y++)
            std::memcpy(&g_panel[size_t((by + y) * LCD_WIDTH + s.x)], &orig[size_t(y * bw)], size_t(bw) * sizeof(uint16_t));
        return eq;
    };

    kit::Ident expected;
    expected.name = text::conn::kSliceTagCable;
    expected.dim = ui.link().cable_stale();
    expected.head.put("5A 20V");
    expected.add("100W", kit::Ident::Plain);
    expected.add("2.0", kit::Ident::Outline);
    expected.line.put("2E99:0000 Baseus, passive");
    CHECK(matches_ident(expected));

    kit::Ident with_no_epr;
    with_no_epr.name = text::conn::kSliceTagCable;
    with_no_epr.dim = ui.link().cable_stale();
    with_no_epr.head.put("5A 20V");
    with_no_epr.add("100W", kit::Ident::Plain);
    with_no_epr.add("no EPR", kit::Ident::Outline);
    with_no_epr.line.put("2E99:0000 Baseus, passive");
    CHECK(!matches_ident(with_no_epr));

    g_stub.em = {};
}

// An e-marker may declare VID 0 (a placeholder, pd::real_vid): the header's ID line and the ID row never print 0000:0000.
static void test_cable_with_vid_0_shows_no_zero_ids() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    pd::Emarker &em = g_stub.em;
    em.valid = true; em.vid = 0; em.pid = 0; em.vendor_str = "Unknown"; em.speed_str = "USB 2.0"; em.latency_str = "<10 ns (~1 m)";
    em.max_current_a = 5; em.max_voltage_v = 20; em.max_power_w = 100;
    uint32_t t = 51000;
    ui.tick(t);
    ui.goto_page(kConnTabAlias + 1, t += 100);
    settle(ui, t);
    const Surface s = ui.context().screen;
    const int bw = s.w, bh = kit::kPlaceListY - kit::kIdY, by = kit::kIdY;
    std::vector<uint16_t> orig(size_t(bw * bh));
    for (int y = 0; y < bh; y++)
        std::memcpy(&orig[size_t(y * bw)], &g_panel[size_t((by + y) * LCD_WIDTH + s.x)], size_t(bw) * sizeof(uint16_t));
    auto header_is = [&](const char *line) {
        kit::Ident want;
        want.name = text::conn::kSliceTagCable;
        want.dim = ui.link().cable_stale();
        want.head.put("5A 20V");
        want.add("100W", kit::Ident::Plain);
        want.add("2.0", kit::Ident::Outline);
        want.line.put(line);
        uint32_t sig = 0;
        kit::paint_ident(s, want, true, sig);
        bool eq = true;
        for (int y = 0; y < bh; y++) {
            eq = eq && !std::memcmp(&orig[size_t(y * bw)], &g_panel[size_t((by + y) * LCD_WIDTH + s.x)], size_t(bw) * sizeof(uint16_t));
            std::memcpy(&g_panel[size_t((by + y) * LCD_WIDTH + s.x)], &orig[size_t(y * bw)], size_t(bw) * sizeof(uint16_t));
        }
        return eq;
    };
    CHECK(header_is("ID none, passive"));
    dump_panel("k2_cable_vid0_header");
    show(ui, 1, t);
    CHECK(row_value_is(0, "none", kFaint));
    dump_panel("k2_cable_vid0_rows");
    g_stub.em = {};
}

// An identified device with VID 0 or FFFF shows no ids anywhere: the two placeholders paint the same frames, on the
// overview and on the device's own place.
static void test_device_with_a_placeholder_vid_shows_no_ids() {
    std::vector<uint16_t> seen[2];
    for (int k = 0; k < 2; k++) {
        Ui &ui = fresh_ui();
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        g_stub.caps.valid = false; g_stub.caps_this_attach = false;
        uint32_t t = 12000;
        for (; t <= 13400; t += 100) {
            set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0);
            ui.tick(t);
        }
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t(1u << int(pd::IdStep::Identity));
        const uint16_t vid = k ? 0xFFFF : 0;
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = vid; g_stub.ident_identity.pid = vid;
        g_stub.ident_identity.vendor = "";
        g_stub.ident.revision = 0x31200000u;
        for (const int tab : {0, 2}) {
            ui.goto_page(kConnTabAlias + tab, t += 100);
            settle(ui, t);
            const auto f = frame();
            seen[k].insert(seen[k].end(), f.begin(), f.end());
        }
    }
    CHECK(seen[0] == seen[1]);
    g_stub.ident_identity = {};
    g_stub.ident_current = false;
}

static void test_device_place_telemetry_rows_and_live_repaints() {
    // 1. Live updates to ext.status, ext.batt_mfr, and iq.sink_ext trigger immediate repaints via dev_sig.
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    uint32_t t = 21000;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);
    settle(ui, t);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);    // row 1 = Ask device
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    g_stub.iq_running = false;
    g_stub.iq_status.phase = pd::IqPhase::Done;
    g_stub.iq_status.ok_mask = pd::iq_bit(pd::IqStep::SinkCapExt);
    g_stub.iq_status.sink_ext_len = 24;
    g_stub.iq_status.sink_ext[18] = 15;
    g_stub.iq_status.sink_ext[20] = 45;   // SPR 45W min 15 (spr_op == 0, epr_max == 0)
    settle(ui, t);
    open_facts(ui, t);
    const int base_rows = cp(ui).result_rows();   // includes PDP ("SPR 45W min 15"), no Sink/Bat mfr/Status yet
    auto row_visible_is = [&](int row_idx, const char *val, uint16_t ink = kText) {
        while (cp(ui).window_first() > row_idx) { ui.on_button(Button::Minus, ButtonEvent::Short, t += 100); settle(ui, t); }
        for (int k = 0; k < 64 && cp(ui).window_first() + cp(ui).fact_slots() <= row_idx; k++) {
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); settle(ui, t);
        }
        return row_value_is(row_idx - cp(ui).window_first(), val, ink);
    };
    CHECK(row_visible_is(base_rows - 1, "SPR 45W min 15"));

    // Updating iq.sink_ext bytes (load_step + AC + 2bat) repaints immediately without any other state change.
    g_stub.iq_status.sink_ext[11] = 1;
    g_stub.iq_status.sink_ext[16] = 0x05;
    g_stub.iq_status.sink_ext[17] = 0x04;
    settle(ui, t);
    CHECK_EQ(cp(ui).result_rows(), base_rows + 1);
    CHECK(row_visible_is(base_rows, "AC 2bat 500mA/us"));

    // Updating ext.batt_mfr and ext.status triggers immediate repaints and handles <2C/Int, Warn, OTP deduplication, Norm.
    g_stub.ext.batt_mfr.valid = true;
    std::strcpy(g_stub.ext.batt_mfr.name, "VeryLongBatteryVendorName26");
    g_stub.ext.status.valid = true;
    g_stub.ext.status.internal_temp_c = 1;
    g_stub.ext.status.present_input = 0x10;
    settle(ui, t);
    CHECK_EQ(cp(ui).result_rows(), base_rows + 4);
    CHECK(row_visible_is(base_rows + 1, "VeryLongBatteryVend"));   // a name past one row runs on, never cut
    CHECK(row_visible_is(base_rows + 2, "orName26"));
    CHECK(row_visible_is(base_rows + 3, "<2C Int"));

    g_stub.ext.status.internal_temp_c = 0;
    g_stub.ext.status.temp_status = 1;
    g_stub.ext.status.present_input = 0x06;
    settle(ui, t);
    CHECK(row_visible_is(base_rows + 3, "Norm AC"));

    g_stub.ext.status.internal_temp_c = 40;
    g_stub.ext.status.temp_status = 2;
    g_stub.ext.status.present_input = 0x08;
    settle(ui, t);
    CHECK(row_visible_is(base_rows + 3, "40C Warn Batt", kCaution));

    // temp_status == 3 + event_flags OTP (0x04) must not duplicate "OTP".
    g_stub.ext.status.internal_temp_c = 125;
    g_stub.ext.status.temp_status = 3;
    g_stub.ext.status.event_flags = 0x0E;
    g_stub.ext.status.present_input = 0x1A;
    settle(ui, t);
    CHECK(row_visible_is(base_rows + 3, "125C OTP OCP OVP", kError));

    // 2. Standalone Identify also surfaces id_ext.batt_mfr and id_ext.status and updates immediately.
    Ui &ui2 = fresh_ui();
    g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
    g_stub.caps.valid = false; g_stub.caps_this_attach = false;
    uint32_t t2 = 12000;
    for (; t2 <= 13400; t2 += 100) {
        set_cc(0, (t2 / 100) % 2 == 0 ? 3300 : 0);
        ui2.tick(t2);
    }
    g_stub.ident_current = true;
    g_stub.ident.state = pd::IdState::Done;
    g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x18D1; g_stub.ident_identity.pid = 0x4EE7;
    g_stub.ident_ext.batt_mfr.valid = true; g_stub.ident_ext.batt_mfr.vid = 0x04A9; g_stub.ident_ext.batt_mfr.pid = 0x1234;
    g_stub.ident_ext.status.valid = true; g_stub.ident_ext.status.internal_temp_c = 29; g_stub.ident_ext.status.present_input = 0x02;
    ui2.goto_page(kConnTabAlias + 2, t2 += 100);
    settle(ui2, t2);
    open_facts(ui2, t2);
    settle(ui2, t2);
    CHECK_EQ(cp(ui2).result_rows(), 3);   // ID, Bat mfr, Status
    CHECK(row_value_is(1, "04A9:1234"));
    CHECK(row_value_is(2, "29C Ext"));

    g_stub.ident_ext.status.temp_status = 3;
    settle(ui2, t2);
    CHECK(row_value_is(2, "29C OTP Ext", kError));
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// A cable record the page holds (what the Cable overview shows): the K2 read it earlier.
static void hold_cable(Ui &ui, uint32_t t) {
    g_stub.em = {};
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
    g_stub.em.max_current_a = 3; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 60;
    g_stub.cable_seq++;
    ui.tick(t += 100);
    held::poll(t += 10, false);
}

// Read e-marker on an attached charger that gives no VCONN answer: the CC cycle that re-queries SOP' would kill a K2 the charger
// powers, so it asks first (REBOOT CHARGER); a host-powered K2 cycles at once.
static int count_px(int y0, int y1, int x0, int x1, uint16_t col);
static void emk_miss_scene(Ui &ui, uint32_t &t, bool self_powered) {
    attach_charger(ui, t);
    g_stub.pin = 2;                       // Rd pinned on CC2 (a Plus boot): the VCONN read
    g_stub.usb_configured = !self_powered;  // no USB host: the charger's VBUS feeds the K2
    g_stub.em = {};
    g_stub.scan_result = false;
    g_stub.emk_cycles = 0;
    ui.goto_page(kConnTabAlias + 1, t += 100);              // Cable Spec
    settle(ui, t);
    CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::ReadCable));
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);   // Read e-marker: VCONN, no answer
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
}

static void test_emarker_reboot_alert() {
    {   // self-powered miss: the alert, no cycle yet; the miss is recorded
        Ui &ui = fresh_ui();
        uint32_t t = 40000;
        emk_miss_scene(ui, t, true);
        CHECK_EQ(cp(ui).reboot_ask(), true);
        CHECK_EQ(g_stub.emk_cycles, 0);
        CHECK_EQ(int(ui.context().em_scanned), 1);
        CHECK_EQ(int(ui.context().em_found), 0);
        const Strip s = cp(ui).labels();
        CHECK_EQ(int(s[Button::Ok]), int(sl::Go));
        CHECK_EQ(int(s[Button::Back]), int(sl::Back));
        CHECK_EQ(int(s[Button::Minus]), int(sl::None));
        CHECK_EQ(int(s[Button::Plus]), int(sl::None));
        CHECK_EQ(label_violation(resolve(s)) == nullptr, true);
        settle(ui, t);
        const int amber = count_px(kit::kBodyY, kit::kBodyY + kit::kAlertH, kOppRailThickness, LCD_WIDTH, kCaution);
        CHECK(amber > 0);
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);   // +/- do nothing on the alert
        ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);
        CHECK_EQ(cp(ui).reboot_ask(), true);
        CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
        for (int r = 0; r < rotations(); r++) {   // K2_DUMP: the alert in every rotation
            ui.set_rotation(static_cast<uint8_t>(r), t += 100);
            settle(ui, t);
            CHECK_EQ(cp(ui).reboot_ask(), true);
            char n[48];
            std::snprintf(n, sizeof n, "k2_emk_reboot_alert_rot%d", r);
            dump_panel(n);
        }
        ui.set_rotation(0, t += 100);
        settle(ui, t);
        // OK: the cycle runs once; the K2 survived (something fed it) -> the listen window
        g_stub.emk_cycle_ok = true;
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.emk_cycles, 1);
        CHECK_EQ(cp(ui).reboot_ask(), false);
        CHECK(ui.context().em_listen_until != 0);
        CHECK_STR(ui.context().toast.view().data(), "Listening...");
        g_stub.emk_cycle_ok = false;
    }
    {   // OK, the cycle refused: a caution toast and the Cable tab
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        emk_miss_scene(ui, t, true);
        CHECK_EQ(cp(ui).reboot_ask(), true);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.emk_cycles, 1);
        CHECK_EQ(cp(ui).reboot_ask(), false);
        CHECK_EQ(cp(ui).place_mode(), true);
        CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
        CHECK_STR(ui.context().toast.view().data(), "Reboot refused. Read again");
        CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
        settle(ui, t);
    }
    {   // BACK: no cycle, "Cancelled", back on the action; the recorded miss stays
        Ui &ui = fresh_ui();
        uint32_t t = 60000;
        emk_miss_scene(ui, t, true);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.emk_cycles, 0);
        CHECK_EQ(cp(ui).reboot_ask(), false);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_STR(ui.context().toast.view().data(), "Cancelled");
        CHECK_EQ(int(ui.context().em_scanned), 1);
        settle(ui, t);
        CHECK_EQ(count_px(kit::kBodyY, kit::kBodyY + kit::kAlertH, kOppRailThickness, LCD_WIDTH, kCaution), 0);
    }
    {   // long BACK leaves the page and drops the alert
        Ui &ui = fresh_ui();
        uint32_t t = 70000;
        emk_miss_scene(ui, t, true);
        ui.on_button(Button::Back, ButtonEvent::Long, t += 100);
        CHECK_EQ(g_stub.emk_cycles, 0);
        ui.goto_page(kConnTabAlias + 1, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).reboot_ask(), false);
    }
    {   // host-powered miss: cycles at once, no alert (unchanged)
        Ui &ui = fresh_ui();
        uint32_t t = 80000;
        g_stub.emk_cycle_ok = true;
        emk_miss_scene(ui, t, false);
        CHECK_EQ(g_stub.emk_cycles, 1);
        CHECK_EQ(cp(ui).reboot_ask(), false);
        CHECK(ui.context().em_listen_until != 0);
        g_stub.emk_cycle_ok = false;
        settle(ui, t);
    }
}


// Read e-marker runs stepped (2026-12-10: the blocking read held the main loop 684 ms): the page says "Reading cable..." while the
// main loop turns, the result lands on a later tick, and the attached miss's CC cycle keeps the read "scanning" until it is over.
static void test_emarker_read_is_stepped() {
    {   // host-powered miss: the scan steps, then the cycle steps, then the listen window
        Ui &ui = fresh_ui();
        uint32_t t = 90000;
        g_stub.emk_cycle_ok = true;
        g_stub.scan_steps = 5;
        g_stub.gap_left = 4;
        emk_miss_scene(ui, t, false);
        CHECK_EQ(ui.context().em_scanning, true);               // the press returned with the read in flight
        CHECK_EQ(g_stub.emk_cycles, 0);
        CHECK_EQ((ui.session().flags & k2::kSessionEmScanning) != 0, true);   // what k2_remote and the web wait on
        for (int i = 0; i < 4; i++) ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, true);
        ui.tick(t += 20);                                        // the scan is over: the miss, then the cycle starts
        CHECK_EQ(g_stub.emk_cycles, 1);
        CHECK_EQ(ui.context().em_scanning, true);               // held through the cycle
        CHECK_EQ(ui.context().em_listen_until, 0u);
        for (int i = 0; i < 6; i++) ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, false);
        CHECK(ui.context().em_listen_until != 0);
        CHECK_STR(ui.context().toast.view().data(), "Listening...");
        CHECK_EQ(cp(ui).reboot_ask(), false);
        g_stub.emk_cycle_ok = false;
        g_stub.scan_steps = 0;
        settle(ui, t);
    }
    {   // the alone miss's pull-down probe steps too: the read stays "scanning" until its verdict is in, then the miss lands
        Ui &ui = fresh_ui();
        uint32_t t = 95000;
        g_stub.scan_steps = 2;
        g_stub.probe_steps = 6;
        emk_miss_scene(ui, t, false);
        for (int i = 0; i < 3; i++) ui.tick(t += 20);            // the scan is over: the probe starts
        CHECK_EQ(ui.context().em_scanning, true);
        CHECK_EQ(ui.context().em_scanned, false);
        CHECK_EQ((ui.session().flags & k2::kSessionEmScanning) != 0, true);
        for (int i = 0; i < 6; i++) ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, false);              // the verdict is in: the miss is the result
        CHECK_EQ(ui.context().em_scanned, true);
        CHECK_EQ(int(ui.context().em_found), 0);
        g_stub.scan_steps = g_stub.probe_steps = 0;
        settle(ui, t);
    }
    {   // a cable that answers: its rows come when the stepped read lands
        Ui &ui = fresh_ui();
        uint32_t t = 100000;
        g_stub.scan_steps = 3;
        emk_miss_scene(ui, t, false);
        g_stub.scan_result = true;
        CHECK_EQ(ui.context().em_scanning, true);
        CHECK_EQ(cp(ui).actions_mode(), true);
        for (int i = 0; i < 5; i++) ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, false);
        CHECK_EQ(int(ui.context().em_found), 1);
        CHECK_EQ(cp(ui).action_row(), 0);                       // the cursor stays, the rows are under it
        CHECK_EQ(g_stub.emk_cycles, 0);
        g_stub.scan_steps = 0;
        settle(ui, t);
    }
    {   // something else took the chip: no result, no scan mark, "Failed to read"
        Ui &ui = fresh_ui();
        uint32_t t = 110000;
        g_stub.scan_steps = 50;
        emk_miss_scene(ui, t, false);
        const bool scanned = ui.context().em_scanned;
        ui.tick(t += 20);
        g_stub.scan_live = false;                                // the driver restored and dropped the read
        ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, false);
        CHECK_EQ(ui.context().em_scanned, scanned);
        CHECK_EQ(g_stub.emk_cycles, 0);
        CHECK_STR(ui.context().toast.view().data(), "Failed to read");
        g_stub.scan_steps = 0;
        settle(ui, t);
    }
    {   // PD traffic took the chip past the driver's restarts: the reason, not a bare failure
        Ui &ui = fresh_ui();
        uint32_t t = 120000;
        g_stub.scan_steps = 50;
        emk_miss_scene(ui, t, false);
        ui.tick(t += 20);
        g_stub.scan_live = false;
        g_stub.scan_cut = k2::emk_scan::Cut::Interrupted;
        ui.tick(t += 20);
        CHECK_EQ(ui.context().em_scanning, false);
        CHECK_STR(ui.context().toast.view().data(), "PD link busy. Read again");
        g_stub.scan_cut = k2::emk_scan::Cut::None;
        g_stub.scan_steps = 0;
        settle(ui, t);
    }
}

// Read cable on a cable alone that misses: the retry starts, shows "Reading. Wiggle cable" with BACK as Stop, and ends on BACK,
// on its answer, on a page change, on VBUS or inline, or by itself; a miss that did not run alone never retries.
static Ui &retry_scene(uint32_t &t, emk_attached::Mode mode = emk_attached::Mode::Alone, int rot = 0, bool retry_ok = true) {
    Ui &ui = fresh_ui();
    if (rot) ui.set_rotation(rot, t);
    g_stub.retry_start_ok = retry_ok;
    g_stub.pull_down = k2::raclass::PullDown::Cc2;   // the miss's verdict: a chip on CC2 that did not answer
    g_stub.em = {};
    g_stub.pm = {};
    g_stub.cc = 0;
    g_stub.scan_result = false;
    g_stub.cable_read = {mode, 0};
    ui.goto_page(kConnTabAlias + 1, t);   // Cable Spec
    ui.tick(t += 50);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 25);
    ui.tick(t += 50);
    return ui;
}
static const char *back_label(Ui &ui) { return ui.labels().b[static_cast<int>(Button::Back)].shrt; }

static void test_cable_alone_miss_retries_until_back() {
    uint32_t t = 50000;
    Ui &ui = retry_scene(t);
    CHECK_EQ(g_stub.retry_starts, 1);
    CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Running));
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_STR(ui.context().toast.view().data(), "Reading. Wiggle cable");
    CHECK_STR(back_label(ui), "Stop");
    CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
    for (int i = 0; i < 300; i++) ui.tick(t += 20);           // 6 s: no time limit, the toast stays
    CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Running));
    CHECK_EQ(ui.context().toast.active(t), true);
    CHECK_STR(ui.context().toast.view().data(), "Reading. Wiggle cable");
    ui.on_button(Button::Back, ButtonEvent::Short, t += 20);
    CHECK_EQ(g_stub.retry_stops, 1);
    CHECK_STR(ui.context().toast.view().data(), "Cancelled");
    CHECK_STR(back_label(ui), "Back");
    CHECK_EQ(ui.menu() == Menu::Connection || ui.page_index() >= 0, true);   // the first BACK stops, it does not leave
    ui.tick(t += 20);
    CHECK_EQ(g_stub.retry_starts, 1);
}

// A cable read earlier, then Read cable misses and retries: the held cable is cleared, so the Cable place shows no rows of it
// (HW 2026-12-07: the facts froze at the old read and the place drew ID 0000:0000, 0A, 0V 0W under the toast).
static void test_cable_alone_retry_drops_the_old_cable_rows() {
    uint32_t t = 55000;
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.cc = 0;
    g_stub.em = {};
    g_stub.em.valid = true;
    g_stub.em.max_current_a = 5;
    g_stub.em.max_voltage_v = 50;
    g_stub.pull_down = k2::raclass::PullDown::Cc2;
    g_stub.cable_read = {emk_attached::Mode::Alone, 0};
    ui.goto_page(kConnTabAlias + 1, t);   // Cable Spec
    for (int i = 0; i < 5; i++) ui.tick(t += 50);
    CHECK_EQ(cp(ui).facts().cable, true);
    g_stub.scan_result = false;
    g_stub.on_scan = [] { g_stub.em = {}; };   // the scan resets the driver's cable before it asks
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 25);
    for (int i = 0; i < 5; i++) ui.tick(t += 50);
    g_stub.on_scan = nullptr;
    CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Running));
    CHECK_EQ(cp(ui).facts().cable, false);
    CHECK_EQ(conn::tab_empty(conn::Tab::Cable, cp(ui).facts()), true);
}

static void test_cable_alone_retry_answer_reads_the_cable() {
    uint32_t t = 60000;
    Ui &ui = retry_scene(t);
    ui.tick(t += 20);
    g_stub.retry_state = emk_retry::State::Found;
    ui.tick(t += 20);
    CHECK_EQ(g_stub.retry_finishes, 1);
    CHECK_EQ(ui.context().em_found, true);
    CHECK_EQ(ui.context().toast.active(t), false);
    CHECK_STR(back_label(ui), "Back");
    CHECK_EQ(g_stub.retry_stops, 0);
}

static void test_cable_alone_retry_stops_on_leave_vbus_inline_and_its_own_end() {
    {   // a page change
        uint32_t t = 70000;
        Ui &ui = retry_scene(t);
        ui.goto_page(0, t += 20);
        CHECK_EQ(g_stub.retry_stops, 1);
        CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Off));
    }
    {   // Long BACK
        uint32_t t = 70000;
        Ui &ui = retry_scene(t);
        ui.on_button(Button::Back, ButtonEvent::Long, t += 20);
        ui.tick(t += 20);
        CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Off));
    }
    {   // VBUS on the port
        uint32_t t = 72000;
        Ui &ui = retry_scene(t);
        g_stub.pm.vbus_mv = 5100;
        for (int i = 0; i < 5; i++) ui.tick(t += 20);
        CHECK_EQ(g_stub.retry_stops, 1);
        CHECK_STR(ui.context().toast.view().data(), "Failed to read");
    }
    {   // a sink inline
        uint32_t t = 74000;
        Ui &ui = retry_scene(t);
        make_inline(ui, t += 20);
        CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Off));
    }
    {   // the driver ended it (another owner took the chip, a VCONN fault)
        uint32_t t = 76000;
        Ui &ui = retry_scene(t);
        g_stub.retry_state = emk_retry::State::Off;
        for (int i = 0; i < 15; i++) ui.tick(t += 20);
        CHECK_STR(ui.context().toast.view().data(), "Failed to read");
        CHECK_STR(back_label(ui), "Back");
    }
    {   // an action row stops it before it runs
        uint32_t t = 78000;
        Ui &ui = retry_scene(t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 25);    // Read cable again: the retry ends, the one-shot runs
        CHECK_EQ(g_stub.retry_stops, 1);
        CHECK_EQ(g_stub.retry_starts, 2);                         // and a miss alone retries again
    }
}

// The Cable view while the retry runs and after BACK, in all four rotations: panels to K2_DUMP (k2_emkretry_<state>_rot<N>), no cut.
static void test_cable_alone_retry_renders() {
    for (int r = 0; r < rotations(); r++) {
        uint32_t t = 90000;
        Ui &ui = retry_scene(t, emk_attached::Mode::Alone, r);
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        CHECK_STR(back_label(ui), "Stop");
        char name[64];
        std::snprintf(name, sizeof name, "k2_emkretry_run_rot%d", r);
        dump_panel(name);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 20);
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        std::snprintf(name, sizeof name, "k2_emkretry_cancel_rot%d", r);
        dump_panel(name);
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

static void test_a_miss_not_alone_never_retries() {
    // An attached standalone VCONN miss enters the reading loop with direct retry; if refused, it shows Failed to read.
    {
        uint32_t t = 80000;
        Ui &ui = fresh_ui();
        g_stub.pm = {}; g_stub.cc = 1; g_stub.pm.vbus_mv = 5000;
        g_stub.sink.state = k2::pd::SinkState::Ready;
        g_stub.scan_result = false;
        g_stub.cable_read = {emk_attached::Mode::Attached, 0};
        ui.debug_link(true, t);
        ui.goto_page(kConnTabAlias + 1, t += 50);
        ui.tick(t += 50);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 25);
        ui.tick(t += 50);
        CHECK_EQ(g_stub.retry_starts, 1);
        CHECK_EQ(g_stub.retry_direct, true);
        CHECK_STR(ui.context().toast.view().data(), "Reading. Wiggle cable");
    }
    uint32_t t2 = 82000;
    Ui &ui2 = retry_scene(t2, emk_attached::Mode::Alone, 0, false);
    CHECK_EQ(int(g_stub.retry_state), int(emk_retry::State::Off));
    CHECK_STR(ui2.context().toast.view().data(), "Failed to read");
}

static void test_cable_read_emarker_ux_paths() {
    // 1. VCONN ReadCable success -> the chip's rows fill the page, the cursor stays on Read e-marker, no toast.
    {
        Ui &ui = fresh_ui();
        g_stub.em = {};
        g_stub.pm = {};
        g_stub.cc = 0;
        g_stub.scan_result = true;
        ui.goto_page(kConnTabAlias + 1, 20000);   // Cable Spec
        ui.tick(20050);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(cp(ui).actions_mode(), true);
        ui.on_button(Button::Ok, ButtonEvent::Short, 20150);   // Read e-marker (VCONN)
        ui.tick(20200);
        CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(ui.context().toast.active(20200), false);
    }

    // 2. VCONN ReadCable miss -> enters continuous reading loop ("Reading. Wiggle cable"), then "Failed to read" on Off.
    {
        Ui &ui = fresh_ui();
        g_stub.em = {};
        g_stub.pm = {};
        g_stub.cc = 0;
        g_stub.scan_result = false;
        g_stub.cable_read = {emk_attached::Mode::Alone, 0};
        ui.goto_page(kConnTabAlias + 1, 30000);
        ui.tick(30050);
        CHECK_EQ(cp(ui).actions_mode(), true);
        ui.on_button(Button::Ok, ButtonEvent::Short, 30150);   // Read e-marker (VCONN misses -> enters loop)
        ui.tick(30200);
        CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
        CHECK_EQ(g_stub.retry_starts, 1);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_STR(ui.context().toast.view().data(), "Reading. Wiggle cable");
        g_stub.retry_state = emk_retry::State::Off;
        for (int i = 0; i < 12; i++) ui.tick(30250 + i * 20);
        CHECK_EQ(held::cable_em().valid, false);
        CHECK_EQ(ui.context().toast.active(30470), true);
        CHECK_STR(ui.context().toast.view().data(), "Failed to read");
        CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Error));
        CHECK_EQ(ui.context().toast.active(30470 + k2::kToastDefaultMs), false);
    }

    // 3. Sniff async success (cable_seq++) -> the rows fill the page.
    {
        Ui &ui = fresh_ui();
        g_stub.em = {};
        g_stub.scan_result = false;
        g_stub.pm = {};
        g_stub.pm.vbus_mv = 5117;
        g_stub.cc = 1;
        uint32_t t = 40000;
        ui.debug_link(true, t);
        ui.tick(t += 50);
        ui.goto_page(kConnTabAlias + 1, t += 50);
        while (ui.painting()) ui.tick(t += 2);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Read e-marker (Sniff listen)
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_EQ(ui.context().em_listen_until != 0, true);
        g_stub.cable_seq++;
        ui.tick(t += 500);
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(ui.context().em_listen_until, 0u);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(ui.context().toast.active(t), false);
        ui.debug_link(false, t += 100);
    }

    // 4. Sniff async timeout (em_quiet), no held record -> the page shows the verdict; the listen heard nothing, so the one action left
    // is the charger end's replug (its attach query): "Replug charger to read", Caution.
    {
        Ui &ui = fresh_ui();
        g_stub.em = {};
        g_stub.scan_result = false;
        g_stub.pm = {};
        g_stub.pm.vbus_mv = 5117;
        g_stub.cc = 1;
        uint32_t t = 50000;
        ui.debug_link(true, t);
        ui.tick(t += 50);
        ui.goto_page(kConnTabAlias + 1, t += 50);
        while (ui.painting()) ui.tick(t += 2);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Read e-marker (Sniff listen)
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(cp(ui).actions_mode(), true);
        ui.tick(t += 5200);                                      // 5 s listen window expires
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(ui.context().em_listen_until, 0u);
        CHECK_EQ(ui.context().em_quiet, true);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(held::cable_em().valid, false);
        CHECK_EQ(ui.context().toast.active(t), true);
        CHECK_STR(ui.context().toast.view().data(), "Replug charger to read");
        CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
        ui.debug_link(false, t += 100);
    }

    // 5. VCONN miss with a held cable record -> clears old cable data, enters loop, then "Failed to read" on Off.
    {
        Ui &ui = fresh_ui();
        g_stub.pm = {};
        g_stub.cc = 0;
        g_stub.scan_result = false;
        g_stub.cable_read = {emk_attached::Mode::Alone, 0};
        hold_cable(ui, 60000);
        CHECK_EQ(held::cable_em().valid, true);
        ui.goto_page(kConnTabAlias + 1, 60500);
        ui.tick(60550);
        ui.on_button(Button::Ok, ButtonEvent::Short, 60650);   // misses -> enters loop
        CHECK_EQ(held::cable_em().valid, false);
        CHECK_EQ(cp(ui).action_row(), 0);
        g_stub.retry_state = emk_retry::State::Off;
        for (int i = 0; i < 12; i++) ui.tick(60700 + i * 20);
        CHECK_EQ(ui.context().toast.active(60920), true);
        CHECK_STR(ui.context().toast.view().data(), "Failed to read");
        CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Error));
    }

    // 6. Sniff timeout with a held cable record -> clears old cable data, "Replug charger to read".
    {
        Ui &ui = fresh_ui();
        g_stub.scan_result = false;
        g_stub.pm = {};
        g_stub.pm.vbus_mv = 5117;
        g_stub.cc = 1;
        uint32_t t = 70000;
        ui.debug_link(true, t);
        hold_cable(ui, t += 50);
        CHECK_EQ(held::cable_em().valid, true);
        g_stub.em = {};
        t += 600;
        ui.goto_page(kConnTabAlias + 1, t += 50);
        while (ui.painting()) ui.tick(t += 2);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Read e-marker (Sniff listen)
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(cp(ui).actions_mode(), true);                   // listening
        ui.tick(t += 5200);                                      // 5 s listen window expires
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(ui.context().em_quiet, true);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_EQ(held::cable_em().valid, false);
        CHECK_EQ(ui.context().toast.active(t), true);
        CHECK_STR(ui.context().toast.view().data(), "Replug charger to read");
        CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
        ui.debug_link(false, t += 100);
    }

    g_stub.em = {};
    g_stub.scan_result = true;
    g_stub.pm = {};
    g_stub.cc = 0;
}

static void setup_scrollable_device(Ui &ui, uint32_t &t) {
    make_inline(ui, t);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);
    settle(ui, t);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);    // row 1 = Ask device
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    g_stub.iq_running = false;
    g_stub.iq_status.phase = pd::IqPhase::Done;
    g_stub.iq_status.ok_mask = pd::iq_bit(pd::IqStep::Identity) | pd::iq_bit(pd::IqStep::SinkCap) |
                               pd::iq_bit(pd::IqStep::SinkCapExt) | pd::iq_bit(pd::IqStep::Revision) |
                               pd::iq_bit(pd::IqStep::BatteryCap) | pd::iq_bit(pd::IqStep::BatteryStatus) |
                               pd::iq_bit(pd::IqStep::MfrInfo) | pd::iq_bit(pd::IqStep::BattMfrInfo) |
                               pd::iq_bit(pd::IqStep::Status) | pd::iq_bit(pd::IqStep::Svids) |
                               pd::iq_bit(pd::IqStep::EprSinkCap);
    g_stub.iq_status.id.valid = true; g_stub.iq_status.id.vid = 0x18D1; g_stub.iq_status.id.pid = 0x4EE7; g_stub.iq_status.id.vendor = "Google";
    g_stub.iq_status.num_sink_pdos = 3;
    g_stub.iq_status.sink_pdos = {0x3601912Cu, 0x0002D12Cu, 0xC0DC323Cu, 0, 0, 0, 0};
    g_stub.iq_status.mfr.valid = true; std::strcpy(g_stub.iq_status.mfr.name, "Google LLC");
    g_stub.iq_status.revision = 0x31200000u;
    g_stub.iq_status.sink_ext_len = 24;
    g_stub.iq_status.sink_ext[8] = 2; g_stub.iq_status.sink_ext[9] = 1;
    g_stub.iq_status.sink_ext[17] = 0x2B;
    g_stub.iq_status.sink_ext[19] = 27; g_stub.iq_status.sink_ext[20] = 37; g_stub.iq_status.sink_ext[23] = 100;
    g_stub.iq_status.battery.valid = true; g_stub.iq_status.battery.design_dwh = 195; g_stub.iq_status.battery.last_full_dwh = 186;
    g_stub.iq_status.battery_status.valid = true; g_stub.iq_status.battery_status.present = true;
    g_stub.iq_status.battery_status.present_dwh = 149;
    g_stub.iq_status.batt_mfr.valid = true; g_stub.iq_status.batt_mfr.vid = 0x04A9; g_stub.iq_status.batt_mfr.pid = 0x5678;
    g_stub.iq_status.status.valid = true; g_stub.iq_status.status.internal_temp_c = 42;
    g_stub.iq_status.status.temp_status = 2; g_stub.iq_status.status.present_input = 0x06; g_stub.iq_status.status.event_flags = 0x08;
    g_stub.iq_status.num_svids = 2; g_stub.iq_status.svids[0] = 0xFF01; g_stub.iq_status.svids[1] = 0x18D1;
    g_stub.iq_status.num_epr_pdos = 9;
    settle(ui, t);
    open_facts(ui, t);
}

static void test_device_scroll_thumb_reaches_bottom() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    setup_scrollable_device(ui, t);
    const int total = cp(ui).result_rows();
    CHECK(total > ConnectionPage::kPlaceRows);
    const int max_offset = total - ConnectionPage::kPlaceRows;
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    CHECK_EQ(dim(Button::Minus), false);   // Up at the top goes back to the actions; Dn dims at the end
    CHECK_EQ(dim(Button::Plus), false);
    for (int i = 0; i < max_offset; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        settle(ui, t);
    }
    CHECK_EQ(cp(ui).window_first(), max_offset);
    CHECK_EQ(dim(Button::Minus), false);
    CHECK_EQ(dim(Button::Plus), true);
    // Portrait content starts at x = kOppRailThickness (16), width = kTwinContentW (208).
    // Scroll thumb (3 px wide, kInk3) sits at logical x = 205..207 -> panel x = 221..223.
    const int thumb_x = kOppRailThickness + kTwinContentW - 2;
    CHECK_EQ(g_panel[(kFooterY - 2) * LCD_WIDTH + thumb_x], kInk3);
    CHECK_EQ(g_panel[(kFooterY - 1) * LCD_WIDTH + thumb_x], kInk3);
    CHECK_EQ(g_panel[kit::kPlaceListY * LCD_WIDTH + thumb_x], kBg);
}

static void test_device_scroll_toast_stays_on_top() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    setup_scrollable_device(ui, t);
    const int total = cp(ui).result_rows();
    CHECK(total > ConnectionPage::kPlaceRows);

    constexpr std::string_view kText = "OK again resets the link";
    ui.context().toast.show(FooterTone::Info, kText, t, kToastDefaultMs);
    ui.tick(t += 100);
    while (ui.painting()) ui.paint_more(t += 2);
    CHECK(ui.context().toast.active(t));
    CHECK(ui.context().toast.drawn);

    // Snapshot the toast pill itself (the centered frame at y = 220..235, clear of the x=220..223 scroll lane).
    constexpr int py = kFooterY - kToastH - kToastMarginBottom;
    constexpr int x0 = kOppRailThickness + 4;
    constexpr int w = kTwinContentW - 8;
    std::vector<uint16_t> expected(static_cast<size_t>(kToastH) * w);
    // The pill's own columns from its geometry: the page rows beside it are live and scroll under it.
    const int pill_w = static_cast<int>(kText.size() * kLabelAdv) + 16;
    const int pill_l = (kTwinContentW - pill_w) / 2 - (x0 - kOppRailThickness);
    const int pill_r = pill_l + pill_w - 1;
    for (int dy = 0; dy < kToastH; dy++)
        for (int dx = 0; dx < w; dx++) expected[static_cast<size_t>(dy) * w + dx] = g_panel[(py + dy) * LCD_WIDTH + x0 + dx];
    CHECK(pill_r - pill_l + 1 > 32);

    auto check_toast_band = [&]() {
        for (int dy = 0; dy < kToastH; dy++) {
            for (int dx = pill_l; dx <= pill_r; dx++) {
                CHECK_EQ(g_panel[(py + dy) * LCD_WIDTH + x0 + dx], expected[static_cast<size_t>(dy) * w + dx]);
            }
        }
    };

    const int max_offset = total - ConnectionPage::kPlaceRows;
    for (int i = 0; i < max_offset; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 20);
        check_toast_band();
        while (ui.painting()) {
            ui.paint_more(t += 2);
            check_toast_band();
        }
    }
    for (int i = 0; i < max_offset; i++) {
        ui.on_button(Button::Minus, ButtonEvent::Short, t += 20);
        check_toast_band();
        while (ui.painting()) {
            ui.paint_more(t += 2);
            check_toast_band();
        }
    }
}

// Track 2B: 3-slice Overview, Direct Slice Focus, the page of a slice & the Back chain (page -> Overview -> Ring).
static void test_overview_3slice_focus_and_navigation() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    // Walk the ring to Pos::Link (ring_view == true -> calm 3-slice Overview with NO focus bar).
    ui.open_place(bench::Place::Meter, t);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 20);
    CHECK_EQ(ui.ring_view(), true);
    t = ring_to(ui, ring::Pos::Link, t, 20);
    settle(ui, t);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(cp(ui).ring_rest(), true);
    const int x_bar = kOppRailThickness + 1;
    CHECK(g_panel[10 * LCD_WIDTH + x_bar] != kFocusBar);   // no focus highlight in ring view
    for (int i = 0; i < 3; i++) CHECK_EQ(sec_y(i + 1) - sec_y(i), int(kit::section_h(1)));   // every section one row

    // Enter Pos::Link -> Direct Slice Focus lights Slice 0 (Charger).
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
    if (kFocusBar != 0) CHECK_EQ(g_panel[10 * LCD_WIDTH + x_bar], kFocusBar);

    // Plus steps Charger -> Cable -> Sink (clamped at Sink); Minus steps back to Charger (clamped).
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Cable));
    if (kFocusBar != 0) {
        CHECK(g_panel[10 * LCD_WIDTH + x_bar] != kFocusBar);
        CHECK_EQ(g_panel[(sec_y(1) + 5) * LCD_WIDTH + x_bar], kFocusBar);
    }
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);   // clamped at Sink
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Sink));
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);  // clamped at Source
    CHECK_EQ(int(cp(ui).tab()), int(conn::Tab::Source));

    // OK -> the Charger page: Reset & re-read, a hairline, the facts.
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(cp(ui).actions_mode(), true);
    CHECK_EQ(cp(ui).action_row(), 0);
    CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::ResetLink));
    CHECK_STR(ok_label(ui), "Reset");
    CHECK_EQ(cp(ui).facts_y(), kit::kPlaceListY + kit::kRowH + kit::kFocusExtra);
    CHECK_EQ(cp(ui).result_rows(), 0);   // nothing on the port: no facts, no hairline

    // Short Back: the page -> Overview -> Ring view.
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(ui.ring_view(), false);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));

    // Long Back from the page leaves straight to Ring view.
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Ring -> Overview
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Overview -> the page
    CHECK_EQ(cp(ui).actions_mode(), true);
    ui.on_button(Button::Back, ButtonEvent::Long, t += 50);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// Track 2B: Top "Reset & re-read" section: standalone CC cycle, inline 2-press confirm + disarm on move, self-powered refusal.
static void test_reset_link_actions_standalone_inline_selfpowered() {
    // 1. Standalone charger: single OK cycles link, clears held offers, shows toast, returns to Overview.
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000; g_stub.cc = 1; g_stub.self_powered = false;
        g_stub.caps.valid = true; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        uint32_t t = 20000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        ui.open_connection(conn::Tab::Source, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_EQ(cp(ui).action_row(), 0);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        CHECK_STR(ui.context().toast.view().data(), "Rescanning...");
    }

    // 2. Inline link: first OK arms (Confirm verb, toast); moving to Row 1 disarms; 2nd OK triggers HardReset -> Overview.
    {
        Ui &ui = fresh_ui();
        make_inline(ui, 30000);
        g_stub.self_powered = false;
        uint32_t t = 31000;
        ui.open_connection(conn::Tab::Sink, t);   // Reset, then Ask device under it
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_STR(ok_label(ui), "Reset");
        // First OK arms inline confirmation.
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_STR(ok_label(ui), "Confirm");
        CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
        CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
        // Moving focus off Row 0 disarms it.
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
        CHECK_EQ(cp(ui).action_row(), 1);
        ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_STR(ok_label(ui), "Reset");
        // Arm again and press OK within confirm window -> HardReset -> returns to Overview.
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
        CHECK_STR(ok_label(ui), "Confirm");
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        CHECK_STR(ui.context().toast.view().data(), "Resetting link...");
    }

    // 3. Self-powered K2: refuses with "Power K2 via USB port" toast and stays on Actions.
    {
        Ui &ui = fresh_ui();
        make_inline(ui, 40000);
        g_stub.self_powered = true;
        uint32_t t = 41000;
        ui.open_connection(conn::Tab::Source, t);
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
        settle(ui, t);
        CHECK_EQ(cp(ui).actions_mode(), true);
        CHECK_STR(ui.context().toast.view().data(), "Power K2 via USB port");
        CHECK_EQ(int(ui.context().toast.tone), int(FooterTone::Caution));
    }
}

static int count_px(int y0, int y1, int x0, int x1, uint16_t col) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            if (g_panel[y * LCD_WIDTH + x] == col) n++;
    return n;
}

// Track 2B: Overview shows no provenance letter (data and remote keep it), a lowered list, bottleneck Cable highlight,
// and the Cable Spec rows (no Res. row since the cable resistance meter went in 1.4).
static void test_overview_provenance_lowered_and_bottleneck() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.epr = true; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
    g_stub.em.max_current_a = 3; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 60;

    uint32_t t = 51000;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK_EQ(int(held::offer_source()), int(pd::OfferSource::Sniffed));
    // Slice 1 (Cable, unfocused) is a bottleneck (60W cable < 140W charger): 3 px kCaution bar + kCautionT ground.
    const int x_bar = kOppRailThickness + 1;
    CHECK_EQ(g_panel[(sec_y(1) + 5) * LCD_WIDTH + x_bar], kCaution);
    CHECK_EQ(g_panel[(sec_y(1) + 1) * LCD_WIDTH + kOppRailThickness + 205], kCautionT);
    // A clean link has no amber chip.
    CHECK_EQ(count_px(sec_y(0), sec_y(1), kOppRailThickness, kOppRailThickness + 208, kCaution), 0);
    // The sink section's OK is a normal state: dim text, no green pill.
    CHECK_EQ(count_px(sec_y(2), sec_y(2) + kit::kSecHeadH, kOppRailThickness, kOppRailThickness + 208, kOkT), 0);   // the heading
    CHECK(count_px(sec_y(2), sec_y(3), kOppRailThickness + 40, kOppRailThickness + 208, kDim) > 0);   // its watts

    // The charger goes from 140W down to 60W and settles > 800 ms: the 60W list, with no chip for what it once offered.
    g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 3000, 0, 60000};
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(held::shown_caps().num_pdos, 2);
    CHECK_EQ(count_px(sec_y(0), sec_y(0) + kit::kSecHeadH, kOppRailThickness, kOppRailThickness + 208, kOkT), 0);

    // Cable Spec view.
    ui.goto_page(kConnTabAlias + 1, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).place_mode(), true);
    CHECK(cp(ui).result_rows() >= 7);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {};
}

// The cable LIMIT is judged in the kind of the live contract (user, 2026-12-01). Hardware 2026-12-01: Baseus 140W (fixed
// 5/9/15V 3A, 20V 5A, PPS 5-11V 5A, PPS 5-21V 5A) -> K2 inline -> a bank on fixed PDO4 20V, through a 20V 5A (100W)
// e-marked cable. The 105W headline is the PPS 21V headroom only: on a fixed contract the best fixed offer is 100W, and on
// a PPS contract the cable's 5A covers the 5A APDO (a 20V cable carries SPR's 21V). A 3A cable limits both kinds.
static void test_cable_limit_in_contract_kind() {
    for (const uint8_t amps : {uint8_t(5), uint8_t(3)}) {
        Ui &ui = fresh_ui();
        make_inline(ui, 50000);
        g_stub.pm_online = true;
        g_stub.pd_seen_attach = true;
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 6;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.pdos[4] = {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000};
        g_stub.caps.pdos[5] = {pd::PdoType::Pps, 5000, 21000, 5000, 0, 105000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 4;
        g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
        g_stub.em.valid = true; g_stub.em.vid = 0x22D9; g_stub.em.pid = 0x0001; g_stub.em.vendor_str = "OPPO";
        g_stub.em.speed_str = "USB 2.0"; g_stub.em.latency_str = "<10 ns (~1 m)";
        g_stub.em.max_current_a = amps; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = uint16_t(20 * amps);
        g_stub.contract.op_ma = g_stub.contract.max_ma = amps == 5 ? 3250 : 3000;
        const int x_bar = kOppRailThickness + 1;
        const bool lim = amps == 3;   // a 3A cable holds both kinds down
        const char *tag = lim ? "3a_" : "";
        char nm[48];
        uint32_t t = 51000;
        auto look = [&](const char *name) {
            for (int i = 0; i < 12; i++) ui.tick(t += 100);
            ui.open_place(bench::Place::Charger, t += 100);
            settle(ui, t);
            CHECK_EQ(cp(ui).overview_mode(), true);
            dump_panel(name);
            return g_panel[(sec_y(1) + 5) * LCD_WIDTH + x_bar] == kCaution;   // the Cable section's amber bar
        };
        std::snprintf(nm, sizeof nm, "k2_link_limit_%sfixed", tag);
        CHECK_EQ(look(nm), lim);                            // fixed contract: 100W best fixed vs a 100W cable
        g_stub.contract.pos = 6;                            // PPS contract: 5A APDO, 5A cable, 21V within a 20V cable
        std::snprintf(nm, sizeof nm, "k2_link_limit_%spps", tag);
        CHECK_EQ(look(nm), lim);
        g_stub.contract = {};                               // no contract: the fixed rule
        std::snprintf(nm, sizeof nm, "k2_link_limit_%snone", tag);
        CHECK_EQ(look(nm), lim);
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.em = {}; g_stub.contract = {}; g_stub.caps = {};
    }
}

// The PD limit shows as an amber LIM chip on the Charger slice while armed, and goes with it.
static void test_charger_slice_lim_chip_while_armed() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.lim = {};
    uint32_t t = 51000;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    const int x0 = kOppRailThickness, x1 = x0 + 208;
    CHECK_EQ(count_px(sec_y(0), sec_y(0) + kit::kSecHeadH, x0, x1, kCautionT), 0);
    g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 100000;   // the widest text: LIM 100W
    g_stub.lim.cfg = pd::lim_config_watts(100000);
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK(count_px(sec_y(0), sec_y(0) + kit::kSecHeadH, x0, x1, kCautionT) > 0);
    g_stub.lim.state = pd::LimState::Off;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(count_px(sec_y(0), sec_y(0) + kit::kSecHeadH, x0, x1, kCautionT), 0);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// Bring up the sniffed Request scene of the provenance test (20V 3A PD contract, caps, cable e-marker) on 6 LINK.
static void inline_pd_scene(Ui &ui, uint32_t &t) {
    make_inline(ui, t);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 3000, 0, 60000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
    g_stub.em.max_current_a = 3; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 60;
    t += 1000;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
}

// The K2 counts as the sink only when nothing is inline: fusb302::self_powered() is the boot pin latch, which stays set
// while a phone sits behind the K2 (the driver opens the switches, the latch stays).
static void test_inline_sink_is_not_the_k2_with_boot_pin_latched() {
    for (int latched = 0; latched < 2; latched++) {
        Ui &ui = fresh_ui();
        uint32_t t = 90000;
        inline_pd_scene(ui, t);
        g_stub.self_powered = latched != 0;
        g_stub.pin = latched ? 2 : 0;
        for (int i = 0; i < 6; i++) ui.tick(t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        CHECK_EQ(ui.link().inline_mode(), true);
        const int x0 = kOppRailThickness, x1 = x0 + 208;
        // The sniffed Request section: no green pill and no solid SELF chip (kChip fill) in its heading; the request is the
        // live row with its bar (offer rows, not the K2's own SELF state).
        CHECK_EQ(count_px(sec_y(2), sec_y(2) + kit::kSecHeadH, x0, x1, kOkT), 0);
        CHECK_EQ(count_px(sec_y(2), sec_y(2) + kit::kSecHeadH, x0, x1, kChip), 0);
        CHECK_EQ(g_panel[(sec_y(2) + kit::kSecHeadH + 7) * LCD_WIDTH + x0 + kit::kSecLiveX], kInk);
    }
    g_stub.self_powered = false;
    g_stub.pin = 0;
    g_stub.em = {};
}

// Inline power fields populate on 6 LINK Overview even when K2 attached mid-session (no PD caps / Request sniffed yet),
// and all 3 slices show W hero + W/V/A across full PD, plain 3A, bottlenecked cable, and live-inline scenes with 0 truncation.
static void test_inline_overview_power_fields_and_w_hero_slices() {
    auto count_ink = [](int y0, int y1) {
        int ink = 0;
        for (int y = y0; y < y1; y++)
            for (int x = kOppRailThickness + 4; x < LCD_WIDTH - 4; x++)
                if (g_panel[y * LCD_WIDTH + x] != kBg) ink++;
        return ink;
    };
    // 1. Mid-session inline link (20V dock + laptop at 2.4A = 48W, NO caps and NO Request sniffed yet).
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true;
        g_stub.cc = 1;
        g_stub.pm.vbus_mv = 19838;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 19838;
        g_stub.pm.current_ma = 2400;
        g_stub.pm.power_mw = 47611;
        uint32_t t = 60000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link().inline_mode(), true);
        // Settle > 1.5 s so pd_verdict becomes None (missed handshake) — Overview must STILL show the live power.
        for (int i = 0; i < 20; i++) ui.tick(t += 100);
        ui.open_place(bench::Place::Charger, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        // Slice 0 (Charger, y 2..80) and Slice 2 (Sink, y 160..239) both have a bright hero.
        CHECK(count_ink(20, 44) > 50);
        CHECK(count_ink(178, 202) > 50);
        // An inline link is a normal state: no amber LIVE / INLINE chip on either slice.
        CHECK_EQ(count_px(2 + 24, 2 + 38, kOppRailThickness + 4, LCD_WIDTH, kCaution), 0);
        CHECK_EQ(count_px(sec_y(2), sec_y(3), kOppRailThickness + 4, LCD_WIDTH, kCaution), 0);
    }
    // 2. Full PD link (96W dock, 100W cable, 96W laptop Request) + plain 3A cable (60W) + Request without caps across 4 rotations.
    {
        Ui &ui = fresh_ui();
        make_inline(ui, 70000);
        g_stub.pm_online = true; g_stub.pd_seen_attach = true;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 4800, 0, 96000};
        g_stub.caps.rx_count++;
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
        g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 4800;
        g_stub.em.valid = true; g_stub.em.vid = 0x291A; g_stub.em.pid = 0x0001; g_stub.em.vendor_str = "Anker";
        g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 0;   // derived 100W hero
        g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
        uint32_t t = 71000;
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        for (uint8_t rot = 0; rot < rotations(); rot++) {
            ui.set_rotation(rot, t += 50);
            ui.open_place(bench::Place::Charger, t += 50);
            settle(ui, t);
            CHECK_EQ(cp(ui).overview_mode(), true);
        }
        // Request seen without Source_Capabilities: match_compute must preserve want_mv & want_mw.
        pd::SourceCaps no_caps{};
        pd::Contract c{};
        c.valid = true; c.pos = 5; c.mv = 20000; c.op_ma = 4800; c.max_ma = 4800;
        const MatchResult mr = match_compute({no_caps, c, Tri::Unknown, {}, 0});
        CHECK_EQ(mr.request_seen, true);
        CHECK_EQ(mr.want_mv, 20000u);
        CHECK_EQ(mr.want_ma, 4800u);
        CHECK_EQ(mr.want_mw, 96000u);
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// Ui::link_reset handles mid-session inline links (low draw, no Request sniffed), K2-owned contracts, and standalone rescans.
static void test_link_reset_mid_session_inline_and_k2_contract() {
    // 1. Mid-session 20V inline link with low draw (< 50 mA, no Request sniffed): link.inline_mode() is false,
    //    yet link_reset_inline() detects the live external link and sends inline Hard Reset after 2-press confirm.
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true;
        g_stub.cc = 1;
        g_stub.pm.vbus_mv = 19838;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 19838;
        g_stub.pm.current_ma = 10;
        g_stub.self_powered = false;
        uint32_t t = 80000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link().attached(), true);
        CHECK_EQ(ui.link().inline_mode(), false);
        CHECK_EQ(ui.link_reset_inline(), true);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::NeedConfirm));
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(int(ui.link_reset(true, t += 50)), int(Ui::LinkResetResult::HardReset));
        CHECK_EQ(g_stub.hard_resets, 1);
        CHECK_EQ(g_stub.lab_hard_resets, 1);
        CHECK_EQ(g_stub.survey_link_resets, 0);   // inline: nothing re-armed, the K2 never asks on its own
    }
    // 2. Mid-session 5V inline link with Rp/Rd divider in sink band on active CC while K2 is not pulling Rd.
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true;
        g_stub.cc = 1;
        g_stub.pm.vbus_mv = 5000;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 5000;
        g_stub.pm.current_ma = 10;
        g_stub.self_powered = false;
        adc::Reading r; r.cc1_mv = 1500; r.cc2_mv = 0;
        g_stub.adc = r;
        uint32_t t = 82000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link().inline_mode(), false);
        CHECK_EQ(ui.link_reset_inline(), true);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::NeedConfirm));
        CHECK_EQ(int(ui.link_reset(true, t += 50)), int(Ui::LinkResetResult::HardReset));
        CHECK_EQ(g_stub.lab_hard_resets, 1);
    }
    // 3. Standalone K2-owned PD contract (SinkState::Ready, non-bus-powered, live cable): single press sends sink Hard Reset (lab_inline=false).
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 9000;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 9000;
        g_stub.self_powered = false;
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.sink.mv = 9000;
        g_stub.em.valid = true;
        g_stub.em.max_current_a = 5;
        g_stub.cable_seq++;
        uint32_t t = 84000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link_reset_inline(), false);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::HardReset));
        CHECK_EQ(g_stub.hard_resets, 1);
        CHECK_EQ(g_stub.lab_hard_resets, 0);
        CHECK_EQ(g_stub.survey_link_resets, 1);   // the new contract is read again (its SCEDB): the auto read re-armed
        CHECK_EQ(g_stub.survey_refreshes, 0);     // not a Refresh: that would spend the attach and ask nothing
    }
    // 4. Standalone K2-owned PD contract while bus-powered: falls back to safe PdRescan (Cycled), never unbridged Hard Reset.
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 9000;
        g_stub.self_powered = true;
        g_stub.sink.state = pd::SinkState::Ready;
        uint32_t t = 86000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link_reset_inline(), false);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::Cycled));
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(g_stub.survey_link_resets, 0);   // the rescan's own survey asks
    }
    // 5. Standalone charger with open Rp (~3300 mV, no downstream sink): stays standalone PdRescan (Cycled).
    {
        Ui &ui = fresh_ui();
        g_stub.pm_online = true; g_stub.cc = 1; g_stub.pm.vbus_mv = 5000;
        g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 5000;
        g_stub.self_powered = false;
        adc::Reading r; r.cc1_mv = 3300; r.cc2_mv = 0;
        g_stub.adc = r;
        uint32_t t = 88000;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        CHECK_EQ(ui.link_reset_inline(), false);
        CHECK_EQ(int(ui.link_reset(false, t += 50)), int(Ui::LinkResetResult::Cycled));
        CHECK_EQ(g_stub.hard_resets, 0);
    }
}

// 7 TOOLS sits right after 6 LINK with Request voltage & Fast charge at the top, preserving existing Menu wire IDs.
static void test_tools_ring_position_and_triggers() {
    static_assert(static_cast<uint8_t>(Menu::Display) == 19, "existing Menu wire IDs must not shift");
    static_assert(static_cast<uint8_t>(Menu::Tools) == 20, "Menu::Tools appended right before Menu::Count");
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    ui.goto_page(uint8_t(Page::Home), t);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);   // ring view on 1 HOME
    t = ring_to(ui, ring::Pos::Link, t, 50);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    t = ring_to(ui, ring::Pos::Tools, t);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    CHECK_EQ(ui.menu() == Menu::Tools, true);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.page_index(), kMenuPageBase + static_cast<uint8_t>(Menu::Tools));
    // Enter 7 TOOLS -> Charger section (Scan protocols, Trigger, PD Limit, PD Spec, PD Stress), then Other (the libraries, Battery, ...).
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(ui.context().keep.tools_sel, 0);
    // Scan protocols heads the list; Back returns to Tools, entered on its row, a long Back to the Tools ring page.
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.menu() == Menu::Count && ui.page() == Page::ChargerTest, true);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.menu() == Menu::Tools && !ui.ring_view(), true);
    CHECK_EQ(ui.context().keep.tools_sel, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.page() == Page::ChargerTest, true);
    ui.on_button(Button::Back, ButtonEvent::Long, t += 50);
    settle(ui, t);
    CHECK_EQ(ui.menu() == Menu::Tools && ui.ring_view(), true);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    settle(ui, t);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.context().keep.tools_sel, 1);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Trigger, true);   // one Trigger (PD offers and FC modes)
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Tools, true);
    for (int i = 1; i < ToolsPage::kPdItems; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.context().keep.tools_sel, ToolsPage::kPdItems);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Cards, true);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Tools, true);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Emarker, true);   // the Cable library, one row below the chargers
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.menu() == Menu::Tools, true);
    // Short Back from the entered Tools returns to the ring view on it; Log is the page before.
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
    ui.tick(t += ring::kPauseMs);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Log));
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// ---- a session ends with its charger: stale slices on a detach, a clean start on the next attach ----

// One Overview slice's ink: the LAST pill (kStale fill) in the chip row, the amber and green chips, and the hero's full ink.
struct SliceInk { int last, amber, green, hero; };
static SliceInk slice_ink(int slice) {
    // slice 3 is the pinned contract box: its heading and row sit under the outline and the pad
    const int sy = slice == 3 ? sec_y(4) + 2 : sec_y(slice), se = slice == 3 ? sec_y(4) + kit::pinned_h(1) - 2 : sec_rows_end(slice), x0 = kOppRailThickness, x1 = x0 + 208, hy = sy + kit::kSecHeadH;
    // chips sit in the heading; "hero" = the rows' live ink (unit colours and kInk: a stale section is grey)
    return {count_px(sy, hy, x0, x1, kStale), count_px(sy, se, x0, x1, kCaution) + count_px(sy, se, x0, x1, kCautionT),
            count_px(sy, hy, x0, x1, kOkT),
            count_px(hy, se, x0 + 8, x1, kInk) + count_px(hy, se, x0 + 8, x1, kVolt) + count_px(hy, se, x0 + 8, x1, kAmp)};   // past the focus bar (kFocus is kAmp's cyan)
}

// The charger and its cable go away (VBUS and CC down, the driver forgets the source, the far Request and the cable).
static void unplug_charger(Ui &ui, uint32_t &t) {
    g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0;
    g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {}; g_stub.cable_full = {}; g_stub.cable_ans = {};
    for (int i = 0; i < 80; i++) ui.tick(t += 100);   // past the inline hold
    CHECK_EQ(int(ui.link().attached()), 0);
    settle(ui, t);
}

// The limit stays armed across a detach, but its LIM chip is per-attach: the stale Charger slice shows LAST, no amber.
static void test_stale_charger_slice_drops_lim_chip() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    g_stub.lim = {};
    g_stub.lim.state = pd::LimState::Limited; g_stub.lim.limit_mw = 100000; g_stub.lim.cfg = pd::lim_config_watts(100000);
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    CHECK(slice_ink(0).amber > 0);                       // live: the LIM chip
    unplug_charger(ui, t);
    CHECK_EQ(g_stub.lim.state, pd::LimState::Limited);   // the limit itself is untouched
    const SliceInk k = slice_ink(0);
    CHECK(k.last > 0);
    CHECK_EQ(k.amber, 0);
}

// The sheets key an offer row by its kind badge: the kind's colour live, grey on a "none" row and on the whole sheet after a detach.
static void test_sheet_offer_keys_are_kind_badges() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    const int x0 = kOppRailThickness + 4, x1 = x0 + kit::kBadgeW, full = kit::kBadgeW * kit::kBadgeH;
    const auto key_px = [&](uint16_t col) { return count_px(40, 240, x0, x1, col); };
    t = open_and_settle(ui, kConnTabAlias, t);            // Charger sheet: PD 5V, PD 20V, then EPR / PPS / AVS "none"
    dump_panel("k2_sheet_keys_charger");
    CHECK(key_px(kit::kKindFill[1]) > full / 2 && key_px(kit::kKindFill[1]) <= full);
    CHECK(key_px(kInk2) > 3 * full / 2 && key_px(kInk2) <= 3 * full);
    CHECK_EQ(key_px(kit::kKindFill[2]) + key_px(kit::kKindFill[3]) + key_px(kit::kKindFill[4]), 0);
    g_stub.sink_seen.valid = true; g_stub.sink_seen.n = 3;   // the Sink sheet's fixed row is keyed PD too; its head chip is filled
    g_stub.sink_seen.raw = {(100u << 10) | 300u, (180u << 10) | 300u, 0xC0DC213Cu};
    t = open_and_settle(ui, kConnTabAlias + 2, t);
    for (int i = 0; i < 12 && key_px(kit::kKindFill[1]) == 0; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 50); settle(ui, t += 50); }
    dump_panel("k2_sheet_keys_sink");    CHECK(key_px(kit::kKindFill[1]) > full / 2 && key_px(kit::kKindFill[1]) <= full);
    g_stub.sink_seen = {};
    unplug_charger(ui, t);                                // LAST: every key grey
    t = open_and_settle(ui, kConnTabAlias, t);
    dump_panel("k2_sheet_keys_charger_stale");
    CHECK_EQ(key_px(kit::kKindFill[1]), 0);
    CHECK(key_px(kInk2) > 4 * full / 2);
    {   // a device that was asked (Identify): the Sink head's PPS capability chip is filled in the kind colour, like the Charger's
        Ui &dev = fresh_ui();
        g_stub.ident_current = true;
        g_stub.sink_seen.valid = true; g_stub.sink_seen.n = 2;
        g_stub.sink_seen.raw = {(100u << 10) | 300u, 0xC0DC213Cu};
        open_and_settle(dev, kConnTabAlias + 2, 20000);
        dump_panel("k2_sheet_head_sink_pps");
        CHECK(count_px(0, 40, kOppRailThickness, kOppRailThickness + 208, kit::kKindFill[2]) > 100);
    }
}

// A detach ends the session: the held offers and cable stay readable but grey, a LAST pill, no amber and no green.
static void test_overview_slices_go_stale_on_detach() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    g_stub.cable_seq++;                                  // the cable's SOP' exchange was decoded: a scanned cable
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    for (int i = 0; i < 3; i++) {
        const SliceInk k = slice_ink(i);
        CHECK_EQ(k.last, 0);
        CHECK(k.hero > 0);
    }
    unplug_charger(ui, t);
    CHECK_EQ(held::shown_caps().valid, true);            // the offers are still held
    CHECK_EQ(held::cable_em().valid, true);
    for (int i = 0; i < 2; i++) {                        // Charger and Cable
        const SliceInk k = slice_ink(i);
        CHECK(k.last > 0);
        CHECK_EQ(k.amber, 0);
        CHECK_EQ(k.green, 0);
        CHECK_EQ(k.hero, 0);                             // the rows are grey, not full ink
    }
    CHECK_EQ(slice_ink(2).green, 0);
    {   // one LAST pill, not a leftover chip's text with LAST appended
        const Surface s{0, 0, LCD_WIDTH, LCD_HEIGHT};
        gfx_fill(s, 0, 100, LCD_WIDTH, 20, kBg);
        kit::draw_chip(s, 60, 102, "LAST", kStale, kBg);
        const int ref = count_px(100, 120, 0, LCD_WIDTH, kStale);
        CHECK_EQ(slice_ink(0).last, ref);
    }
    // The same charger comes back: the slices are live again once caps arrive (nothing grey is left behind).
    g_stub.cc = 1; g_stub.pm.vbus_mv = 9000; g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    g_stub.session++;
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(slice_ink(0).last, 0);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

static void dump_cable_place_rotations(Ui &ui, uint32_t &t, const char *name);

// The Charger place after a detach (charger asleep, VBUS gone): the held contract paints grey with one LAST pill, no unit
// colour in the rows and no chips; the same charger waking up again restores colour and drops the pill.
static void test_charger_place_goes_stale_on_detach() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    ui.goto_page(kConnTabAlias, t += 100);               // the Charger place's own page
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), false);
    const int px0 = kOppRailThickness, px1 = kOppRailThickness + 208, hy0 = kit::kIdY, hy1 = kit::kIdY + kit::kSecHeadH + kit::kSecRowH;   // the heading and the headline row
    const int ly1 = kFooterY;
    auto unit_px = [&] { const int y = cp(ui).facts_y(); return count_px(y, ly1, px0, px1, kAmp) + count_px(y, ly1, px0, px1, kVolt); };
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kStale), 0);
    CHECK(unit_px() > 0);
    CHECK(count_px(hy0, hy1, px0, px1, kWatt) > 0);   // the headline watts in unit colour
    dump_cable_place_rotations(ui, t, "k2_charger_live");
    ui.goto_page(kConnTabAlias + 2, t += 100);           // the Device place, the same live scene
    settle(ui, t);
    dump_cable_place_rotations(ui, t, "k2_device_live");
    ui.goto_page(kConnTabAlias, t += 100);
    settle(ui, t);
    unplug_charger(ui, t);
    CHECK_EQ(held::shown_caps().valid, true);
    CHECK_EQ(cp(ui).overview_mode(), false);
    CHECK(count_px(hy0, hy1, px0, px1, kStale) > 0);    // the LAST pill
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kInk), 0);    // the head is grey
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kWatt), 0);
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kChip), 0);
    CHECK_EQ(unit_px(), 0);
    dump_cable_place_rotations(ui, t, "k2_charger_last");
    g_stub.cc = 1; g_stub.pm.vbus_mv = 9000; g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    g_stub.session++;
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kStale), 0);
    CHECK(unit_px() > 0);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// Back in the ring view goes Home from every ring page, Numbers (Detail) and Link included, and twice from an entered Link.
static void test_back_goes_home_from_every_ring_page() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    ui.goto_page(uint8_t(Page::Home), t);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);   // the ring view on Home
    for (int p = 1; p < ring::kCount; p++) {
        ui.goto_page(uint8_t(Page::Home), t += 50);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
        t = ring_to(ui, static_cast<ring::Pos>(p), t);
        CHECK_EQ(int(ui.ring_position()), p);
        CHECK_EQ(ui.ring_view(), true);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
        CHECK_EQ(ui.ring_view(), true);
    }
    ui.goto_page(uint8_t(Page::Detail), t += 50);              // the remote's page jump
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    ui.goto_page(uint8_t(Page::Home), t += 50);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);
    t = ring_to(ui, ring::Pos::Link, t, 50);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);     // entered Link
    CHECK_EQ(ui.ring_view(), false);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);   // out to the ring on Link
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    ui.on_button(Button::Back, ButtonEvent::Short, t += 50);   // then Home
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
}

// A new attach starts every slice from nothing at once: no offers, no cable, no Request of the last charger, whether or
// not caps ever arrive (a plain source) and without waiting for a session change.
static void test_new_attach_drops_the_last_session() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    g_stub.cable_seq++;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    unplug_charger(ui, t);
    CHECK_EQ(held::shown_caps().valid, true);
    g_stub.cc = 1; g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;   // a plain 5 V source: no caps follow
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    CHECK_EQ(held::shown_caps().valid, false);          // dropped at the edge, before any new caps
    CHECK_EQ(held::cable_em().valid, false);            // the CC detach made the cable stale
    CHECK_EQ(int(held::offer_source()), int(pd::OfferSource::None));
    for (int i = 0; i < 80; i++) ui.tick(t += 100);     // past the caps wait: the old list never comes back
    settle(ui, t);
    CHECK_EQ(held::shown_caps().valid, false);
    for (int i = 0; i < 3; i++) {
        const SliceInk k = slice_ink(i);
        CHECK_EQ(k.last, 0);
        CHECK_EQ(k.green, 0);
    }
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// A cable read on its own, after the charger left, is a fresh read: it is not grey, and the next attach keeps it.
static void test_standalone_cable_read_is_not_stale() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    g_stub.cable_seq++;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    unplug_charger(ui, t);
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
    g_stub.em.max_current_a = 3; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 60;
    g_stub.cable_seq++;                                 // the K2 read the cable itself (VCONN, no charger)
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    CHECK_EQ(slice_ink(1).last, 0);
    CHECK(slice_ink(1).hero > 0);
    g_stub.cc = 1; g_stub.pm.vbus_mv = 5000;           // a charger arrives on the same cable
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(held::cable_em().valid, true);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The charger leaves with VBUS while its CC line still reads: the cable read belonged to that session, so the Cable slice goes
// LAST with the Charger slice. The same cable on the next attach stays shown, LAST until a fresh read.
static void test_cable_slice_goes_stale_on_a_vbus_only_detach() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    g_stub.cable_seq++;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(slice_ink(1).last, 0);
    const pd::Emarker em = g_stub.em;
    g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0;   // g_stub.cc stays 1
    g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {}; g_stub.cable_full = {}; g_stub.cable_ans = {};
    for (int i = 0; i < 80; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 0);
    settle(ui, t);
    CHECK(slice_ink(0).last > 0);
    CHECK(slice_ink(1).last > 0);
    g_stub.pm.vbus_mv = 5000;                           // the same charger and cable come back, nothing read yet
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    CHECK_EQ(held::cable_em().valid, true);             // not a CC detach: the read stays shown
    settle(ui, t);
    CHECK(slice_ink(1).last > 0);
    g_stub.em = em; g_stub.cable_seq++;                 // the charger asks the cable
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(slice_ink(1).last, 0);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The Cable place in all four rotations as K2_DUMP panels (<name>_rot<N>), back on rotation 0 after.
static void dump_cable_place_rotations(Ui &ui, uint32_t &t, const char *name) {
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(r, t += 100);
        settle(ui, t);
        char n[64];
        std::snprintf(n, sizeof n, "%s_rot%d", name, r);
        dump_panel(n);
        CHECK_EQ(repaint_leaves(ui, n, t), 0);
    }
    ui.set_rotation(0, t += 100);
    settle(ui, t);
}

// Every Cable-place state with no read, in all four rotations (K2_DUMP panels k2_cable_empty_<state>_rot<N>): the hint under
// "Not read" is one action, true for that state (ui_connection.hpp empty_state).
static void cable_empty_scene(Ui &ui, uint32_t &t, int cc1, int cc2, int vbus, raclass::PullDown pdn, emk_attached::Mode mode) {
    g_stub.em = {}; g_stub.cc = 0; g_stub.pm = {}; g_stub.pm.vbus_mv = vbus; g_stub.pm_online = true;
    g_stub.pull_down = pdn; g_stub.cable_read = {mode, 0};
    set_cc(cc1, cc2);
    ui.goto_page(kConnTabAlias + 1, t += 100);   // the Cable place
    settle(ui, t);
}
static void test_cable_empty_hints_render() {
    struct S { const char *name; int cc1, cc2, vbus; raclass::PullDown pdn; emk_attached::Mode mode; bool inl = false; };
    const S states[] = {
        {"none", 0, 0, 0, raclass::PullDown::NotProbed, emk_attached::Mode::None},
        {"silent_alone", 0, 0, 0, raclass::PullDown::Cc2, emk_attached::Mode::Alone},
        {"silent_vbus", 0, 0, 5000, raclass::PullDown::Cc2, emk_attached::Mode::Alone},
        {"nochip", 0, 0, 0, raclass::PullDown::None, emk_attached::Mode::Alone},
        {"via_cable", 3000, 0, 0, raclass::PullDown::NotProbed, emk_attached::Mode::None},
        {"direct", 3000, 3000, 0, raclass::PullDown::NotProbed, emk_attached::Mode::None},
        {"silent_via_cable", 3000, 0, 0, raclass::PullDown::Cc2, emk_attached::Mode::Alone},
        {"inline", 0, 0, 0, raclass::PullDown::NotProbed, emk_attached::Mode::None, true},
    };
    for (const S &s : states) {
        Ui &ui = fresh_ui();
        uint32_t t = 90000;
        cable_empty_scene(ui, t, s.cc1, s.cc2, s.vbus, s.pdn, s.mode);
        if (s.inl) {
            make_inline(ui, t += 100);
            t += 300;
            settle(ui, t);
        }
        char n[64];
        std::snprintf(n, sizeof n, "k2_cable_empty_%s", s.name);
        dump_cable_place_rotations(ui, t, n);
    }
    g_stub.adc.reset(); g_stub.pull_down = raclass::PullDown::NotProbed; g_stub.cable_read = {};
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// A bare cable whose re-read gets no answer: the last good read stays shown, LAST on the slice and grey on the Cable place.
static void test_failed_cable_reread_marks_the_read_last() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    unplug_charger(ui, t);
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 100;
    g_stub.cable_seq++;                                 // a VCONN read that answered
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(slice_ink(1).last, 0);
    g_stub.ra_on = true;                                // the Ra mode refuses the VCONN read: no read ran, nothing goes stale
    g_stub.scan_result = false;
    ui.run_action(Action::EmarkerScan, t += 100);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    g_stub.ra_on = false;
    g_stub.em = {};                                     // the driver drops its copy when a read starts
    g_stub.scan_result = false;                         // and this one hears nothing
    ui.run_action(Action::EmarkerScan, t += 100);
    CHECK_EQ(int(g_stub.last_scan_mode), int(pd::EmarkerMode::Vconn));
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(held::cable_em().valid, true);
    CHECK_EQ(int(ui.link().cable_stale()), 1);
    CHECK(slice_ink(1).last > 0);
    ui.goto_page(kConnTabAlias + 1, t += 100);          // the Cable place's own page
    settle(ui, t);
    const int hx1 = kOppRailThickness + 120, hy0 = kit::kIdY, hy1 = kit::kIdY + kit::kSecHeadH + kit::kSecRowH;   // the heading and the headline row
    CHECK_EQ(count_px(hy0, hy1, kOppRailThickness, hx1, kInk), 0);   // the head is dim, like the stale slice
    CHECK(count_px(hy0, hy1, kOppRailThickness, hx1, kInk2) > 0);
    // Grey everywhere, like the slice: a LAST pill instead of the W/EPR chips, no unit colour in the rows.
    const int px0 = kOppRailThickness, px1 = kOppRailThickness + 208, ly0 = cp(ui).facts_y(), ly1 = kFooterY;
    auto unit_px = [&] { return count_px(ly0, ly1, px0, px1, kAmp) + count_px(ly0, ly1, px0, px1, kVolt) +
                                count_px(ly0, ly1, px0, px1, kOk); };
    CHECK(count_px(hy0, hy1, px0, px1, kStale) > 0);
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kChip), 0);
    CHECK_EQ(unit_px(), 0);
    dump_cable_place_rotations(ui, t, "k2_cable_last");
    pd::Emarker fresh = held::cable_em();
    g_stub.em = fresh; g_stub.scan_result = true;
    g_stub.cable_seq++;                                 // a fresh read that answered: colours and chips come back
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    CHECK_EQ(count_px(hy0, hy1, px0, px1, kStale), 0);
    CHECK(count_px(hy0, hy1, px0, px1, kChip) > 0);
    CHECK(unit_px() > 0);
    dump_cable_place_rotations(ui, t, "k2_cable_fresh");
    g_stub.scan_result = true;
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// A bare cable read live on the Link overview: the presence pulse runs every 3 s; two "no pull-down" verdicts in a row turn
// the read LAST, the pulses stop, and a fresh read clears it.
static void bare_cable_read(Ui &ui, uint32_t &t) {
    inline_pd_scene(ui, t);
    unplug_charger(ui, t);
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
    g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 100;
    g_stub.cable_seq++;                                 // a VCONN read that answered
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    g_stub.presence_probes = 0;
}

static void run_s(Ui &ui, uint32_t &t, int s) { for (int i = 0; i < s * 10; i++) ui.tick(t += 100); }

static void test_presence_marks_an_unplugged_cable_last() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    bare_cable_read(ui, t);
    CHECK_COND(cp(ui).overview_mode());
    CHECK_COND(cp(ui).facts().charger);                 // the held offers still show: the check reads the live link, not them
    run_s(ui, t, 4);
    CHECK_EQ(g_stub.presence_probes, 1);                // the cable is there: nothing changes
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    g_stub.presence = raclass::PullDown::None;          // pulled out
    run_s(ui, t, 3);
    CHECK_EQ(g_stub.presence_probes, 2);
    CHECK_EQ(int(ui.link().cable_stale()), 0);          // one miss is debounced
    run_s(ui, t, 3);
    CHECK_EQ(g_stub.presence_probes, 3);
    CHECK_EQ(int(ui.link().cable_stale()), 1);
    settle(ui, t);
    CHECK_COND(slice_ink(1).last > 0);
    run_s(ui, t, 7);
    CHECK_EQ(g_stub.presence_probes, 3);                // LAST: no more pulses
    g_stub.presence = raclass::PullDown::Cc1;
    g_stub.cable_seq++;                                 // a fresh read clears LAST, the check runs again
    run_s(ui, t, 4);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    CHECK_EQ(g_stub.presence_probes, 4);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The pulse steps in the driver (it held the main loop ~410 ms every 3 s): its verdict lands ticks later, no second pulse starts
// while one runs, and two misses still make the read LAST.
static void test_presence_pulse_lands_on_a_later_tick() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    bare_cable_read(ui, t);
    g_stub.probe_steps = 5;                             // five ticks in flight
    g_stub.presence = raclass::PullDown::None;          // pulled out
    int ticks = 0;
    while (g_stub.presence_probes == 0 && ticks++ < 100) ui.tick(t += 100);
    CHECK_EQ(g_stub.presence_probes, 1);
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    CHECK_EQ(g_stub.presence_probes, 1);                // in flight: no second pulse
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    run_s(ui, t, 3);
    CHECK_EQ(g_stub.presence_probes, 2);
    run_s(ui, t, 1);
    CHECK_EQ(int(ui.link().cable_stale()), 1);          // the second miss landed
    g_stub.probe_steps = 0;
    g_stub.presence = raclass::PullDown::Cc1;
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The Cable place runs the check too; the other places and pages do not.
static void test_presence_runs_on_the_cable_place_only() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    bare_cable_read(ui, t);
    ui.goto_page(kConnTabAlias + 1, t += 100);          // the Cable place
    run_s(ui, t, 4);
    CHECK_EQ(g_stub.presence_probes, 1);
    ui.goto_page(kConnTabAlias, t += 100);              // the Charger place
    run_s(ui, t, 7);
    CHECK_EQ(g_stub.presence_probes, 1);
    ui.goto_page(0, t += 100);                          // Home
    run_s(ui, t, 7);
    CHECK_EQ(g_stub.presence_probes, 1);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// Every guard alone stops the pulse: screen off, VBUS up, a sink downstream, a sink seen, the Ra mode, a port owner, a
// charger's Rp waiting on CC with VBUS dark.
static void test_presence_guards_stop_the_pulse() {
    for (int guard = 0; guard < 8; guard++) {   // 7: no guard, the control
        Ui &ui = fresh_ui();
        uint32_t t = 90000;
        bare_cable_read(ui, t);
        switch (guard) {
        case 0: ui.set_paint_enabled(false, t); break;
        case 1: g_stub.pm.vbus_mv = 900; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = raguard::kVbusAttachedMv; break;
        case 2: g_stub.sink_downstream = true; break;
        case 3: g_stub.contract.valid = true; break;
        case 4: g_stub.ra_on = true; break;
        case 5: g_stub.listen_on = true; break;   // a listen window owns the port (Ui::auto_read_block)
        case 6: set_cc(3300, 0); break;
        default: break;
        }
        g_stub.presence = raclass::PullDown::None;
        run_s(ui, t, 10);
        CHECK_EQ(g_stub.presence_probes, guard == 7 ? 2 : 0);
        CHECK_EQ(int(ui.link().cable_stale()), guard == 7 ? 1 : 0);
        g_stub = StubState();
    }
}

// Orientation A (the chip's Ra on CC2): no pulse at all, the idle CC2 level alone says the cable left.
static void test_presence_orientation_a_reads_cc2_only() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    bare_cable_read(ui, t);
    g_stub.cable_ans.orientation = 1;
    set_cc(6, 0);                                       // Ra holds CC2 collapsed
    run_s(ui, t, 7);
    CHECK_EQ(int(ui.link().cable_stale()), 0);
    set_cc(6, 1690);                                    // back at the bias net
    run_s(ui, t, 7);
    CHECK_EQ(int(ui.link().cable_stale()), 1);
    CHECK_EQ(g_stub.presence_probes, 0);
    g_stub.adc = {}; g_stub.cable_ans = {};
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The inline sink leaves while the charger stays: the last Request is a past one (LAST, no OK chip) until a sink asks again.
static void test_sink_slice_goes_stale_when_the_sink_leaves() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    inline_pd_scene(ui, t);
    CHECK_EQ(slice_ink(2).last, 0);
    CHECK(slice_ink(2).hero > 0);
    g_stub.pm.current_ma = 0;                          // the phone is unplugged; the charger's VBUS stays
    for (int i = 0; i < 70; i++) ui.tick(t += 100);     // past the inline quiet window
    CHECK_EQ(int(ui.link().attached()), 1);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
    settle(ui, t);
    CHECK(slice_ink(2).last > 0);
    CHECK_EQ(slice_ink(2).green, 0);
    CHECK_EQ(slice_ink(2).amber, 0);
    CHECK_EQ(slice_ink(2).hero, 0);
    g_stub.pm.current_ma = 2000;                        // another device draws behind the K2: a live session again
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
    CHECK_EQ(slice_ink(2).last, 0);
    g_stub.em = {}; g_stub.caps = {}; g_stub.contract = {};
}

// The Charger slice's revision chip: a bare rev-2 header proves no minor, so it reads the wire name the other views use (PD3.x);
// an offer or a Revision message that proves more names it (PD3.1 for EPR, PD3.2 for SPR AVS, PD3.3 for RMDO 3.3).
// One PD-version rule on the Charger slice and the Charger page header: a rev-2 charger whose EPR list was seen reads PD3.1 on both
// (the header used to read the wire name, PD3.x, beside the slice's PD3.1).
// One headline-watts rule on the Charger slice and the Charger page header: with no Source_Capabilities_Extended the hero is the best
// offer of the merged list (the EPR list's 28 V 5 A: 140W), as on the slice (HW 884: the header read 105W, the slice 140W).
static void test_charger_header_hero_matches_slice() {
    auto header_hero = [](bool epr_list, const char *name) {
        Ui &ui = fresh_ui();
        uint32_t t = 27000;
        attach_charger(ui, t);
        g_stub.epr_info_caps = {};
        g_stub.ext = {};
        if (epr_list) {
            g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.num_pdos = 8;
            g_stub.epr_info_caps.pdos[0] = g_stub.caps.pdos[0]; g_stub.epr_info_caps.pdos[1] = g_stub.caps.pdos[1];
            g_stub.epr_info_caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, (560u << 10) | 500u, 140000};
        } else {   // the reference: a 140 W offer in the list itself
            g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 28000, 28000, 5000, (560u << 10) | 500u, 140000};
            g_stub.caps.num_pdos = 3; g_stub.caps.rx_count++;
            for (int i = 0; i < 3; i++) ui.tick(t += 100);
        }
        ui.open_connection(conn::Tab::Source, t);
        settle(ui, t);
        dump_panel(name);
        std::vector<uint16_t> px;
        for (int y = 2; y < 26; y++)
            for (int x = 16; x < 82; x++) px.push_back(g_panel[y * LCD_WIDTH + x]);
        g_stub.epr_info_caps = {};
        g_stub.ext = {};
        g_stub.caps = {};
        return px;
    };
    const auto merged = header_hero(true, "k2_hero_merged");   // 140W: the EPR list's best offer
    const auto listed = header_hero(false, "k2_hero_listed");  // 140W: the list's own best offer
    CHECK(merged == listed);
}

static void test_charger_header_pd_label_matches_slice() {
    // The header's label cell (right of the 140W hero, left of the EPR chip), rotation 0; k2_pdlabel_*.panel under K2_DUMP.
    auto header_label = [](int scene, const char *name) {
        Ui &ui = fresh_ui();
        uint32_t t = 26000;
        attach_charger(ui, t);
        g_stub.epr_info_caps = {};
        g_stub.ext = {};
        if (scene == 1) {   // the EPR list was seen: 28 V 5 A at position 8
            g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.num_pdos = 8;
            g_stub.epr_info_caps.pdos[0] = g_stub.caps.pdos[0]; g_stub.epr_info_caps.pdos[1] = g_stub.caps.pdos[1];
            g_stub.epr_info_caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, (560u << 10) | 500u, 140000};
        } else {   // the same 140W hero as the EPR list's 28 V 5 A, so the label sits at the same x
            g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 28000, 28000, 5000, (560u << 10) | 500u, 140000};
            g_stub.caps.num_pdos = 3; g_stub.caps.rx_count++;
            for (int i = 0; i < 3; i++) ui.tick(t += 100);
            if (scene == 2) g_stub.ext.revision = {true, 3, 1, 0, 0};   // a Revision message: 3.1 by another proof
        }
        ui.open_connection(conn::Tab::Source, t);
        settle(ui, t);
        dump_panel(name);
        std::vector<uint16_t> px;
        // The heading's first chip (the label; the chips are right-aligned, so it starts at the first ink after the name).
        const int y0 = kit::kIdY, y1 = kit::kIdY + kit::kSecHeadH;
        int x0 = kOppRailThickness + 60;
        while (x0 < kOppRailThickness + 200 && count_px(y0, y1, x0, x0 + 1, kBg) == y1 - y0) x0++;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x0 + 30; x++) px.push_back(g_panel[y * LCD_WIDTH + x]);
        g_stub.epr_info_caps = {};
        g_stub.ext = {};
        g_stub.caps = {};
        return px;
    };
    const auto bare = header_label(0, "k2_pdlabel_bare");      // PD3.x
    const auto epr = header_label(1, "k2_pdlabel_epr");        // PD3.1, as the slice
    const auto rmdo = header_label(2, "k2_pdlabel_rmdo");      // PD3.1
    CHECK(epr != bare);
    CHECK(epr == rmdo);
}

static void test_charger_slice_revision_chip_names_the_wire_revision() {
    Ui &ui = fresh_ui();
    uint32_t t = 90000;
    attach_charger(ui, t);                               // spec_rev 2 caps, no EPR, no SPR AVS, no RMDO
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    const int x0 = kOppRailThickness, x1 = x0 + 208;
    // A normal-state revision is dim text on the tag line's right slot. x0+60 clears the CHARGER overline; the drill chevron is kFocusBar ink.
    // The revision is the heading's last chip (5 cells, a 38 px box ending at kSecChipEnd); the offer count sits left of it.
    const int cx = x0 + kit::kSecChipEnd - 38;
    auto chip_ink = [&]() { return count_px(2, 2 + kit::kSecHeadH, cx, x1, kDim); };
    const int ink0 = chip_ink();
    CHECK(ink0 > 0);
    CHECK_EQ(count_px(2, 2 + kit::kSecHeadH, x0 + 60, x0 + kit::kSecChipEnd, kChip), 0);
    const Surface s{0, 0, LCD_WIDTH, LCD_HEIGHT};
    const uint16_t ground = g_panel[3 * LCD_WIDTH + x0 + 5];
    auto ref_ink = [&](const char *txt) {
        gfx_fill(s, 0, 100, LCD_WIDTH, 20, ground);
        kit::draw_chip(s, 60, 102, txt, ground, kDim, 0, ground);
        return count_px(100, 120, 0, LCD_WIDTH, kDim);
    };
    CHECK_EQ(ink0, ref_ink(pd::wire_revision_name(2)));
    CHECK(ref_ink("PD3.x") != ref_ink("PD3.1"));   // full-ink counts of x and 0 tie in dim text; 1 differs
    // The shape tells x from 0 where the count cannot: the ink's moment about its own top-left corner.
    auto moment = [&](int y0, int y1, int xa, int xb) {
        int mx = xb, my = y1; long m = 0;
        for (int y = y0; y < y1; y++) for (int x = xa; x < xb; x++) if (g_panel[y * LCD_WIDTH + x] == kDim) { mx = x < mx ? x : mx; my = y < my ? y : my; }
        for (int y = y0; y < y1; y++) for (int x = xa; x < xb; x++) if (g_panel[y * LCD_WIDTH + x] == kDim) m += long(x - mx + 1) * (y - my + 1);
        return m;
    };
    settle(ui, t += 100);
    const long chip_m = moment(2, 2 + kit::kSecHeadH, cx, x1);
    (void)ref_ink("PD3.x");
    CHECK_EQ(chip_m, moment(100, 120, 0, LCD_WIDTH));
    (void)ref_ink("PD3.0");
    CHECK(chip_m != moment(100, 120, 0, LCD_WIDTH));

    // Adding an SPR AVS APDO derives PD3.2.
    g_stub.caps.pdos[g_stub.caps.num_pdos++] = {pd::PdoType::Avs, 9000, 20000, 2000, 0xE00190C8u, 40000};
    g_stub.caps.rx_count++;
    settle(ui, t += 100);
    CHECK_EQ(chip_ink(), ref_ink("PD3.2"));

    // An RMDO reporting 3.3 upgrades the badge to PD3.3.
    g_stub.ext.revision = {true, 3, 3, 1, 0};
    settle(ui, t += 100);
    CHECK_EQ(chip_ink(), ref_ink("PD3.3"));

    g_stub.ext = {};
    g_stub.caps = {};
}

// The Charger tab leads with the four offer groups (SPR, EPR, PPS, AVS), a dim "none" for a group the source does not offer,
// then who made them (ID). A 100 W bank: no EPR, no AVS.
static void test_source_tab_offer_groups_bank() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 6;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 12000, 12000, 3000, 0, 36000};
    g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
    g_stub.caps.pdos[4] = {pd::PdoType::Fixed, 20000, 20000, 3000, 0, 60000};
    g_stub.caps.pdos[5] = {pd::PdoType::Pps, 5000, 21000, 3000, 0, 63000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    uint32_t t = 21000;
    ui.tick(t);
    set_id(g_stub.vdm, 0x2B01, 0x0000, "Unknown");
    show(ui, 0, t);
    CHECK(place_row_split_is(0, "5/9/12/15/20V", " 3A", kVolt, kAmp));
    CHECK(place_row_value_is(1, "none", kFaint));
    CHECK(place_row_split_is(2, "5-21V", " 3A", kVolt, kAmp));
    CHECK(place_row_value_is(3, "none", kFaint));
    g_stub.vdm = {}; g_stub.caps = {};
}

// A 140 W EPR source: the extra offers split by kind, the AVS range is rated in watts.
static void test_source_tab_offer_groups_epr() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 10; g_stub.caps.epr = true;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
    g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.pdos[4] = {pd::PdoType::Pps, 3300, 21000, 5000, 0, 105000};
    g_stub.caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000};
    g_stub.caps.pdos[8] = {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    uint32_t t = 21000;
    ui.tick(t);
    set_id(g_stub.vdm, 0x2B01, 0x0000, "Unknown");
    show(ui, 0, t);
    CHECK(place_row_split_is(0, "5/9/15V", " 3A", kVolt, kAmp));
    CHECK(place_row_split_is(1, "20V", " 5A", kVolt, kAmp));
    CHECK(place_row_split_is(2, "28V", " 5A", kVolt, kAmp));
    CHECK(place_row_split_is(3, "3.3-21V", " 5A", kVolt, kAmp));
    CHECK(place_row_split_is(4, "15-28V", " 140W", kVolt, kWatt));
    g_stub.vdm = {}; g_stub.caps = {};
}

// The Source tab's header band (the hero and its row).
static uint64_t hero_hash() {
    uint64_t h = 1469598103934665603ull;
    for (int y = 0; y < 46; y++)
        for (int x = 16; x < 224; x++) h = (h ^ g_panel[y * LCD_WIDTH + x]) * 1099511628211ull;
    return h;
}

static void test_source_tab_hero_follows_the_pdp() {   // name kept for the run order: the hero is the top mode, never the PDP
    // ZIMI 50W (user walk 2026-12-05): PDP 50 in its extended caps, offers 5/9/12/15V 3A, 20V 2A, PPS 5-11V 3A, 5-20V 2A. The Link
    // hero is its top mode, 15V 3A = 45W, with or without the extended caps; a 5 A offer (as a 5 A cable spoof unlocks) lifts it.
    auto hero = [](uint8_t pdp_w, uint8_t epr_pdp_w, uint16_t pps_ma) {
        Ui &ui = fresh_ui();
        make_inline(ui, 20000);
        g_stub.pm_online = true;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 7;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 12000, 12000, 3000, 0, 36000};
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
        g_stub.caps.pdos[4] = {pd::PdoType::Fixed, 20000, 20000, 2000, 0, 40000};
        g_stub.caps.pdos[5] = {pd::PdoType::Pps, 5000, 11000, pps_ma, 0, uint32_t(11u * pps_ma)};
        g_stub.caps.pdos[6] = {pd::PdoType::Pps, 5000, 20000, 2000, 0, 40000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.ext.caps_ext.valid = pdp_w != 0; g_stub.ext.caps_ext.pdp_w = pdp_w; g_stub.ext.caps_ext.epr_pdp_w = epr_pdp_w;
        g_stub.pd_seen_attach = true;
        static uint32_t session = 100;
        g_stub.session = ++session;   // a new attach each: the append-only offer book starts over (and over again for the next test)
        uint32_t t = 21000;
        ui.tick(t);
        show(ui, 0, t);
        const uint64_t h = hero_hash();
        g_stub.ext.caps_ext = {};
        g_stub.vdm = {}; g_stub.caps = {};
        return h;
    };
    const uint64_t best = hero(0, 0, 3000);   // 45W
    CHECK(hero(50, 0, 3000) == best);         // never the PDP's 50W
    CHECK(hero(50, 140, 3000) == best);
    CHECK(hero(0, 0, 5000) != best);          // 5 A unlocked: 55W
}

// Overview slices, facts only (user decision 2026-11-25): a small line only when it adds a fact the head and chips lack; no
// action hints. Every reachable slice state is dumped (k2_slice_<state>_rot<N>.panel) for the before/after renders.
// A section's row `row` (portrait): the pixels unlike the ground at its right end; 0 past the section's rows.
static int stack_row_ink(int idx, int row) {
    const int y0 = sec_y(idx) + kit::kSecHeadH + row * kit::kSecRowH, x0 = kOppRailThickness + kit::kSecBadgeX;
    const int x1 = kOppRailThickness + 203;
    if (y0 + kit::kSecRowH > sec_rows_end(idx)) return 0;
    int n = 0;
    for (int y = y0; y < y0 + kit::kSecRowH; y++) {
        const uint16_t ref = g_panel[y * LCD_WIDTH + kOppRailThickness + 206];
        for (int x = x0; x < x1; x++) n += g_panel[y * LCD_WIDTH + x] != ref;
    }
    return n;
}
// A state section's dim line `line` (0, 1): its rows under the state word.
static int slice_line_ink(int idx, int line) { return stack_row_ink(idx, 1 + line); }

static void slice_dump(Ui &ui, uint32_t &t, const char *state, bool all_rot = false) {
    t = run_ticks(ui, t, 30);   // past the wake toast
    for (int r = 0; r < (all_rot ? 4 : 1); r++) {
        ui.set_rotation(r, t += 100);
        settle(ui, t);
        char name[64];
        std::snprintf(name, sizeof name, "k2_slice_%s_rot%d", state, r);
        dump_panel(name);
        CHECK_EQ(repaint_leaves(ui, name, t), 0);
    }
    if (all_rot) {
        ui.set_rotation(0, t += 100);
        settle(ui, t);
    }
}

// The page's offer book outlives a Ui (the previous case's charger would show LAST): a new session empties it.
static Ui &blank_ui() {
    static uint32_t session = 1000;
    Ui &ui = fresh_ui();
    g_stub.session = ++session;
    held::reset();
    return ui;
}

// FNV-1a over a section's rows: tells a repaint of the section apart from no change.
static uint32_t sec_hash(int idx) {
    uint32_t h = 2166136261u;
    for (int y = sec_y(idx); y < sec_rows_end(idx); y++)
        for (int x = kOppRailThickness; x < kOppRailThickness + 206; x++) h = (h ^ g_panel[y * LCD_WIDTH + x]) * 16777619u;
    return h;
}

// pattern vbus-cut-rp-stays: the hold starts while the Link overview is open (the charger cuts VBUS mid-view). The Charger slice
// repaints to VBUS cut (a second line it has no other way to show here), and back to the plain no-PD slice when the hold ends.
static void test_charger_slice_follows_a_vbus_cut_hold() {
    Ui &ui = blank_ui();
    g_stub.pm.vbus_mv = 2340; g_stub.cc = 1;
    g_stub.pin = 1;
    uint32_t t = run_ticks(ui, 20000, 19);
    set_cc(1660, 3300);
    t = open_overview(ui, t);
    t = run_ticks(ui, t, 30);
    settle(ui, t);
    const uint32_t plain = sec_hash(0);
    CHECK_EQ(slice_line_ink(0, 1), 0);
    g_stub.trial_cut = 1;
    t = run_ticks(ui, t, 10);
    settle(ui, t);
    CHECK(sec_hash(0) != plain);
    CHECK(slice_line_ink(0, 0) > 0);
    CHECK(slice_line_ink(0, 1) > 0);                            // "Rd held on CC1"
    const uint32_t cc1 = sec_hash(0);
    g_stub.trial_cut = 2;                                       // the line digit follows the held line
    t = run_ticks(ui, t, 10);
    settle(ui, t);
    CHECK(sec_hash(0) != cc1);
    CHECK(sec_hash(0) != plain);
    g_stub.trial_cut = 0;
    t = run_ticks(ui, t, 10);
    settle(ui, t);
    CHECK_EQ(sec_hash(0), plain);
}

static void test_overview_slices_facts_only() {
    {   // nothing anywhere: CHARGER No charger, CABLE Not read, SINK None, heads alone
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        uint32_t t = open_overview(ui, 20000);
        slice_dump(ui, t, "empty", true);
        CHECK_EQ(slice_line_ink(0, 0) + slice_line_ink(0, 1), 0);
        CHECK_EQ(slice_line_ink(2, 0) + slice_line_ink(2, 1), 0);
    }
    {   // a chipless cable probed alone: a Stack slice, 60W, rows 3A 20V 3A and USB unknown, foot "no e-mark"
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        g_stub.pull_down = raclass::PullDown::None;
        uint32_t t = open_overview(ui, 20000);
        slice_dump(ui, t, "plain", true);
        CHECK(stack_row_ink(1, 0) > 0);      // unfocused: the rating row alone
        CHECK_EQ(stack_row_ink(1, 1), 0);
    }
    {   // a chip on CC that did not answer
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        g_stub.pull_down = raclass::PullDown::Cc1;
        uint32_t t = open_overview(ui, 20000);
        slice_dump(ui, t, "chip_silent");
        CHECK_EQ(slice_line_ink(1, 0) + slice_line_ink(1, 1), 0);
    }
    {   // a charger waiting with Rp and no VBUS: Ready WAIT
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        g_stub.rescan_result = rescan::Result::Cycled;
        set_cc(3300, 8);
        uint32_t t = run_ticks(ui, 12000, 10);
        t = open_overview(ui, t);
        slice_dump(ui, t, "waiting");
        CHECK_EQ(slice_line_ink(0, 0) + slice_line_ink(0, 1), 0);
    }
    {   // a sleeping source: Ready ASLEEP
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        asleep_port(ui);
        uint32_t t = run_ticks(ui, 12000, 10);
        t = open_overview(ui, t);
        slice_dump(ui, t, "asleep");
        CHECK_EQ(slice_line_ink(0, 0) + slice_line_ink(0, 1), 0);
    }
    {   // a dual-role bank toggling Rp
        Ui &ui = blank_ui();
        g_stub.pm_online = true;
        g_stub.rescan_result = rescan::Result::Cycled;
        uint32_t t = drp_ticks(ui, 12000, 15);
        ui.open_place(bench::Place::Charger, t);
        t = drp_ticks(ui, t, 60);
        CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
        while (ui.painting()) ui.tick(t += 2);
        dump_panel("k2_slice_dual_role_rot0");
    }
    {   // a 5 V source drawn from with no PD seen: Missed PD, 0W live
        Ui &ui = blank_ui();
        g_stub.cc = 1; g_stub.pm.vbus_mv = 5030; g_stub.pm.current_ma = 70;
        g_stub.pin = 1;                     // the K2 holds Rd: its own sink, nothing inline
        g_stub.caps.valid = false;
        g_stub.typec_ma_val = 1500;
        uint32_t t = run_ticks(ui, 30000, 19);
        t = open_overview(ui, t);
        slice_dump(ui, t, "missed_pd");
    }
    {   // pattern vbus-cut-rp-stays: the charger cut VBUS (2.34 V left), kept its Rp, our Rd held on CC1: VBUS cut WARN, two lines
        Ui &ui = blank_ui();
        g_stub.pm.vbus_mv = 2340; g_stub.cc = 1;
        g_stub.pin = 1;
        g_stub.trial_cut = 1;
        uint32_t t = run_ticks(ui, 20000, 19);
        set_cc(1660, 3300);
        t = open_overview(ui, t);
        slice_dump(ui, t, "vbus_cut", true);
        CHECK(slice_line_ink(0, 0) > 0);
        CHECK(slice_line_ink(0, 1) > 0);
        g_stub.trial_cut = 0;
    }
    {   // a 3 A Rp, no PD traffic, the K2 holds Rd: NO PD charger, K2 SELF sink
        Ui &ui = blank_ui();
        g_stub.pm.vbus_mv = 5000; g_stub.cc = 1;
        g_stub.pin = 1;
        uint32_t t = run_ticks(ui, 20000, 19);
        set_cc(1678, 3300);
        t = open_overview(ui, t);
        slice_dump(ui, t, "no_pd_live");
        CHECK(stack_row_ink(2, 0) > 0);      // the K2's own sink: "K2" and the live V A, no restatement under it
        CHECK_EQ(slice_line_ink(2, 0), 0);
    }
    {   // a load draws through the K2 with no PD seen: In use
        Ui &ui = blank_ui();
        g_stub.pm.vbus_mv = 5000; g_stub.cc = 1; g_stub.pd_seen_attach = true;
        uint32_t t = run_ticks(ui, 20000, 58);
        set_cc(1676, 3303);
        g_stub.pm.current_ma = 400;
        t = run_ticks(ui, t, 3);
        t = open_overview(ui, t);
        slice_dump(ui, t, "in_use");
        CHECK_EQ(slice_line_ink(2, 1), 0);
        g_stub.pm.current_ma = 0;
    }
    {   // charger, read cable and a sink's Request, sniffed inline
        Ui &ui = blank_ui();
        uint32_t t = 90000;
        inline_pd_scene(ui, t);
        g_stub.cable_seq++;                  // a scanned cable: it goes LAST on the detach too
        slice_dump(ui, t, "inline_pd", true);
        unplug_charger(ui, t);
        slice_dump(ui, t, "inline_pd_last");
        g_stub.em = {};
    }
    {   // a 140 W charger through a 60 W cable (bottleneck), then the charger throttles (PEAK)
        Ui &ui = blank_ui();
        make_inline(ui, 50000);
        g_stub.pm_online = true; g_stub.pd_seen_attach = true;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.epr = true; g_stub.caps.num_pdos = 3;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
        g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
        g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.pid = 0x1234; g_stub.em.vendor_str = "TI";
        g_stub.em.speed_str = "USB4 Gen3"; g_stub.em.latency_str = "<10 ns (~1 m)";
        g_stub.em.max_current_a = 3; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 60;
        uint32_t t = run_ticks(ui, 51000, 12);
        t = open_overview(ui, t);
        slice_dump(ui, t, "bottleneck");
        g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 3000, 0, 60000};
        t = run_ticks(ui, t, 12);
        slice_dump(ui, t, "throttled");
        g_stub.em = {};
    }
    {   // a 100 W charger with a chipless cable: LIMIT replaces PLAIN, so the line keeps "no chip"
        Ui &ui = blank_ui();
        make_inline(ui, 50000);
        g_stub.pm_online = true; g_stub.pd_seen_attach = true;
        g_stub.pull_down = raclass::PullDown::None;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        uint32_t t = run_ticks(ui, 51000, 12);
        t = open_overview(ui, t);
        slice_dump(ui, t, "plain_limit");
    }
    {   // a device read alone (DRP Identify)
        Ui &ui = blank_ui();
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        uint32_t t = 12000;
        for (; t <= 13400; t += 100) {
            set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0);
            ui.tick(t);
        }
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = uint16_t((1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::SinkCap)) |
                                        (1u << int(pd::IdStep::Revision)));
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x18D1; g_stub.ident_identity.pid = 0x4EE7;
        g_stub.ident_identity.vendor = "Google";
        g_stub.ident.num_sink_pdos = 3;
        g_stub.ident.sink_pdos = {0x3601912Cu, 0x0002D12Cu, 0xC0DC323Cu, 0, 0, 0, 0};
        g_stub.ident.revision = 0x31200000u;
        ui.open_place(bench::Place::Charger, t);
        for (int i = 0; i < 12; i++) { set_cc(0, (t / 100) % 2 == 0 ? 3300 : 0); ui.tick(t += 100); }
        while (ui.painting()) ui.tick(t += 2);
        slice_dump(ui, t, "device_read");
        g_stub.ident_current = false;
    }
    {   // self-powered with a 5 V draw through: live W on both ends, no action hint under it
        Ui &ui = blank_ui();
        g_stub.self_powered = true;
        g_stub.cc = 1; g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 120;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        uint32_t t = run_ticks(ui, 20000, 5);
        t = open_overview(ui, t);
        slice_dump(ui, t, "live_5v", true);
        CHECK(stack_row_ink(2, 0) > 0);
        CHECK_EQ(slice_line_ink(2, 0), 0);
        g_stub.self_powered = false;
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// Sink "Save as twin" (row 3, after Ask device): dimmed with no device; inline it saves what the K2 holds at once, else the first
// OK arms (the run resets the link), the second asks the device and the end of the run says what was stored.
static Ui &sink_actions_at_twin_save(bool inl, uint32_t &t) {
    Ui &ui = fresh_ui();
    stub_twin_reset();
    t = 20000;
    if (inl) {   // a PD device behind a listing charger
        make_inline(ui, t);
        g_stub.pm_online = true;
        g_stub.pd_seen_attach = true;
        g_stub.ol_facts.far_pd_message = true;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    }
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    ui.goto_page(kConnTabAlias + 2, t += 100);                  // Sink Spec
    settle(ui, t);
    const int twin_row = inl ? 2 : 1;
    for (int i = 0; i < twin_row; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    return ui;
}

static twin::Twin phone_twin() {
    twin::Twin tw;
    tw.vid = 0x18D1;
    tw.pdos[tw.num_pdos++] = 0x3601912Cu;
    return tw;
}

static void test_sink_twin_save_row() {
    uint32_t t = 0;
    {
        Ui &ui = sink_actions_at_twin_save(false, t);
        CHECK_EQ(int(cp(ui).item(1).act), int(conn::Act::TwinSave));
        CHECK_STR(cp(ui).item(1).label, "Save as twin");
        CHECK_EQ(cp(ui).item(1).enabled, false);                // no device behind the K2
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.twin_saves, 0);
    }
    {
        Ui &ui = sink_actions_at_twin_save(true, t);
        CHECK_EQ(int(cp(ui).item(2).act), int(conn::Act::TwinSave));
        CHECK_EQ(cp(ui).item(2).enabled, true);
        settle(ui, t);
        dump_panel("k2_twinsave_row");                              // the focused row's note: learn inline
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);     // armed: the confirm toast over the focused row
        for (int r = 0; r < rotations(); r++) {
            ui.set_rotation(r, t += 50);
            settle(ui, t);
            char name[48];
            std::snprintf(name, sizeof name, "k2_twinsave_armed_rot%d", r);
            dump_panel(name);
        }
        ui.set_rotation(0, t += 50);
    }
}

static void test_sink_twin_save_direct() {
    uint32_t t = 0;
    Ui &ui = sink_actions_at_twin_save(true, t);
    g_stub.twin_held = true;
    g_stub.twin_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_learned.twin = phone_twin();
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.twin_saves, 1);
    CHECK_EQ(g_stub.twin_iq_starts, 0);                         // no reset: the record was in hand
    CHECK_EQ(int(g_stub.twins.size()), 1);
    CHECK_STR(ui.context().toast.view().data(), "Twin learned");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Ok));
    g_stub.twin_learned.twin.pdos[0] = 0x1A01912Cu;              // a dual-role device learned alone (a power bank): learn inline
    g_stub.twin_learned.twin.method = twin::Method::Alone;
    g_stub.ident.dual_role = pd::kIdDrpToggle;
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_STR(ui.context().toast.view().data(), "Saved. Best done inline");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
    g_stub.ident.dual_role = 0;
    g_stub.twin_learned.how = twin_hw::Learn::Store;
    g_stub.twin_learned.store.err = twin::Err::Full;
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_STR(ui.context().toast.view().data(), "Library full");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Error));
    g_stub.twin_learned.store.err = twin::Err::Floor;            // the volume at the journal floor
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_STR(ui.context().toast.view().data(), "Storage full");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Error));
}

static void test_sink_twin_save_asks_after_confirm() {
    uint32_t t = 0;
    {
        Ui &ui = sink_actions_at_twin_save(true, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.twin_iq_starts, 0);
        CHECK_STR(ui.context().toast.view().data(), "Resets the link. Confirm");
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.twin_iq_starts, 1);
        CHECK_EQ(g_stub.twin_iq_confirmed ? 1 : 0, 1);
        g_stub.twin_iq_status.phase = pd::IqPhase::Ask;
        ui.tick(t += 100);
        g_stub.twin_iq_learned.how = twin_hw::Learn::Ok;
        g_stub.twin_iq_learned.twin = phone_twin();
        g_stub.twin_iq_status.phase = pd::IqPhase::Done;
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        CHECK_EQ(int(g_stub.twins.size()), 1);
        CHECK_STR(ui.context().toast.view().data(), "Twin learned");
    }
    {   // the device never answered
        Ui &ui = sink_actions_at_twin_save(true, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        g_stub.twin_iq_learned.how = twin_hw::Learn::NoContract;
        g_stub.twin_iq_status.phase = pd::IqPhase::Done;
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        CHECK_STR(ui.context().toast.view().data(), "Device did not answer");
        CHECK_EQ(int(g_stub.twins.size()), 0);
    }
    {   // armed: OK reads Confirm; running: Back reads Stop and stops it, nothing saved
        Ui &ui = sink_actions_at_twin_save(true, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_STR(ok_label(ui), "Confirm");
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        g_stub.twin_iq_status.phase = pd::IqPhase::Ask;
        ui.tick(t += 100);
        CHECK_STR(ui.labels().b[static_cast<int>(Button::Back)].shrt, "Stop");
        ui.on_button(Button::Back, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.twin_iq_cancels, 1);
        CHECK_STR(ui.context().toast.view().data(), "Stopped. Link reset");
        for (int i = 0; i < 3; i++) ui.tick(t += 100);
        CHECK_EQ(int(g_stub.twins.size()), 0);
        CHECK_EQ(int(ui.menu()), int(Menu::Connection));        // Back stopped the run, it did not leave the page
    }
    {   // the arm lapses when the focus moves: one OK on Ask device must not reset the link
        Ui &ui = sink_actions_at_twin_save(true, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        ui.on_button(Button::Minus, ButtonEvent::Short, t += 100);
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.twin_iq_starts, 0);
    }
}

// The Stack slices (docs/ui/UI_SYSTEM.md 5.17): the live contract is always a row with the compat mark, pinned into the last item
// slot when the offers overflow ("+N more" under it), and a reading tick repaints only the "now" watts, not the slice.
// The Charger section: unfocused, its top offer alone; focused, it fills the screen with the live row kept in view and "+N more"
// for the rest; a new reading repaints the contract section alone; a detach leaves it grey with LAST.
static void test_overview_stack_pins_live_row_and_repaints_now_alone() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 11;
    const uint16_t fx[5][2] = {{5000, 3000}, {9000, 3000}, {12000, 2250}, {15000, 1800}, {20000, 1350}};
    for (int i = 0; i < 5; i++)
        g_stub.caps.pdos[i] = {pd::PdoType::Fixed, fx[i][0], fx[i][0], fx[i][1], 0, uint32_t(fx[i][0]) * fx[i][1] / 1000u};
    const uint16_t pp[6][2] = {{5900, 3000}, {11000, 6100}, {16000, 4100}, {21000, 3000}, {6000, 2000}, {9000, 1500}};
    for (int i = 0; i < 6; i++)
        g_stub.caps.pdos[5 + i] = {pd::PdoType::Pps, 3300, pp[i][0], pp[i][1], 0, uint32_t(pp[i][0]) * pp[i][1] / 1000u};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 5;   // the lowest-watt fixed offer
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 1350;
    uint32_t t = 51000;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    ui.open_place(bench::Place::Cable, t += 100);   // the Charger section unfocused
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    const int x0 = kOppRailThickness;
    auto live_bar = [&](int sec, int row) {
        return g_panel[(sec_y(sec) + kit::kSecHeadH + row * kit::kSecRowH + 7) * LCD_WIDTH + x0 + kit::kSecLiveX];
    };
    CHECK_EQ(sec_y(1) - sec_y(0), int(kit::section_h(1)));   // one row: the top offer, not the live one
    CHECK(stack_row_ink(0, 0) > 0);
    CHECK(live_bar(0, 0) != kInk);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    const int rows = (sec_rows_end(0) - sec_y(0) - kit::kSecHeadH) / kit::kSecRowH;
    CHECK_EQ(rows, 8);                       // the screen's worth: 7 offers and "+N more"
    int lives = 0, live_row = -1;
    for (int r = 0; r < rows; r++)
        if (live_bar(0, r) == kInk) { lives++; live_row = r; }
    CHECK_EQ(lives, 1);                      // 20V 1.35A kept in view
    CHECK(live_row >= 0 && live_row < rows - 1);
    CHECK(stack_row_ink(0, rows - 1) > 0);   // "+N more"
    CHECK_EQ(sec_y(4) + kit::pinned_h(1), int(kFooterY));   // the contract box ends at the panel's bottom
    CHECK(sec_y(4) - sec_y(3) < kit::kSecRowH);              // the list fills the screen above it
    // a new reading: the contract section alone
    g_stub.pm.vbus_mv = 20040; g_stub.pm.current_ma = 1500; g_stub.pm.power_mw = 30060;
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    const unsigned before = g_lcd_pixels;
    g_stub.pm.current_ma = 2500; g_stub.pm.power_mw = 50100;
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    const unsigned px = g_lcd_pixels - before;
    std::printf("contract reading tick: %u px\n", px);
    CHECK(px > 0);
    CHECK(px < 208u * 79u);                  // the contract section and the rail, not the page
    // unplugged with the contract held: LAST on the contract, a grey live bar
    g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    for (int i = 0; i < 80; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK(slice_ink(3).last > 0);
    CHECK_EQ(live_bar(0, live_row), kInk2);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.caps = {}; g_stub.contract = {};
}

// The contract row's worst case: the longest range with its current and an unrounded reading share one row, uncut, in every
// rotation ("3.3-21V 3.25A -> 20.04V 1.83A": the reading is shown to 10 mV / 10 mA).
static void test_contract_row_worst_case_fits() {
    Ui &ui = fresh_ui();
    make_inline(ui, 50000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Pps, 3300, 21000, 3250, 0, 68250};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 20040; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
    g_stub.pm.vbus_mv = 20043; g_stub.pm.current_ma = 1834; g_stub.pm.power_mw = 36759;
    uint32_t t = 51000;
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
    const int cr = sec_y(4) + kPinHead + kit::kSecHeadH, x0 = kOppRailThickness;
    CHECK(count_px(cr, cr + kit::kSecRowH, x0 + 150, x0 + 208, kAmp) > 0);   // the reading's amps at the row's end
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(r, t += 100);
        settle(ui, t);
        char nm[48];
        std::snprintf(nm, sizeof nm, "k2_link_contract_worst_rot%d", r);
        dump_panel(nm);
    }
    ui.set_rotation(0, t += 100);
    settle(ui, t);
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.caps = {}; g_stub.contract = {};
}

// The contract section shows the K2's own held contract (the K2 is the sink, nothing inline) and an inline device's request:
// the offer's badge and "Neg 15W" beside "Act", never "no PD" (QA 2026-12-15: a Baseus 140W with the K2 holding PDO 1 read
// "no PD -> 5V 0A").
static void test_contract_section_k2_sink_and_inline() {
    int head_none = 0;
    for (int scene = 0; scene < 3; scene++) {   // 0: no contract, 1: the K2's own 5V 3A, 2: an inline device's 9V 3A
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        if (scene == 2) make_inline(ui, t);
        g_stub.self_powered = scene != 2;
        g_stub.pm_online = true;
        g_stub.pd_seen_attach = true;
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.sink = {};
        g_stub.contract = {};
        if (scene == 1) {
            g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.auto_hold = true;
            g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ma = 3000;
        }
        if (scene == 2) {
            g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
            g_stub.contract.mv = 9000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
        }
        g_stub.pm.vbus_mv = scene == 2 ? 9000 : 5000;
        g_stub.pm.current_ma = scene == 2 ? 1500 : 0;
        g_stub.pm.power_mw = scene == 2 ? 13500 : 0;
        t += 1000;
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        ui.open_place(bench::Place::Charger, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        const int y = sec_y(4) + 2, x0 = kOppRailThickness;   // the contract box's heading, under its outline and pad
        const int badge = count_px(y + kit::kSecHeadH, y + kit::kSecHeadH + kit::kSecRowH, x0 + 8, x0 + 8 + kit::kBadgeW,
                                   kit::kKindFill[1]);
        int head = 0;   // ink in the heading's chip lane: the Neg and Act chips
        for (int yy = y; yy < y + kit::kSecHeadH; yy++)
            for (int x = x0 + 60; x < x0 + 208; x++) head += g_panel[yy * LCD_WIDTH + x] != kBg;
        char nm[48];
        std::snprintf(nm, sizeof nm, "k2_link_contract_scene%d", scene);
        dump_panel(nm);
        if (scene == 0) {
            CHECK_EQ(badge, 0);   // "no PD -> 5.00V 0.00A"
            head_none = head;
        } else {
            CHECK(badge > kit::kBadgeW * kit::kBadgeH / 2);   // the PD badge of the contract's offer
            CHECK(head > head_none + 50);                     // "Neg 15W" / "Neg 27W" beside "Act"
        }
    }
    g_stub.sink = {}; g_stub.contract = {}; g_stub.caps = {}; g_stub.self_powered = false;
}

// A running re-read (Reset & re-read, a woken attach) presents its own Rd on a dark port: no wake over it (it would cycle CC and
// spend the reset's auto read, HW 2026-12-15). A port still dark after the re-read ended is woken as before.
static void test_auto_wake_waits_for_the_drivers_reread() {
    Ui &ui = fresh_ui();
    asleep_port(ui);
    g_stub.reread_st.state = pd::RereadState::Running;
    uint32_t t = open_overview(ui, 20000);
    t = run_ticks(ui, t, 30);
    CHECK_EQ(wake_asks(), 0);
    CHECK_EQ(ui.wake_source(), false);   // the Ui's wake refuses too
    CHECK_EQ(wake_asks(), 0);
    g_stub.reread_st.state = pd::RereadState::Idle;
    t = run_ticks(ui, t, 5);
    CHECK_EQ(wake_asks(), 1);
}

// The K2 as the sink answers the caps itself (its own Request and contract): the PD verdict is Present, not "none-offered",
// whatever the far-sink facts say (HW 2026-12-15: a reset re-read with 3 caps read none-offered beside 6 listed offers).
static void test_pd_verdict_counts_the_k2s_own_sink() {
    for (int own = 0; own < 2; own++) {
        Ui &ui = fresh_ui();
        g_stub.cc = 1;
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 5000;
        g_stub.pd_seen_attach = true;
        g_stub.ol_facts = {};
        g_stub.sink = {};
        if (own) { g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ma = 3000; }
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        uint32_t t = 30000;
        ui.tick(t);
        g_stub.caps.rx_count += 3;   // three Source_Capabilities this attach
        for (int i = 0; i < 30; i++) ui.tick(t += 100);
        CHECK_EQ(int(ui.link().pd_verdict()), int(own ? pd::PdVerdict::Present : pd::PdVerdict::None));
        g_stub.sink = {}; g_stub.caps = {};
    }
}

// The contract is a pinned info box at the bottom of the Overview (kit::Section::pin): never in the list above, never focused, the
// list scrolls in the height that is left. K2_DUMP writes the renders (runs/link-contract-pin).
static void pin_scene(Ui &ui, int scene, uint32_t &t) {
    // 0: nothing on the port, 1: a charger and a reading, no contract ("no PD"), 2: the worst-case PPS contract, 3: 2, then unplugged (LAST)
    if (scene == 0) {
        for (int i = 0; i < 12; i++) ui.tick(t += 100);
        return;
    }
    make_inline(ui, t);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 11;
    const uint16_t fx[5][2] = {{5000, 3000}, {9000, 3000}, {12000, 2250}, {15000, 1800}, {20000, 1350}};
    for (int i = 0; i < 5; i++)
        g_stub.caps.pdos[i] = {pd::PdoType::Fixed, fx[i][0], fx[i][0], fx[i][1], 0, uint32_t(fx[i][0]) * fx[i][1] / 1000u};
    const uint16_t pp[6][2] = {{5900, 3000}, {11000, 6100}, {16000, 4100}, {21000, 3250}, {6000, 2000}, {9000, 1500}};
    for (int i = 0; i < 6; i++)
        g_stub.caps.pdos[5 + i] = {pd::PdoType::Pps, 3300, pp[i][0], pp[i][1], 0, uint32_t(pp[i][0]) * pp[i][1] / 1000u};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract = {};
    if (scene == 1) {
        g_stub.pm.vbus_mv = 5020; g_stub.pm.current_ma = 1200; g_stub.pm.power_mw = 6024;
    } else {
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 9;   // PPS 3.3-21V 3.25A
        g_stub.contract.mv = 20040; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
        g_stub.pm.vbus_mv = 20043; g_stub.pm.current_ma = 1834; g_stub.pm.power_mw = 36759;
    }
    for (int i = 0; i < 12; i++) ui.tick(t += 100);
}

static void pin_detach(Ui &ui, uint32_t &t) {   // the page is open: the held contract goes grey with a LAST pill
    g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    for (int i = 0; i < 80; i++) ui.tick(t += 100);
    settle(ui, t);
}

static void pin_view(Ui &ui, int view, uint32_t &t) {   // 0: the ring (no focus), 1: Charger, 2: Cable, 3: Sink focused
    if (view == 0) {
        ui.open_place(bench::Place::Meter, t += 100);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 20);
        t = ring_to(ui, ring::Pos::Link, t, 20);
        CHECK_EQ(ui.ring_view(), true);
    } else {
        ui.open_place(view == 1 ? bench::Place::Charger : view == 2 ? bench::Place::Cable : bench::Place::Device, t += 100);
    }
    settle(ui, t);
    CHECK_EQ(cp(ui).overview_mode(), true);
}

static void test_link_contract_is_pinned_to_the_bottom() {
    for (int scene = 0; scene < 4; scene++)
        for (int view = 0; view < 4; view++)
            for (int rot = 0; rot < rotations(); rot++) {
                Ui &ui = fresh_ui();
                uint32_t t = 50000;
                pin_scene(ui, scene, t);
                ui.set_rotation(uint8_t(rot), t += 100);
                pin_view(ui, view, t);
                if (scene == 3) pin_detach(ui, t);
                const int bottom = (rot == 0 ? kFooterY - 1 : 0) * LCD_WIDTH + kOppRailThickness + 40;
                CHECK_EQ(sec_y(4) + kit::pinned_h(1), int(kFooterY));   // the box ends at the panel's bottom in every scene and view
                CHECK_EQ(sec_y(4), int(kFooterY - 34));
                if (rot == 0) CHECK_EQ(int(g_panel[bottom]), int(kInk3));   // its bottom outline is on the last pixel row
                if (rot == 0) CHECK_EQ(int(g_panel[sec_y(4) * LCD_WIDTH + kOppRailThickness + 40]), int(kInk3));   // and its top outline
                if (rot == 0) CHECK_EQ(int(g_panel[(sec_y(4) + 10) * LCD_WIDTH + kOppRailThickness + 2]), int(kInk3));   // and its left side
                if (rot == 0) {   // the contract is read from the box: the icon, then the row's text
                    const int y = sec_y(4) + 2, x0 = kOppRailThickness;
                    CHECK(count_px(y, y + kit::kSecHeadH, x0 + kit::kSecBadgeX, x0 + kit::kSecBadgeX + kIconSize, kInk2) +
                          count_px(y, y + kit::kSecHeadH, x0 + kit::kSecBadgeX, x0 + kit::kSecBadgeX + kIconSize, kInk3) > 8);
                    CHECK(count_px(y + kit::kSecHeadH, y + kit::kSecHeadH + kit::kSecRowH, x0 + kit::kSecBadgeX, x0 + 202, kBg) !=
                          kit::kSecRowH * (202 - kit::kSecBadgeX));   // the row has text ("none" at least)
                }
                if (scene == 3) {   // the LAST pill in the box's heading, in panel rows: the landscape map squeezes 240 into 208
                    const auto row = [rot](int y) { return rot & 1 ? kOppRailThickness + y * 208 / 240 : y; };
                    CHECK(count_px(row(sec_y(4) + 2), row(sec_y(4) + 2 + kit::kSecHeadH), 0, LCD_WIDTH, kStale) > 0);
                }
                char nm[64];
                std::snprintf(nm, sizeof nm, "k2_link_pin_s%d_v%d_rot%d", scene, view, rot);
                dump_panel(nm);
#ifdef K2_TRUNC_LOG
                CHECK_EQ(k2::trunc::failures(), 0);
#endif
            }
    g_stub.caps = {}; g_stub.contract = {};
}

// +/- walk Charger, Cable, Sink and stop there: the contract box is no stop, and a focus move writes no pixel inside it. A reading
// tick repaints the box.
static void test_link_pinned_contract_is_never_focused() {
    Ui &ui = fresh_ui();
    uint32_t t = 50000;
    pin_scene(ui, 2, t);
    ui.open_place(bench::Place::Charger, t += 100);
    settle(ui, t);
    const int y0 = sec_y(4), y1 = y0 + kit::pinned_h(1);
    auto box = [&] {   // the content columns only: the rails change with every move
        std::vector<uint16_t> v;
        for (int y = y0; y < y1; y++)
            v.insert(v.end(), g_panel + y * LCD_WIDTH + kOppRailThickness, g_panel + y * LCD_WIDTH + kOppRailThickness + 208);
        return v;
    };
    const std::vector<uint16_t> base = box();
    static constexpr Button kWalk[] = {Button::Plus, Button::Plus, Button::Plus, Button::Plus, Button::Minus, Button::Minus,
                                       Button::Minus, Button::Minus};
    for (Button b : kWalk) {
        ui.on_button(b, ButtonEvent::Short, t += 100);
        settle(ui, t);
        CHECK(int(cp(ui).tab()) >= int(conn::Tab::Source) && int(cp(ui).tab()) <= int(conn::Tab::Sink));
        CHECK(box() == base);                          // the focus moved above; the box wrote nothing
        CHECK_EQ(sec_y(4) + kit::pinned_h(1), int(kFooterY));
    }
    g_stub.pm.current_ma = 2500; g_stub.pm.power_mw = 50100;   // a new reading changes the box and only the box
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    settle(ui, t);
    CHECK(box() != base);
    g_stub.caps = {}; g_stub.contract = {};
}

// set_op's toast tone by message text, every toned message and a few plain ones (a table in the page).
using SetOp = void (ConnectionPage::*)(const char *, uint32_t, uint32_t);
SetOp grab_set_op();
template <SetOp M> struct GrabSetOp { friend SetOp grab_set_op() { return M; } };
template struct GrabSetOp<&ConnectionPage::set_op>;
using ViewMember = ConnectionPage::View ConnectionPage::*;
ViewMember grab_view();
template <ViewMember M> struct GrabView { friend ViewMember grab_view() { return M; } };
template struct GrabView<&ConnectionPage::view_>;

static void test_op_message_tones() {
    struct Want { const char *text; k2::FooterTone tone; };
    using T = k2::FooterTone;
    const Want want[] = {
        {"Cable saved", T::Ok}, {"Cable updated", T::Ok}, {"Device read", T::Ok}, {"Rescanned (rebooted)", T::Ok},
        {"Flash error", T::Error}, {"Library full", T::Error}, {"Storage full", T::Error},
        {"Storage full. Not updated", T::Error}, {"Failed to read", T::Error},
        {"Power K2 via USB port", T::Caution}, {"OK again resets the link", T::Caution},
        {"Reboot refused. Read again", T::Caution}, {"Replug charger to read", T::Caution},
        {"Cancelled", T::Info}, {"Already saved", T::Info}, {"Cable save", T::Info}, {"Busy, retry", T::Info}, {"", T::Info},
    };
    Ui &ui = fresh_ui();
    const uint32_t t = open_and_settle(ui, kConnTabAlias, 20000);
    ConnectionPage &page = const_cast<ConnectionPage &>(cp(ui));
    // "Device read" only toasts on the Sink page.
    ui.context().toast.show(T::Error, "-", t, 0);
    page.*grab_view() = ConnectionPage::View::Overview;
    (page.*grab_set_op())("Device read", t, 500);
    CHECK_STR(ui.context().toast.view().data(), "-");
    page.*grab_view() = ConnectionPage::View::Place;
    for (const Want &w : want) {
        ui.context().toast.show(T::Error, "-", t, 0);
        (page.*grab_set_op())(w.text, t, 500);
        CHECK_STR(ui.context().toast.view().data(), w.text);
        CHECK_EQ(int(ui.context().toast.tone), int(w.tone));
    }
}

// ---- the charger's answers: the header, the Limit row, the answers, how the questions ended, and the pop-up of a power cut ----
static void answers_charger(unsigned w) {   // 5 V 3 A, 9 V 3 A, one 20 V level, PPS
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 4;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 20000, 20000, uint16_t(w * 50), 0, w * 1000};
    g_stub.caps.pdos[3] = {pd::PdoType::Pps, 5000, 11000, 3000, 0, 33000};
    for (unsigned i = 0; i < 4; i++) g_stub.caps.pdos[i].raw = w * 16 + i + 1;
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
}
static void answers_info(unsigned now, unsigned max, bool dps) {
    const uint8_t d[8] = {uint8_t(now), uint8_t(now), uint8_t(max), 0, 15, 0, 0, uint8_t(dps ? 0x40 : 0)};
    g_stub.asked.keep(pd::make_header(pd::kDataSourceInfo, 2, 2) | 0x100, d);
}
static void answers_ufcs() {
    ufcs::Answers &q = g_stub.fc_caps.msgs;
    static constexpr uint8_t src[8] = {0, 0, 75, 75, 5150 / 10 >> 8, 5150 / 10 & 0xFF, 0, 0}, dev[8] = {0, 0, 0, 0, 0, 1, 0, 0}, err[4] = {};
    std::copy_n(src, 8, q.raw.begin()); std::copy_n(dev, 8, q.raw.begin() + 8); std::copy_n(err, 4, q.raw.begin() + 26);
    q.len = {8, 8, 0, 4, 0, 0};
    q.state = {ufcs::Answer::Answered, ufcs::Answer::Answered, ufcs::Answer::Refused, ufcs::Answer::Answered, ufcs::Answer::Silent, ufcs::Answer::NotAsked};
    q.reason[2] = ufcs::kRefuseUnsupported;
}
static void answers_status(unsigned power, unsigned temp_c = 0, unsigned temp = 0) {
    const uint8_t d[9] = {7, 0x80, uint8_t(temp_c), 2, 0, 0, uint8_t(temp << 1), uint8_t(power), 0};
    g_stub.asked.keep(uint16_t(pd::make_header(pd::kExtStatus, 3, 2, true) | 0x100), d);
    g_stub.status_rx++;
}
static std::string g_drawn;
static bool drawn(const char *s) { return g_drawn.find(s) != std::string::npos; }

static void test_the_chargers_answers() {
    enum { Plain, Full, Hot, Bare, Cable, Details, Log, Shared, Rows };
    static constexpr const char *kName[] = {"plain", "dps_full", "cut_hot", "cut_no_reason", "cable", "details", "log", "cut_shared"};
    for (int st = Plain; st < Rows; st++) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        attach_charger(ui, t);
        answers_charger(65);
        set_id(g_stub.vdm, 0x291A, 0x0001, "ANKER");
        if (st == Full || st == Hot || st == Details) answers_info(65, 65, true);
        if (st == Cable) { answers_charger(60); answers_status(0x02); }
        ui.goto_page(kConnTabAlias, t += 100);
        for (int i = 0; i < 60; i++) ui.tick(t += 100);
        CHECK_EQ(ui.power_cut().watts(), 0u);
        CHECK_EQ(g_stub.log_text.find("charger power") == std::string::npos, true);
        if (st == Hot || st == Bare || st == Shared) {
            if (st != Bare) answers_status(st == Hot ? 0x20 : 0x04);
            answers_charger(45);
        }
        if (st == Details) {
            answers_info(45, 65, true);
            answers_status(0x20, 71, 2);
            g_stub.ext.status.valid = true; g_stub.ext.status.internal_temp_c = 33;   // the device's: not the charger's row
            static constexpr uint8_t cap[] = {9, 0x80, 0, 0, 0, 0, 740 & 0xFF, 740 >> 8, 740 & 0xFF, 740 >> 8, 0};
            static constexpr uint8_t bat[] = {0, 0x06, 533 & 0xFF, 533 >> 8};   // present, discharging
            g_stub.asked.keep(uint16_t(pd::make_header(pd::kExtBatteryCaps, 3, 2, true) | 0x100), cap);
            g_stub.asked.keep(uint16_t(pd::make_header(pd::kDataBatteryStatus, 1, 2) | 0x100), bat);
            static constexpr uint8_t cc[] = {16, 0x80, 7, 0, 'U', 'S', 'C', 'N', 'J', 'P', 'K', 'R', 'E', 'U', 'T', 'W', 'G', 'B'};
            g_stub.asked.keep(uint16_t(pd::make_header(pd::kExtCountryCodes, 5, 2, true) | 0x100), cc);
        }
        if (st == Details || st == Log) answers_ufcs();
        if (st == Log) g_stub.fc_caps.msgs.state[ufcs::kAskVerify] = ufcs::Answer::Cut;
        if (st == Log) {
            answers_info(65, 65, false);
            g_stub.asked.ask = {pd::Asked::NoAnswer, pd::Asked::NoAnswer, pd::Asked::No, pd::Asked::No, pd::Asked::NotSupported, pd::Asked::No};
        }
        trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
        const auto dump = [&](int r, const char *more = "") {
            char n[64];
            std::snprintf(n, sizeof n, "k2_answers_%s%s_rot%d", kName[st], more, r);
            dump_panel(n);
        };
        for (int r = 0; r < rotations(); r++) {
            ui.set_rotation(r, t += 100);
            g_drawn.clear();
            ui.goto_page(kConnTabAlias, t += 100);
            const_cast<ConnectionPage &>(cp(ui)).invalidate();
            settle(ui, t);
            if (r == 0 && ui.power_cut().cut()) dump(r, "_toast");
            for (int i = 0; i < 40; i++) ui.tick(t += 100);   // the pop-up is over
            settle(ui, t);
            dump(r);
            for (int p = 1; p < 7 && (st == Details || st == Log); p++) {   // the longer lists: the windows below
                for (int i = 0; i < 6; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 50); ui.tick(t += 50); }
                settle(ui, t);
                char more[8];
                std::snprintf(more, sizeof more, "_p%d", p);
                dump(r, more);
            }
            if (r == 0) {
                CHECK_EQ(drawn("DPS"), st == Full || st == Hot || st == Details);
                CHECK_EQ(drawn(", up to \n65W"), st == Hot || st == Bare || st == Details || st == Shared);
                CHECK_EQ(drawn("Limit"), st == Hot || st == Cable || st == Details || st == Shared);
                CHECK_EQ(drawn("45W, hot"), st == Hot || st == Details);
                CHECK_EQ(drawn("cable 3A"), st == Cable);
                CHECK_EQ(drawn("Charger cut to 45W: hot"), st == Hot || st == Details);
                CHECK_EQ(drawn("Charger cut to 45W: shared"), st == Shared);
                CHECK_EQ(drawn("Charger cut to 45W"), st == Hot || st == Bare || st == Details || st == Shared);
            }
            if (r == 0 && st == Details)
                for (const char *s : {"45W of 65W", "7.5W guaranteed", "71C warning", "72% discharging", "US CN JP KR EU TW", "5.15V 0A", "25C, port 25C", "hw 0001"}) {
                    if (!drawn(s)) std::printf("details: no \"%s\"\n", s);
                    CHECK(drawn(s));
                }
            if (r == 0 && st == Log) { CHECK(!drawn("answered"));   // an answer shows its value
                CHECK(drawn("not supported")); CHECK(drawn("no answer")); CHECK(drawn("UF wdog")); CHECK(drawn("UF auth")); CHECK(drawn("cut")); CHECK(!drawn("asking...")); }
        }
        ui.set_rotation(0, t += 100);
        if (st == Hot) {   // the power is back: the row and the header go, no second pop-up
            CHECK(g_stub.log_text.find("charger power cut: now 45W (0 = not told) of 65W, reason 1") != std::string::npos);
            answers_info(65, 65, true);
            answers_charger(65);
            g_drawn.clear();
            for (int i = 0; i < 20; i++) ui.tick(t += 100);
            g_drawn.clear();
            const_cast<ConnectionPage &>(cp(ui)).invalidate();
            settle(ui, t);
            CHECK(!drawn("Limit") && !drawn("up to") && !drawn("Charger cut"));
            CHECK(g_stub.log_text.find("charger power back") != std::string::npos);
        }
        trunc::set_text_hook(nullptr);
        // Another charger: the UFCS answers were not its own.
        if (st == Details) {
            CHECK(ui.ufcs_answers() != nullptr);
            g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.caps = {}; g_stub.pd_seen_attach = false;
            for (int i = 0; i < 40; i++) ui.tick(t += 100);
            g_stub.fc_caps.msgs.state = {ufcs::Answer::Cut};   // a session that ended on its first question
            attach_charger(ui, t);
            for (int i = 0; i < 5; i++) ui.tick(t += 100);
            CHECK(ui.ufcs_answers() == nullptr);
            g_stub.fc_caps.msgs = {};
            ui.tick(t += 100);
            CHECK(ui.ufcs_answers() != nullptr);
        }
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
    g_stub.ext = {}; g_stub.asked = {}; g_stub.fc_caps = {}; g_stub.vdm = {}; g_stub.caps = {}; g_stub.pd_seen_attach = false;
}

static void offer_words(std::initializer_list<uint32_t> raws) {
    const uint32_t rx = g_stub.caps.rx_count;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.raw_header = 0x6181; g_stub.caps.rx_count = rx + 1;
    for (uint32_t w : raws) g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
}

// A charger that lowers its offers under a laptop (UGREEN 65W, 2026-12-30, raw words of the real cut; the EPR one is made up from
// the Baseus 140W): the rows, the header and the match follow the list offered now after its settle time, and come back with it.
static void test_a_power_cut_moves_the_offers() {
    for (const bool epr : {false, true}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        g_stub.epr_info_caps = {};
        g_stub.survey = {};
        make_inline(ui, t);
        t += 300;
        g_stub.pm_online = true; g_stub.pd_seen_attach = true;
        set_id(g_stub.vdm, 0x291A, 0x0001, "ANKER");
        const auto offer = [&](bool cut) {
            if (epr) offer_words({0x0A81912C, 0x0002D12C, 0x0004B12C, cut ? 0x0006412Cu : 0x000641F4u, 0xC8DC3264, cut ? 0xC9A4323Cu : 0xC9A43264u});
            else offer_words({0x0801912C, 0x0002D12C, 0x0004B12C, cut ? 0x001640FAu : 0x00164145u, 0xC8DC325A, cut ? 0xC9A4322Fu : 0xC9A4323Cu});
            const uint16_t ma = g_stub.caps.pdos[3].max_ma;
            g_stub.contract = {};
            g_stub.contract.valid = g_stub.contract.ready = true; g_stub.contract.pos = 4; g_stub.contract.requests = 1;
            g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = ma;
        };
        offer(false);
        if (epr) {   // read beside the full list; the driver keeps it for the whole attach
            g_stub.epr_info_caps = g_stub.caps;
            g_stub.epr_info_caps.epr = true; g_stub.epr_info_caps.num_pdos = 9; g_stub.epr_info_caps.rx_count = 1;
            g_stub.epr_info_caps.pdos[7] = pd::decode_pdo(0x0008C1F4);
            g_stub.epr_info_caps.pdos[8] = pd::decode_pdo(0xD230968C);
            pd::SvCtx c;
            c.contract = c.epr_capable = true;
            g_stub.survey.start(c, t);
            g_stub.survey.set(pd::SvField::EprList, pd::SvOutcome::Answered);
            g_stub.survey.abandon();
        }
        ui.goto_page(kConnTabAlias, t += 100);
        for (int i = 0; i < 60; i++) ui.tick(t += 100);
        const auto look = [&](const char *name) {
            trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
            for (int page = 0; page < 2; page++)
                for (int r = 0; r < rotations(); r++) {
                    ui.set_rotation(r, t += 100);
                    if (page) ui.goto_page(kConnTabAlias, t += 100);
                    else ui.open_place(bench::Place::Charger, t += 100);
                    settle(ui, t);
                    for (int i = 0; i < 40; i++) ui.tick(t += 100);   // the pop-up is over
                    g_drawn.clear();
                    const_cast<ConnectionPage &>(cp(ui)).invalidate();
                    settle(ui, t);
                    char n[64];
                    std::snprintf(n, sizeof n, "k2_offers%s_%s_%s_rot%d", epr ? "_epr" : "", page ? "page" : "link", name, r);
                    dump_panel(n);
                    if (std::getenv("K2_SHOW") && !r) std::printf("--- %s\n%s", n, g_drawn.c_str());
                }
            ui.set_rotation(0, t += 100);
            settle(ui, t);
            trunc::set_text_hook(nullptr);
        };
        std::array<uint32_t, pd::kMaxPdos> words{};
        for (const char *name : {"before", "during", "after"}) {
            const bool cut = name[0] == 'd';
            if (name[0] != 'b') {
                offer(cut);
                for (int i = 0; i < 7; i++) ui.tick(t += 100);
                CHECK_EQ(held::shown_caps().pdos[3].max_ma, cut ? (epr ? 5000 : 3250) : epr ? 3000 : 2500);   // not settled yet
            }
            look(name);
            const uint16_t ma = epr ? (cut ? 3000 : 5000) : cut ? 2500 : 3250;
            CHECK_EQ(held::shown_caps().pdos[3].max_ma, ma);
            const MatchResult m = match_live(ui.link());
            CHECK_EQ(m.have_ma, ma);
            CHECK_EQ(m.src_max_mw, epr ? (cut ? 63000u : 105000u) : cut ? 50000u : 65000u);
            CHECK_EQ(m.gone, 0);
            CHECK_EQ(held::held_epr(words), epr && !cut ? 9u : 0u);
            CHECK_EQ(drawn("28V"), epr && !cut);
            CHECK_EQ(drawn("not asked"), epr && cut);   // the EPR list was read beside other offers
            CHECK_EQ(drawn(", up to \n"), cut);
            CHECK_EQ(drawn("PEAK"), false);
        }
        g_stub.epr_info_caps = {}; g_stub.survey = {}; g_stub.vdm = {}; g_stub.caps = {}; g_stub.contract = {}; g_stub.pd_seen_attach = false;
        held::reset();
    }
#ifdef K2_TRUNC_LOG
    CHECK_EQ(k2::trunc::failures(), 0);
#endif
}

// A charger test on the Baseus 140W (raw words of its 5 A, 3 A and EPR lists): the EPR list is read under the K2's 5 A identity, then the
// run's last attach, behind a legacy unit, goes without it and lists 3 A. The charger cut nothing: Link keeps the EPR row after the run.
// The same lower list under the same identity is a power cut.
static void test_the_epr_row_outlives_a_run() {
    for (const bool plain : {true, false}) {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        g_stub.survey = {};
        g_stub.ra_on = true;
        attach_charger(ui, t);
        const auto offer = [](bool five) {
            offer_words({0x0A81912C, 0x0002D12C, 0x0004B12C, five ? 0x000641F4u : 0x0006412Cu, five ? 0xC8DC3264u : 0xC8DC323Cu,
                         five ? 0xC9A43264u : 0xC9A4323Cu});
        };
        const auto wait = [&] { for (int i = 0; i < 15; i++) held::poll(t += 100, false); };
        offer(true);
        g_stub.epr_info_caps = g_stub.caps;
        g_stub.epr_info_caps.epr = true; g_stub.epr_info_caps.num_pdos = 9; g_stub.epr_info_caps.rx_count = 1;
        g_stub.epr_info_caps.pdos[7] = pd::decode_pdo(0x0008C1F4);
        g_stub.epr_info_caps.pdos[8] = pd::decode_pdo(0xD230968C);
        wait();
        g_stub.caps = {}; g_stub.epr_info_caps = {};   // the unit's Rd-off, then the attach of the legacy unit
        g_stub.session++;
        g_stub.ra_on = !plain;
        held::attach_edge(false, true, true);
        offer(false);
        wait();
        g_stub.caps = {}; g_stub.ra_on = false;        // the run is over: Rd off, no attach follows
        g_stub.pm.vbus_mv = 0;
        ui.goto_page(kConnTabAlias, t += 100);
        settle(ui, t);
        g_drawn.clear();
        trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
        const_cast<ConnectionPage &>(cp(ui)).invalidate();
        settle(ui, t);
        trunc::set_text_hook(nullptr);
        dump_panel(plain ? "k2_epr_after_run" : "k2_epr_after_run_cut");
        if (std::getenv("K2_SHOW")) std::printf("--- after a run, %s\n%s", plain ? "plain attach" : "cut", g_drawn.c_str());
        CHECK_EQ(held::shown_caps().pdos[3].max_ma, 3000);
        CHECK_EQ(drawn("28V"), plain);
        CHECK_EQ(drawn("not asked\nEPR"), !plain);
        g_stub.session = 0; g_stub.pd_seen_attach = false;
        held::reset();
    }
}

// Fewer offers than before are fewer rows: the match keeps the missing ones as gone, the page does not list them.
static void test_a_shorter_list_drops_its_rows() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    offer_words({0x0801912C, 0x0002D12C, 0x0004B12C, 0x00164145});
    ui.goto_page(kConnTabAlias, t += 100);
    settle(ui, t);
    offer_words({0x0801912C, 0x0002D12C});
    settle(ui, t);
    g_drawn.clear();
    trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
    const_cast<ConnectionPage &>(cp(ui)).invalidate();
    settle(ui, t);
    trunc::set_text_hook(nullptr);
    CHECK(drawn("5/9V"));
    CHECK(drawn("2 offers"));
    CHECK(!drawn("20V"));
    const MatchResult m = match_live(ui.link());
    CHECK_EQ(m.gone, 2);
    CHECK_EQ(m.src_max_mw, 27000u);
    g_stub.caps = {}; g_stub.pd_seen_attach = false;
    held::reset();
}

// A list with 3 A at most says the cable may hold it, on the K2's own contract (CABLE 3A) as inline (3A?). Not when the same charger
// offered more on this attach: that is its power cut.
static void test_a_power_cut_is_not_the_cable() {
    for (const bool in_use : {false, true})
        for (const bool cut : {false, true}) {
            Ui &ui = fresh_ui();
            uint32_t t = 20000;
            if (in_use) { make_inline(ui, t); t += 300; g_stub.pm_online = true; g_stub.pd_seen_attach = true; }
            else attach_charger(ui, t);
            offer_words({0x0A81912C, 0x0002D12C, cut ? 0x000641F4u : 0x0006412Cu});
            for (int i = 0; i < 60; i++) ui.tick(t += 100);
            offer_words({0x0A81912C, 0x0002D12C, 0x0006412C});
            ui.open_place(bench::Place::Charger, t += 100);
            for (int i = 0; i < 40; i++) ui.tick(t += 100);
            CHECK_EQ(ui.power_cut().watts(), cut ? 60u : 0u);
            g_drawn.clear();
            trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
            const_cast<ConnectionPage &>(cp(ui)).invalidate();
            settle(ui, t);
            trunc::set_text_hook(nullptr);
            CHECK(drawn("60W"));
            CHECK_EQ(drawn(in_use ? "3A?" : "CABLE 3A"), !cut);
            g_stub.caps = {}; g_stub.pd_seen_attach = false;
            held::reset();
        }
}

// DPS costs no other chip its place: the header with a contract, PPS or AVS, and with EPR.
static void test_dps_beside_the_contract() {
    enum { Pps, Avs, Epr, Kinds };
    for (int kind = Pps; kind < Kinds; kind++) {
        std::string with[2];
        for (int dps = 0; dps < 2; dps++) {
            Ui &ui = fresh_ui();
            uint32_t t = 20000;
            attach_charger(ui, t);
            answers_charger(65);
            if (kind == Avs) g_stub.caps.pdos[3] = pd::decode_pdo(0xE4145145);
            if (kind == Epr) { g_stub.caps.pdos[0].raw |= 1u << 23; g_stub.caps.pdos[4] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000}; g_stub.caps.num_pdos = 5; g_stub.caps.epr = true; }
            answers_info(65, 65, dps != 0);
            g_stub.contract = {};
            g_stub.contract.valid = g_stub.contract.ready = true; g_stub.contract.pos = 3; g_stub.contract.requests = 1;
            g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
            for (int r = 0; r < rotations(); r++) {
                ui.set_rotation(r, t += 100);
                ui.goto_page(kConnTabAlias, t += 100);
                for (int i = 0; i < 40; i++) ui.tick(t += 100);
                g_drawn.clear();
                trunc::set_text_hook([](const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_drawn += s; g_drawn += '\n'; });
                const_cast<ConnectionPage &>(cp(ui)).invalidate();
                settle(ui, t);
                trunc::set_text_hook(nullptr);
                CHECK_EQ(drawn("DPS"), dps != 0);
                CHECK_EQ(drawn("\n20V 3.25A\n"), kind != Epr);
                char n[64];
                std::snprintf(n, sizeof n, "k2_answers_dps%d_%s_rot%d", dps, kind == Pps ? "pps" : kind == Avs ? "avs" : "epr", r);
                dump_panel(n);
            }
        }
    }
    g_stub.asked = {}; g_stub.caps = {}; g_stub.contract = {}; g_stub.pd_seen_attach = false;
}

// Link > Charger marks the offer in use (a bar beside its row, a line under its level in a shared row) and Link > Sink sets what
// the sink asks against that offer (user 2026-12-31). A Request with no offer to it keeps the charger's best.
static void test_the_offer_in_use_on_the_charger_and_sink_pages() {
    using pd::PdoType;
    struct Case { uint8_t pos; uint16_t mv, ma; int row, at, n; const char *line; bool own; };
    const Case cases[] = {
        {5, 9900, 5000, 3, 0, 0, "Asks 50W of 55W", false},
        {2, 9000, 3000, 0, 2, 1, "Asks 27W", false},                    // a fixed level asked whole
        {2, 9000, 2000, 0, 2, 1, "Asks 18W of 27W", false},
        {4, 20000, 5000, 1, 0, 0, "Asks 100W", false},
        {8, 28000, 5000, 2, 0, 0, "Asks 140W", false},                  // EPR fixed
        {9, 28000, 5000, 4, 0, 0, "Asks 140W of 140W", false},          // EPR AVS: a range keeps both numbers
        {10, 9000, 3000, -1, 0, 0, "Asks 27W of 140W offered", false},  // a Request with no such offer
        {5, 9900, 5000, 3, 0, 0, nullptr, true}};                       // the K2's own contract
    static std::string drawn;
    for (const Case &c : cases) {
        Ui &ui = blank_ui();
        uint32_t t = 20000;
        if (c.own) attach_charger(ui, t); else make_inline(ui, t);
        g_stub.pm_online = true;
        pd::SourceCaps &s = g_stub.caps;
        s.valid = true; s.epr = true; s.spec_rev = 2; s.active_cc = 1; s.num_pdos = 9; s.raw_header = 0x1181; s.rx_count++;
        s.pdos[0] = {PdoType::Fixed, 5000, 5000, 3000, 1, 15000};
        s.pdos[1] = {PdoType::Fixed, 9000, 9000, 3000, 1, 27000};
        s.pdos[2] = {PdoType::Fixed, 15000, 15000, 3000, 1, 45000};
        s.pdos[3] = {PdoType::Fixed, 20000, 20000, 5000, 1, 100000};
        s.pdos[4] = {PdoType::Pps, 5000, 11000, 5000, 1, 0};
        s.pdos[7] = {PdoType::Fixed, 28000, 28000, 5000, 1, 140000};
        s.pdos[8] = {PdoType::Avs, 15000, 28000, 5000, 1, 140000};
        g_stub.pd_seen_attach = true;
        g_stub.contract = {};
        g_stub.sink = {};
        if (c.own) {
            g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = c.pos; g_stub.sink.mv = c.mv; g_stub.sink.ma = c.ma;
        } else {
            g_stub.contract.valid = g_stub.contract.ready = true; g_stub.contract.pos = c.pos; g_stub.contract.mv = c.mv;
            g_stub.contract.op_ma = g_stub.contract.max_ma = c.ma;
        }
        t = 40000;
        settle(ui, t);
        show(ui, 0, t);
        settle(ui, t);
        int bars = 0;
        for (int i = 0; i < 9; i++) {
            const int y = cp(ui).facts_y() + i * 21;
            const bool bar = g_panel[(y + 10) * LCD_WIDTH + kOppRailThickness + 1] == kInk;
            bars += bar;
            CHECK_EQ(int(bar), int(i == c.row));
            // the line under the level: as wide as its digits
            CHECK_EQ(count_px(y + 19, y + 21, kOppRailThickness + 52, kOppRailThickness + 200, kInk), i == c.row ? c.n * kSmall.adv * 2 : 0);
            if (c.n && i == c.row) CHECK_EQ(g_panel[(y + 19) * LCD_WIDTH + kOppRailThickness + 52 + c.at * kSmall.adv], kInk);
        }
        CHECK_EQ(bars, c.row >= 0 ? 1 : 0);
        if (!c.line) continue;
        drawn.clear();
        trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
            drawn += text;
            drawn += '\n';
        });
        show(ui, 2, t);
        settle(ui, t);
        trunc::set_text_hook(nullptr);
        if (drawn.find(std::string(c.line) + "\n") == std::string::npos) std::printf("pos %d: no \"%s\" in\n%s", c.pos, c.line, drawn.c_str());
        CHECK(drawn.find(std::string(c.line) + "\n") != std::string::npos);
    }
    g_stub.contract = {}; g_stub.caps = {}; g_stub.sink = {};
}

// The pixels of the in-use marks (bar and level line, live or dim) beside the facts of the Charger page.
static int use_marks(Ui &ui) {
    int n = 0;
    for (int i = 0; i < cp(ui).fact_slots(); i++) {
        const int y = cp(ui).facts_y() + i * ConnectionPage::kFactPitch;
        for (const uint16_t c : {kInk, kInk2})
            n += count_px(y + 3, y + 18, kOppRailThickness, kOppRailThickness + 2, c) + count_px(y + 19, y + 21, kOppRailThickness + 52, kOppRailThickness + 200, c);
    }
    return n;
}
static std::vector<uint16_t> section_px(Ui &ui, int s) {
    return {g_panel + cp(ui).section_y(s) * LCD_WIDTH, g_panel + cp(ui).section_y(s + 1) * LCD_WIDTH};
}

// No offer is in use once the device left or the charger went, nor while its Request stands refused (Reject, Wait). A role swap the
// partner refused sets `rejected` too: there PS_RDY still stands and so does the mark.
static void test_no_offer_in_use_after_the_contract() {
    enum { Live, SwapRefused, Refused, SinkLeft, Detached, DetachedHeld, Cases };
    std::vector<uint16_t> refused_slice, plain_slice;
    for (int k = Live; k < Cases; k++) {
        Ui &ui = blank_ui();
        uint32_t t = 90000;
        inline_pd_scene(ui, t);
        pd::Contract &ct = g_stub.contract;
        if (k == SwapRefused || k == Refused) ct.rejected = true;
        if (k == Refused) ct.ready = false;
        if (k == SinkLeft) g_stub.pm.current_ma = 0;
        if (k >= Detached) {   // the page open across it keeps the last offers, in grey, also under a contract the driver still holds
            const pd::Contract kept = ct;
            ui.goto_page(kConnTabAlias, t += 100);
            settle(ui, t);
            unplug_charger(ui, t);
            if (k == DetachedHeld) ct = kept;
        } else for (int i = 0; i < 70; i++) ui.tick(t += 100);
        CHECK_EQ(int(ui.link().attached()), int(k < Detached));
        CHECK_EQ(ui.link().sink_left() && ui.link().attached(), k == SinkLeft);
        settle(ui, t);
        if (k == Refused) {   // Link: the refused level has neither a mark nor a row of its own
            refused_slice = section_px(ui, 0);
            const pd::Contract kept = ct;
            ct = {};
            for (int i = 0; i < 10; i++) ui.tick(t += 100);
            settle(ui, t);
            plain_slice = section_px(ui, 0);
            ct = kept;
            CHECK(refused_slice == plain_slice);
        }
        if (k < Detached) ui.goto_page(kConnTabAlias, t += 100);
        for (int i = 0; i < 40; i++) ui.tick(t += 100);
        settle(ui, t);
        CHECK_EQ(held::shown_caps().valid, true);
        const int marks = use_marks(ui);
        if ((marks > 0) != (k == Live || k == SwapRefused)) std::printf("case %d: %d mark pixels\n", k, marks);
        CHECK_EQ(marks > 0, k == Live || k == SwapRefused);
        if (k < Detached) CHECK_EQ(facts_text(ui, t).find("Used\n") != std::string::npos, k != Refused);
    }
    g_stub.contract = {}; g_stub.caps = {}; g_stub.em = {};
}

// A question answered with nothing in it, or refused, keeps its row (UI_SYSTEM 0.3: one row per question).
static void test_an_empty_or_refused_answer_keeps_its_row() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    attach_charger(ui, t);
    g_stub.survey.start(kSurveyCtx, t);
    for (unsigned f = 0; f < pd::kSvFields; f++) g_stub.survey.set(pd::SvField(f), pd::SvOutcome::Answered);
    g_stub.ext.caps_ext = {};
    g_stub.ext.caps_ext.valid = true;   // Source_Capabilities_Extended with no PDP and no vendor id
    static constexpr uint8_t bat[] = {0, 0x06, 533 & 0xFF, 533 >> 8};   // present, discharging
    g_stub.asked.keep(uint16_t(pd::make_header(pd::kDataBatteryStatus, 1, 2) | 0x100), bat);
    g_stub.asked.ask[pd::kAskBatteryCap] = pd::Asked::NotSupported;
    ui.goto_page(kConnTabAlias, t += 100);
    settle(ui, t);
    std::string s = facts_text(ui, t);
    CHECK(s.find("Ext\nnone\n") != std::string::npos);
    CHECK(s.find("discharging") != std::string::npos);
    CHECK(s.find("Bat cap\nnot supported\n") != std::string::npos);
    g_stub.asked = {}; g_stub.ext = {}; g_stub.survey = {};
}

int main() {
    test_the_offer_in_use_on_the_charger_and_sink_pages();
    test_no_offer_in_use_after_the_contract();
    test_an_empty_or_refused_answer_keeps_its_row();
    test_link_contract_is_pinned_to_the_bottom();
    test_link_pinned_contract_is_never_focused();
    test_auto_wake_waits_for_the_drivers_reread();
    test_pd_verdict_counts_the_k2s_own_sink();
    test_contract_section_k2_sink_and_inline();
    test_contract_row_worst_case_fits();
    test_replug_hint_on_the_sink_slice();
    test_op_message_tones();
    test_emarker_reboot_alert();
    test_emarker_read_is_stepped();
    test_sink_twin_save_row();
    test_sink_twin_save_direct();
    test_sink_twin_save_asks_after_confirm();
    test_source_tab_hero_follows_the_pdp();
    test_source_tab_offer_groups_bank();
    test_source_tab_offer_groups_epr();
    test_reset_link_attaches_after_pd_detach();
    test_own_contract_is_no_sink_on_the_slice();
    test_auto_wake_once_on_the_charger_overview();
    test_auto_wake_settles_then_toasts();
    test_auto_wake_waits_for_the_line_trial();
    test_auto_wake_never_over_a_vbus_cut_hold();
    test_auto_wake_not_on_other_tabs_or_views();
    test_auto_wake_honours_the_auto_read_block();
    test_auto_wake_needs_the_live_facts_too();
    test_auto_wake_over_held_offers();
    test_auto_wake_replug_under_held_offers();
    test_auto_wake_after_a_failed_line_trial();
    test_auto_wake_presents_the_armed_spoof();
    test_link_reset_sleeping_source_falls_back_to_one_wake();
    test_link_reset_returning_source_no_fallback();
    test_link_reset_inline_never_falls_back();
    test_link_reset_live_ready_without_cable_cycles_cc_and_wakes();
    test_wake_presents_rd_on_a_dark_port();
    test_wake_any_bank_idle_port_wakes_once();
    test_wake_any_empty_port_one_attempt();
    test_wake_any_never_inline_or_blocked();
    test_wake_any_dual_role_bank_wakes_once();
    test_a_floating_cc_line_is_no_waiting_charger();
    test_wake_any_charger_waiting_wakes_once();
    test_wake_any_idle_setting_without_a_hold();
    test_wake_any_replug_rearms();
    test_wake_any_own_release_is_not_a_replug();
    test_wake_any_not_while_the_ring_passes();
    test_wake_any_dark_attach_blips_do_not_loop();
    test_sink_tab_pd_body_shows_the_raw_vooc_note();
    test_sink_tab_no_pd_shows_the_raw_vooc_note();
    test_sink_tab_offers_identify_when_a_device_is_alone();
    test_identify_log_keeps_fixed_text_in_the_format();
    test_survey_nothing_active_before_refresh();
    test_survey_refresh_item_starts_it();
    test_survey_status_line();
    test_auto_read_gate();
    test_auto_read_states_all_rotations();
    test_survey_details_rows_follow_the_survey();
    test_refresh_goes_through_the_rescan_module();
    test_the_rescan_comeback_lands_on_the_source_tab();
    test_live_request_repaints_only_its_rows();
    test_worst_case_rows_fit();
    test_cable_tab_answered_row();
    test_cable_full_rows();
    test_charger_tab_keeps_the_offers();
    test_charger_tab_shows_the_list_after_the_vendor_chain();
    test_held_epr_list_outlives_the_live_one();
    test_cable_tab_keeps_a_read_cable();
    test_empty_pages_say_what_fills_them();
    test_each_tab_shows_its_own_side();
    test_sink_tab_not_empty_when_a_sink_was_seen();
    test_source_tab_leaves_waiting_after_timeout();
    test_source_tab_typec_advertisement();
    test_source_and_sink_tabs_say_in_use_when_possibly_inline();
    test_source_tab_legacy_row_skips_pd_verdicts();
    test_sink_tab_omits_empty_data_row();
    test_sink_tab_pwr_row_is_a_budget_without_pd();
    test_proto_row_survives_the_row_cap();
    test_thunderbolt_and_dp_rows();
    test_data_row_only_when_it_adds_something();
    test_non_displayed_inputs_do_not_run_match_live();
    test_place_aliases_pick_tab();
    test_topology_from_the_cc_lines();
    test_passive_facts_are_the_pages_facts();
    test_topology_unknown_unless_passive_and_dead();
    test_empty_states_are_passive();
    test_place_items_per_tab();
    test_save_cable_says_what_happened();
    test_cable_share_carries_the_full_read();
    test_sink_id_row_marks_a_sniffed_identity();
    test_sink_tab_no_pd_offered_unanswered();
    test_source_tab_no_pd_never_offered_all_rotations();
    test_widest_vendor_all_rotations();
    test_widest_vendor_identify_all_rotations();
    test_pd_present_keeps_identify_offered();
    test_dual_role_device_page_agrees_with_link();
    test_ask_device_with_a_charger_alone();
    test_single_tools_lock_one_tab();
    test_tools_rows_open_single_tools();
    test_svooc_trigger_rise_is_not_a_sink();
    test_device_place_inline_interrogate_and_readout();
    test_device_place_inline_interrogate_with_sink_pdos();
    test_device_place_standalone_and_self_powered_identify();
    test_place_actions_then_facts();
    test_changing_lists_keep_their_place();
    test_cable_identity_positive_chips_and_no_trunc();
    test_cable_with_vid_0_shows_no_zero_ids();
    test_device_with_a_placeholder_vid_shows_no_ids();
    test_device_place_telemetry_rows_and_live_repaints();
    test_cable_read_emarker_ux_paths();
    test_cable_alone_miss_retries_until_back();
    test_cable_alone_retry_drops_the_old_cable_rows();
    test_cable_alone_retry_answer_reads_the_cable();
    test_cable_alone_retry_stops_on_leave_vbus_inline_and_its_own_end();
    test_a_miss_not_alone_never_retries();
    test_cable_alone_retry_renders();
    test_device_scroll_thumb_reaches_bottom();
    test_device_scroll_toast_stays_on_top();
    test_overview_3slice_focus_and_navigation();
    test_reset_link_actions_standalone_inline_selfpowered();
    test_overview_provenance_lowered_and_bottleneck();
    test_cable_limit_in_contract_kind();
    test_inline_sink_is_not_the_k2_with_boot_pin_latched();
    test_inline_overview_power_fields_and_w_hero_slices();
    test_link_reset_mid_session_inline_and_k2_contract();
    test_tools_ring_position_and_triggers();
    test_charger_place_goes_stale_on_detach();
    test_back_goes_home_from_every_ring_page();
    test_overview_slices_go_stale_on_detach();
    test_new_attach_drops_the_last_session();
    test_standalone_cable_read_is_not_stale();
    test_cable_slice_goes_stale_on_a_vbus_only_detach();
    test_failed_cable_reread_marks_the_read_last();
    test_cable_empty_hints_render();
    test_presence_marks_an_unplugged_cable_last();
    test_presence_pulse_lands_on_a_later_tick();
    test_presence_runs_on_the_cable_place_only();
    test_presence_guards_stop_the_pulse();
    test_presence_orientation_a_reads_cc2_only();
    test_sink_slice_goes_stale_when_the_sink_leaves();
    test_charger_slice_revision_chip_names_the_wire_revision();
    test_charger_slice_lim_chip_while_armed();
    test_stale_charger_slice_drops_lim_chip();
    test_sheet_offer_keys_are_kind_badges();
    test_overview_slices_facts_only();
    test_charger_slice_follows_a_vbus_cut_hold();
    // VID-PID fallback & Mfr/Ext row tests
    {
        Ui &ui = fresh_ui();
        uint32_t t = 20000;
        attach_charger(ui, t);
        g_stub.vdm = {};
        g_stub.vdm.identity.valid = true;
        g_stub.vdm.identity.vid = 0xFFFF;
        g_stub.vdm.identity.pid = 0xFFFF;
        g_stub.vdm.identity.vendor = "Unknown";
        g_stub.ext = {};
        g_stub.ext.caps_ext.valid = true;
        g_stub.ext.caps_ext.vid = 0x2717;
        g_stub.ext.caps_ext.pid = 0x4321;
        show(ui, 0, t);
        open_facts(ui, t);
        settle(ui, t);
        auto has_row = [](const char *val) {
            for (int i = 0; i < ConnectionPage::kPlaceRows; ++i)
                if (row_value_is(i, val)) return true;
            return false;
        };
        // Source ID row skips FFFF:FFFF and falls back to SCEDB 2717:4321 + vendor.
        CHECK(has_row("2717:4321 XIAOMI"));
        // The header line names the same maker as the row, wherever the VID came from.
        const uint64_t from_scedb = hero_hash();
        const pd::VdmInfo was = g_stub.vdm;
        const auto ext_was = g_stub.ext;
        g_stub.vdm.identity.vid = 0x2717; g_stub.vdm.identity.pid = 0x4321; g_stub.vdm.identity.vendor = "XIAOMI";
        g_stub.ext = {};
        settle(ui, t += 100);
        CHECK(from_scedb == hero_hash());
        g_stub.vdm.identity.vid = 0x291A;
        settle(ui, t += 100);
        CHECK(from_scedb != hero_hash());
        g_stub.vdm = was;
        g_stub.ext = ext_was;

        // Mfr with real VID:PID overrides SCEDB on Source ID row.
        g_stub.ext.mfr.valid = true;
        g_stub.ext.mfr.vid = 0x291A;
        g_stub.ext.mfr.pid = 0x0102;
        std::strcpy(g_stub.ext.mfr.name, "Anker Innovations");
        settle(ui, t += 100);
        CHECK(has_row("291A:0102 ANKER"));

        // Further down the same page: Mfr shows VID:PID alongside the name (whole, on its own row), Ext ID the SCEDB VID:PID.
        const std::string all = facts_text(ui, t);
        CHECK(all.find("291A:0102\n") != std::string::npos);
        CHECK(all.find("Anker Innovations\n") != std::string::npos);
        CHECK(all.find("2717:4321 XIAOMI\n") != std::string::npos);
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
    }
    // Sink State row must never show "Ready, EPR" on an SPR contract even when the sink sets RDO bit 22 (kRdoFEpr).
    {
        Ui &ui = fresh_ui();
        make_inline(ui, 20000);
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 3350;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.epr = false; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 5;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 12000, 12000, 3000, 0, 36000};
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
        g_stub.caps.pdos[4] = {pd::PdoType::Fixed, 20000, 20000, 3350, 0, 67000};
        g_stub.caps.raw_header = 0x5181; g_stub.caps.rx_count++;
        g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.accepted = true;
        g_stub.contract.pos = 5; g_stub.contract.mv = 20000; g_stub.contract.op_ma = 3350; g_stub.contract.max_ma = 3350;
        g_stub.contract.flags = pd::kRdoFEpr;
        uint32_t t = 21000;
        show(ui, 2, t);
        CHECK(row_value_is(2, "Ready", kDim));
        CHECK(!row_value_is(2, "Ready, EPR", kDim));
        // Mid-contract SPR contract without caps: still must not show "Ready, EPR".
        g_stub.caps = {};
        show(ui, 2, t);
        CHECK(row_value_is(2, "Ready", kDim));
        CHECK(!row_value_is(2, "Ready, EPR", kDim));
        // Actual EPR contract (EPR Source_Capabilities) keeps "Ready, EPR".
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.epr = true; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 8;
        g_stub.caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000};
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.contract.pos = 8; g_stub.contract.mv = 28000; g_stub.contract.op_ma = 5000; g_stub.contract.max_ma = 5000;
        show(ui, 2, t);
        CHECK(row_value_is(2, "Ready, EPR", kDim));
    }
    // Mid-contract flash at 19.7 V Type-C (caps missed): wording states only what K2 observed ("No PD offers seen").
    {
        CHECK_STR(text::conn::kNoPdNeverL, "No PD offers seen");
        CHECK_STR(conn::no_pd_line(conn::Tab::Source, pd::PdNoneWhy::SourceNeverOffered), "No PD offers seen");
        CHECK_STR(conn::no_pd_line(conn::Tab::Sink, pd::PdNoneWhy::SourceNeverOffered), "No PD offers seen");
        Ui &ui = fresh_ui();
        g_stub.cc = 1;
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 19700;
        g_stub.pm.current_ma = 500;
        g_stub.pd_seen_attach = false;
        g_stub.caps.valid = false;
        g_stub.typec_ma_val = 3000;
        uint32_t t = 30000;
        for (int i = 0; i < 20; i++) ui.tick(t += 100);
        CHECK_EQ(int(ui.link().pd_verdict()), int(pd::PdVerdict::None));
        CHECK_EQ(int(ui.link().pd_none_why()), int(pd::PdNoneWhy::SourceNeverOffered));
        for (int r = 0; r < rotations(); r++) {
            ui.set_rotation(r, t += 100);
            ui.open_place(bench::Place::Charger, t += 100);
            settle(ui, t);
            ui.goto_page(kConnTabAlias, t += 100);
            settle(ui, t);
        }
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
    }
    test_overview_stack_pins_live_row_and_repaints_now_alone();
    // 49.5 W charger (11 V x 4.5 A = 49500 mW, no SCEDB): Charger tab hero and Link Overview Charger slice both round to 50W.
    {
        auto render_charger_hero = [](uint32_t mv, uint32_t ma, uint32_t mw, uint64_t &tab_h, uint64_t &slice_h) {
            Ui &ui = fresh_ui();
            make_inline(ui, 11000);
            g_stub.pm_online = true;
            g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
            g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
            g_stub.caps.pdos[1] = {pd::PdoType::Pps, 3300, static_cast<uint16_t>(mv), static_cast<uint16_t>(ma), 0, mw};
            g_stub.caps.raw_header = 0x2181; g_stub.caps.rx_count++;
            g_stub.pd_seen_attach = true;
            uint32_t t = 21000;
            for (int i = 0; i < 12; i++) ui.tick(t += 100);
            ui.goto_page(kConnTabAlias, t += 100);
            settle(ui, t);
            slice_h = hero_hash();
            show(ui, 0, t);
            tab_h = hero_hash();
        };
        uint64_t tab50 = 0, slice50 = 0, tab495 = 0, slice495 = 0, tab49 = 0, slice49 = 0;
        render_charger_hero(20000, 2500, 50000, tab50, slice50);
        render_charger_hero(11000, 4500, 49500, tab495, slice495);
        render_charger_hero(20000, 2450, 49000, tab49, slice49);
        CHECK_EQ(tab495, tab50);
        CHECK_EQ(slice495, slice50);
        CHECK(tab495 != tab49);
        CHECK(slice495 != slice49);
    }
    // 140 W EPR charger with SPR-only offers (e.g. 105 W PPS): the Link Overview Charger slice reads the top mode, 105W, not the PDP.
    {
        auto render_slice = [](uint8_t pdp_w, uint8_t epr_pdp_w) {
            Ui &ui = fresh_ui();
            make_inline(ui, 5000);
            g_stub.pm_online = true;
            g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
            g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
            g_stub.caps.pdos[1] = {pd::PdoType::Pps, 5000, 21000, 5000, 0, 105000};
            g_stub.caps.raw_header = 0x2181; g_stub.caps.rx_count++;
            g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = pdp_w; g_stub.ext.caps_ext.epr_pdp_w = epr_pdp_w;
            g_stub.pd_seen_attach = true;
            uint32_t t = 22000;
            for (int i = 0; i < 12; i++) ui.tick(t += 100);
            ui.goto_page(kConnTabAlias, t += 100);
            settle(ui, t);
            return hero_hash();
        };
        const uint64_t h105 = render_slice(0, 0);
        const uint64_t h140 = render_slice(100, 140);
        CHECK(h140 == h105);   // the top mode, never the PDP (user 2026-12-05)
    }
    test_present_read();
    test_ask_for_5a_offers();
    test_ask_takes_over_a_leftover_contract();
    test_refresh_with_a_spoof_takes_over_a_leftover_contract();
    test_charger_header_pd_label_matches_slice();
    test_charger_header_hero_matches_slice();
    test_refresh_refused_present_says_why();
    // Cable-limited: the hero is the best SPR offer even when the EPR list (28 V 5 A, out of reach on this cable) is merged in.
    {
        auto lim_hero = [](bool epr_list) {
            Ui &ui = fresh_ui();
            uint32_t t = 24000;
            attach_charger(ui, t);
            g_stub.sink.state = pd::SinkState::Ready;
            g_stub.caps_this_attach = true;
            g_stub.pm.current_ma = 40;
            g_stub.caps.pdos[0].raw = 0x0A01912Cu | (1u << 23);
            g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = 100; g_stub.ext.caps_ext.epr_pdp_w = 140;
            g_stub.epr_info_caps = {};
            if (epr_list) {
                g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.num_pdos = 8;
                g_stub.epr_info_caps.pdos[0] = g_stub.caps.pdos[0]; g_stub.epr_info_caps.pdos[1] = g_stub.caps.pdos[1];
                g_stub.epr_info_caps.pdos[7].raw = (1400u << 10) | 500u;   // fixed 28 V 5 A
            }
            ui.open_connection(conn::Tab::Source, t);   // the Charger page header: the one hero left
            settle(ui, t);
            uint64_t h = 1469598103934665603ull;   // the hero only: the rows under it differ (the EPR row)
            for (int y = 2; y < 26; y++)
                for (int x = 16; x < 82; x++) h = (h ^ g_panel[y * LCD_WIDTH + x]) * 1099511628211ull;
            g_stub.epr_info_caps = {};
            return h;
        };
        CHECK_EQ(lim_hero(true), lim_hero(false));
    }
    // A spoof armed blocks the attach's auto read only while the charger talks to it (rev-fw finding 1: the SOP questions share
    // the transmitter with the spoof's answers); with no SOP' traffic the read runs over it.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 23000;
        attach_charger(ui, t);
        g_stub.sink.state = pd::SinkState::Ready;
        CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));
        const emrec::Record rec = emrec::builtin_cable(1);
        emk_spoof::arm(rec, {});
        CHECK(emk_spoof::active());
        CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::None));          // armed, nobody asks the cable: the read runs
        g_stub.sop_quiet = false;                                           // the charger talks to the spoof
        CHECK_EQ(int(ui.auto_read_block()), int(pd::SvWhy::ChargerTest));
        CHECK_EQ(int(ui.auto_read_block(false, true)), int(pd::SvWhy::None));   // the presenting wake handles it itself
        g_stub.sop_quiet = true;
        emk_spoof::disarm();
    }
    // Post-Ready PPS/AVS transition grace window: brief Accepted during rapid step updates repaints 0 pixels for 600 ms,
    // surfaces if it stalls past 600 ms, and surfaces Reject immediately.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 24000;
        attach_charger(ui, t);
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.caps_this_attach = true;
        g_stub.caps.pdos[0].raw = 0x0A01912Cu;
        g_stub.caps.pdos[1].raw = (3u << 30) | (210u << 17) | (33u << 8) | 60u;   // PPS 3.3-21V 3A
        g_stub.caps.num_pdos = 2;
        g_stub.contract.valid = true;
        g_stub.contract.pos = 2;
        g_stub.contract.mv = 9000;
        g_stub.contract.op_ma = 2000;
        g_stub.contract.max_ma = 2000;
        g_stub.contract.ready = true;
        g_stub.contract.accepted = true;
        g_stub.contract.requests = 1;
        g_stub.pm.vbus_mv = 9000;
        g_stub.pm.current_ma = 2000;
        g_stub.pm.power_mw = 18000;
        show(ui, 2, t);
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        const unsigned before = g_lcd_pixels;
        // Brief Accepted (< 600 ms): State row does not flicker
        g_stub.contract.ready = false;
        g_stub.contract.requests = 2;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(g_lcd_pixels, before);
        // Stalled Accepted (>= 600 ms): State row surfaces "Accepted"
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        CHECK(g_lcd_pixels > before);
        // Back to Ready, then Rejected: Rejected surfaces immediately
        g_stub.contract.ready = true;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        const unsigned before_rej = g_lcd_pixels;
        g_stub.contract.ready = false;
        g_stub.contract.accepted = false;
        g_stub.contract.rejected = true;
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 2);
        CHECK(g_lcd_pixels > before_rej);
        g_stub.caps = {};
        g_stub.contract = {};
    }
    // Standalone Reset & re-read with Ready contract + armed spoof presents the spoof via PdRescan instead of bare Hard Reset.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 25000;
        attach_charger(ui, t);
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.caps_this_attach = true;
        g_stub.self_powered = false;
        g_stub.bus_powered = false;
        emk_spoof::arm(emrec::builtin_cable(1), {});
        g_stub.eekeep_user = {ctcable::Kind::Builtin, 1};
        const int gaps0 = g_stub.gap_begins;
        const Ui::LinkResetResult res = ui.link_reset(false, t);
        CHECK_EQ(int(res), int(Ui::LinkResetResult::Cycled));
        CHECK(g_stub.ra_on);
        CHECK_EQ(g_stub.gap_begins, gaps0 + 1);
        g_stub.eekeep_user = {};
        emk_spoof::disarm();
    }
    // Every action of the Charger page expands its focused row with a non-empty help note.
    for (bool limited : {false, true}) {
        Ui &ui = fresh_ui();
        uint32_t t = 26000;
        attach_charger(ui, t);
        g_stub.sink.state = pd::SinkState::Ready;
        g_stub.caps_this_attach = true;
        g_stub.caps.pdos[0].raw = limited ? (0x0A01912Cu | (1u << 23)) : 0x0A01912Cu;
        ui.open_connection(conn::Tab::Source, t);
        settle(ui, t);
        const int count = cp(ui).act_count();
        CHECK_EQ(count, limited ? 2 : 1);
        for (int i = 0; i < count; i++) {
            CHECK_EQ(cp(ui).action_row(), i);
            const int fill_px = count_px(kit::kPlaceListY, kFooterY, kOppRailThickness, kOppRailThickness + 208, kFocusFill);
            const int note_px = count_px(kit::kPlaceListY + kit::kNoteDy, kFooterY, kOppRailThickness + kit::kTextX, kOppRailThickness + 208, kOnFocusDim);
            CHECK(fill_px > 6500);
            CHECK(note_px > 0);
            if (i + 1 < count) {
                ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
                settle(ui, t);
            }
        }
        g_stub.caps = {};
    }
    // Inline confirmed Reset & re-read invokes full link interrogation (charger offers + cable + sink) when available.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 28000;
        attach_charger(ui, t);
        make_inline(ui, t += 50);
        ui.goto_page(kMenuPageBase + uint8_t(Menu::Connection), t += 50);
        settle(ui, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // Overview -> the Charger page (row 0 = Reset & re-read)
        settle(ui, t);
        CHECK_EQ(int(cp(ui).item(cp(ui).action_row()).act), int(conn::Act::ResetLink));
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // 1st press arms confirmation
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);   // 2nd press triggers interrogate_start
        settle(ui, t);
        CHECK_EQ(g_stub.iq_starts, 1);
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_STR(ui.context().toast.view().data(), "Resetting link...");
    }
    // The Charger page says how each question of the survey ended, and no "Read:" toast comes up.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 30000;
        attach_charger(ui, t);
        g_stub.caps.valid = true;
        g_stub.caps.spec_rev = 2;
        g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0A01912Cu, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0x000641F4u, 100000};
        const pd::SvCtx novoo{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = false, .epr_capable = false};
        g_stub.survey.start_auto(novoo, t);
        g_stub.survey.poll(t, true, true);
        g_stub.survey.set(pd::SvField::Identity, pd::SvOutcome::Refused);
        g_stub.survey.set(pd::SvField::Svids, pd::SvOutcome::Refused);
        g_stub.survey.set(pd::SvField::Modes, pd::SvOutcome::NoSvids);   // no SVID came back: Discover Modes was never sent
        g_stub.survey.set(pd::SvField::CapsExt, pd::SvOutcome::Refused);
        g_stub.survey.set(pd::SvField::MfrInfo, pd::SvOutcome::Refused);
        g_stub.survey.finish(t + 100);
        g_stub.survey.abandon();
        CHECK(g_stub.survey.ran());
        CHECK_EQ(g_stub.survey.got(), 1u);
        ui.open_connection(conn::Tab::Source, t += 50);
        settle(ui, t);
        // No "Read:" completion toast.
        CHECK_EQ(ui.context().toast.active(t), false);
        // How each question ended, on the one page: refused, never sent, not asked; the count of answers last.
        const std::string all = facts_text(ui, t);
        CHECK(all.find("not supported") != std::string::npos);
        CHECK(all.find("no SVIDs") != std::string::npos);
        CHECK(all.find("1 of 5 answered") != std::string::npos);
    }
    // Lightened Link Overview with inline sink: no Charger/Sink left-column "now" wattage, no right-hand wattage on the
    // negotiated Sink row, "Neg: XW, Act: YW" directly below it, and no "Requested" chip or "Request only" row.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 55000;
        make_inline(ui, t);
        g_stub.pm_online = true;
        g_stub.pd_seen_attach = true;
        g_stub.caps = {};
        g_stub.caps.valid = true;
        g_stub.caps.spec_rev = 2;
        g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0A01912Cu, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0x0002D12Cu, 27000};
        g_stub.caps.raw_header = 0x1181;
        g_stub.caps.rx_count++;
        g_stub.contract = {};
        g_stub.contract.valid = true;
        g_stub.contract.ready = false;   // in-flight Request: no "Requested" chip on Sink tag line
        g_stub.contract.pos = 2;
        g_stub.contract.mv = 9000;
        g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
        g_stub.pm.vbus_mv = 9000;
        g_stub.pm.current_ma = 2000;
        g_stub.pm.power_mw = 18000;
        for (int i = 0; i < 6; i++) ui.tick(t += 100);
        ui.open_place(bench::Place::Charger, t += 100);
        settle(ui, t);
        CHECK_EQ(cp(ui).overview_mode(), true);
        const int x0 = kOppRailThickness;
        const int cy = sec_y(4) + 2, cr = cy + kit::kSecHeadH;   // the contract box: its heading, its row
        // The contract heading reads Neg and Act (dim text); the Sink heading has no "Requested" chip.
        CHECK(count_px(cy, cr, x0 + 70, x0 + 208, kDim) > 0);
        CHECK_EQ(count_px(sec_y(2), sec_y(2) + kit::kSecHeadH, x0 + 40, x0 + kit::kSecChipEnd, kInk2), 0);
        // The contract row: the 9V 3A PDO, the arrow and the reading in unit colours.
        CHECK(count_px(cr, cr + kit::kSecRowH, x0 + kit::kSecValX, x0 + 208, kVolt) > 0);
        CHECK(count_px(cr, cr + kit::kSecRowH, x0 + kit::kSecValX, x0 + 208, kAmp) > 0);
        // The focused Charger: focus ground beside its rows, the live row's bar.
        {
            int live = 0;
            for (int r = 0; r < 2; r++) {
                const int y = sec_y(0) + kit::kSecHeadH + r * kit::kSecRowH + 7;
                CHECK_EQ(g_panel[y * LCD_WIDTH + x0 + 3], kFocusFill);
                live += g_panel[y * LCD_WIDTH + x0 + kit::kSecLiveX] == kInk;
            }
            CHECK_EQ(live, 1);
        }
        // Updating live power follows power::read_display() (Settings > Smoothing) on the very next tick (no 1000 ms
        // hold or pm_avg lag) and repaints only the contract section + rail, not the page.
        {
            const auto row_hash = [&] {
                uint32_t h = 2166136261u;
                for (int y = cy; y < cr + kit::kSecRowH; y++)
                    for (int x = x0; x < x0 + 208; x++) h = (h ^ g_panel[y * LCD_WIDTH + x]) * 16777619u;
                return h;
            };
            const uint32_t before_row_hash = row_hash();
            const unsigned before_px = g_lcd_pixels;
            // pm_avg stays at 18W while display smoothing (pm_display) jumps to 9W; 1 tick updates Act immediately.
            g_stub.pm_display_set = true;
            g_stub.pm_display = g_stub.pm;
            g_stub.pm_display.current_ma = 1000;
            g_stub.pm_display.power_mw = 9000;
            ui.tick(t += 100);
            while (ui.painting()) ui.tick(t += 2);
            CHECK(g_lcd_pixels - before_px > 0);
            CHECK(g_lcd_pixels - before_px < 208u * 79u);
            CHECK(row_hash() != before_row_hash);
            g_stub.pm_display_set = false;
            g_stub.pm.current_ma = 1000;
            g_stub.pm.power_mw = 9000;
            settle(ui, t);
        }
        // With Sink_Capabilities known (15V 2.5A, 9V 3A live, 5V 1.5A): the unfocused Sink shows its live row alone.
        g_stub.contract.ready = true;
        g_stub.sink_seen.valid = true;
        g_stub.sink_seen.n = 3;
        g_stub.sink_seen.raw = {0x00019096u, 0x0002D12Cu, 0x0004B0FAu};
        for (int i = 0; i < 6; i++) ui.tick(t += 100);
        settle(ui, t);
        CHECK_EQ(sec_y(3) - sec_y(2), int(kit::section_h(1)));
        CHECK_EQ(g_panel[(sec_y(2) + kit::kSecHeadH + 7) * LCD_WIDTH + x0 + kit::kSecLiveX], kInk);
        dump_panel("k2_link_lighten_portrait");
        ui.set_rotation(1, t += 100);
        settle(ui, t);
        dump_panel("k2_link_lighten_landscape");
        // The Sink focused: all three rows, the live one with its bar.
        ui.set_rotation(0, t += 100);
        ui.open_place(bench::Place::Device, t += 100);
        settle(ui, t);
        CHECK_EQ(sec_rows_end(2) - sec_y(2) - kit::kSecHeadH, 3 * kit::kSecRowH);
        CHECK(stack_row_ink(2, 2) > 0);
        dump_panel("k2_link_sink_focused_portrait");
        ui.set_rotation(1, t += 100);
        settle(ui, t);
        dump_panel("k2_link_sink_focused_landscape");
        ui.set_rotation(0, t += 100);
        settle(ui, t);
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
        g_stub.caps = {};
        g_stub.contract = {};
        g_stub.sink_seen = {};
    }
    {
        // Sink -> Ask device alone on DRP does NOT populate Charger LAST (held), shows identify_svids(),
        // and an attached DRP source shows "Dual-role" + "Ask to read sink caps" on Sink slice cleanly.
        Ui &ui = fresh_ui();
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 0;
        uint32_t t = drp_ticks(ui, 12000, 15);
        CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
        ui.open_place(bench::Place::Charger, t);
        t = drp_ticks(ui, t, 8);
        settle(ui, t);
        dump_panel("k2_drp_idle_overview");
        // Switch to Sink slice and open Actions -> row 0 is Ask device.
        ui.open_place(bench::Place::Device, t += 100);
        t = drp_ticks(ui, t, 4);
        CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        t = drp_ticks(ui, t, 2);
        while (ui.painting()) ui.tick(t += 2);
        CHECK_EQ(cp(ui).action_row(), 0);
        CHECK_STR(cp(ui).item(0).label, "Ask device");
        CHECK_EQ(cp(ui).item(0).enabled, true);
        dump_panel("k2_drp_sink_actions");
        // Simulate alone Identify acquiring incidental 5V caps while ident_alone_active is true.
        g_stub.ident_alone_active = true;
        g_stub.cc = 1;
        g_stub.pm.vbus_mv = 5000;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 1500, 0, 7500};
        g_stub.caps.pdos[0].raw = 0x24019096u;
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        g_stub.caps_this_attach = true;
        for (int i = 0; i < 30; i++) ui.tick(t += 100);   // 3 s (> kOfferSettleMs)
        // Release after Identify completes: Charger LAST must remain empty!
        g_stub.ident_alone_active = false;
        g_stub.cc = 0; g_stub.pm.vbus_mv = 0;
        g_stub.caps = {}; g_stub.caps_this_attach = false;
        g_stub.ident_current = true;
        g_stub.ident.state = pd::IdState::Done;
        g_stub.ident.ok_mask = (1u << int(pd::IdStep::Identity)) | (1u << int(pd::IdStep::Svids)) | (1u << int(pd::IdStep::SinkCap));
        g_stub.ident.dual_role = pd::kIdDrpToggle | pd::kIdDrpSinkPdo;
        g_stub.ident.revision = 0x31200000u;
        g_stub.ident.num_sink_pdos = 2;
        g_stub.ident.sink_pdos = {0x3601912Cu, 0x0002D12Cu, 0, 0, 0, 0, 0};
        g_stub.ident_identity.valid = true; g_stub.ident_identity.vid = 0x18D1; g_stub.ident_identity.pid = 0x4EE7;
        g_stub.ident_identity.vendor = "Google";
        g_stub.ident_svids[0] = 0xFF01; g_stub.ident_num_svids = 1;
        t = drp_ticks(ui, t, 8);
        CHECK_EQ(held::showing_held(), false);
        CHECK_EQ(held::shown_caps().valid, false);
        ui.on_button(Button::Back, ButtonEvent::Short, t += 100);   // back to Overview
        settle(ui, t);
        dump_panel("k2_drp_sink_identified");
        // Verify Sink details uses identify_svids() when ident_current is true.
        ui.goto_page(kConnTabAlias + 2, t += 100);
        settle(ui, t);
        bool saw_dp_svid = false;
        for (int r = 0; r < cp(ui).result_rows() && r < 9; r++) {
            if (place_row_value_is(r, "DISPLAYPORT", kDim)) saw_dp_svid = true;
        }
        CHECK_EQ(saw_dp_svid, true);

        // Attached DRP source (Charger woke a 100 W DRP power bank): Sink slice shows Dual-role + Ask to read sink caps!
        g_stub.ident_current = false; g_stub.ident_num_svids = 0; g_stub.ident = {}; g_stub.ident_identity = {};
        g_stub.cc = 1; g_stub.pm.vbus_mv = 5000;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[0].raw = 0x2001912Cu;   // bit 29 DRP set
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.pdos[1].raw = 0x000641F4u;
        g_stub.caps.raw_header = 0x2181; g_stub.caps.rx_count++;
        g_stub.caps_this_attach = true;
        g_stub.source_is_drp = true;
        ui.open_place(bench::Place::Charger, t += 100);
        for (int i = 0; i < 6; i++) ui.tick(t += 100);
        settle(ui, t);
        dump_panel("k2_drp_charger_awake_sink_hint");
        ui.open_place(bench::Place::Device, t += 100);
        settle(ui, t);
        CHECK_EQ(int(cp(ui).item(0).act), int(conn::Act::Identify));
        CHECK_EQ(cp(ui).item(0).enabled, true);
        CHECK(count_px(sec_y(2), sec_y(3), kOppRailThickness, kOppRailThickness + 208, kDim) > 0);
        g_stub.source_is_drp = false; g_stub.caps = {}; g_stub.caps_this_attach = false;
#ifdef K2_TRUNC_LOG
        CHECK_EQ(k2::trunc::failures(), 0);
#endif
    }
    test_the_chargers_answers();
    test_a_power_cut_moves_the_offers();
    test_the_epr_row_outlives_a_run();
    test_a_shorter_list_drops_its_rows();
    test_a_power_cut_is_not_the_cable();
    test_dps_beside_the_contract();
    return test_report("test_ui_connection_page");
}
