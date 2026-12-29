// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > Bench supply, Fuse and Charge limit (k2/ui/ui_guard.hpp) through the real Ui: what a key does to the guard service, the
// second OK of a confirm, the value editor's coarse and fine steps, BACK as Stop, and every row in every state and rotation.
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "fake_lcd.h"
#include "k2/guard/guard_hw.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_guard.hpp"
#include "test_tier.hpp"
#include "test_util.h"
#include "ui_stubs.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2;
namespace gd = k2::guard;

namespace {
gd::Facts g_f;
std::uint32_t g_t = 1000;
gd::Service& sv() { return gd::hw::service(); }

// A PD source with fixed 5..20 V and PPS 5-21 V 3 A that the K2 holds at 5 V.
void world() {
    g_stub = {};
    stub_guard_reset();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    static pd::SourceCaps caps;
    caps = {};
    caps.valid = true;
    caps.num_pdos = 2;
    caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0801912C, 15000};
    caps.pdos[1] = {pd::PdoType::Pps, 5000, 21000, 3000, 0xC9A4323C, 63000};
    g_f = {};
    g_f.now = 1000;
    g_f.meter = g_f.host = g_f.ready = true;
    g_f.own = gd::Own::Pd;
    g_f.mv = 5000;
    g_f.pos = 1;
    g_f.c_mv = g_f.r_mv = 5000;
    g_f.c_ma = 3000;
    g_f.cap_mv = 36000;
    g_f.caps = &caps;
    static pd::SourceCaps info;
    g_f.info = &info;
    sv().poll(g_f);
}

// The service's world: a Request is granted at once, a Detach opens the port.
void go(std::uint32_t ms) {
    for (std::uint32_t e = 0; e < ms; e += 20) {
        g_f.now += 20;
        const gd::Act a = sv().poll(g_f);
        if (a.k == gd::Act::K::Request) { g_f.pos = a.pos; g_f.c_mv = g_f.r_mv = a.mv; g_f.mv = a.mv; g_f.c_ma = a.ma; }
        if (a.k == gd::Act::K::Release) { g_f.pos = 1; g_f.c_mv = g_f.r_mv = 5000; g_f.mv = 5000; }
        if (a.k == gd::Act::K::Detach) { g_f.detached = true; g_f.ready = false; g_f.mv = 0; g_f.ma = 0; g_f.own = gd::Own::None; }
    }
}

Ui& fresh_ui(int rot) {
    static Ui* ui = nullptr;
    delete ui;
    ui = new Ui();
    ui->init(g_t, false);
    ui->set_rotation(std::uint8_t(rot), g_t);
    ui->tick(g_t += 100);
    return *ui;
}

void settle(Ui& ui) {
    ui.tick(g_t += 300);
    while (ui.painting()) ui.tick(g_t += 20);
}

void press(Ui& ui, Button b, int n = 1) {
    while (n-- > 0) { ui.on_button(b, ButtonEvent::Short, g_t); settle(ui); }
}

const GuardPage* open(Ui& ui, Menu m) {
    ui.goto_page(std::uint8_t(Page::Lines), g_t);
    CHECK(ui.push_menu(m, g_t));
    settle(ui);
    return ui.guard_page(m);
}

void dump(const char* name, int rot) {
    if (const char* dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_guard_%s_r%d.panel", dir, name, rot);
        if (FILE* f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
}

void test_supply_keys() {
    world();
    Ui& ui = fresh_ui(0);
    const GuardPage* p = open(ui, Menu::Supply);
    CHECK(p != nullptr);
    CHECK_EQ(p->selected(), 0);
    press(ui, Button::Plus);                                      // Volts
    press(ui, Button::Ok);                                        // open: 1 V steps
    press(ui, Button::Plus, 4);                                   // 9 V
    press(ui, Button::Ok);                                        // 20 mV steps
    press(ui, Button::Plus);
    press(ui, Button::Ok);
    press(ui, Button::Minus);
    press(ui, Button::Ok);                                        // above 5 V: armed only
    CHECK(p->armed());
    CHECK(!sv().supply().on());
    press(ui, Button::Plus);                                      // another key takes the confirm back
    CHECK(!p->armed());
    press(ui, Button::Minus);
    press(ui, Button::Ok, 2);
    CHECK(sv().supply().on());
    CHECK_EQ(sv().supply().set_mv(), 9020);
    CHECK_EQ(sv().supply().set_ma(), 1000);
    go(3000); settle(ui);
    CHECK(p->word() == "CV");
    CHECK(p->status() == "PPS 9.02V");
    CHECK(sv().supply_fuse().armed());                            // the output is never on without a fuse
    press(ui, Button::Plus);                                      // a new setpoint waits for its own row
    press(ui, Button::Ok); press(ui, Button::Plus); press(ui, Button::Ok, 2);
    CHECK_EQ(sv().supply().set_mv(), 9020);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    CHECK_EQ(sv().supply().set_mv(), 9020);
    CHECK(p->armed());
    press(ui, Button::Ok);
    CHECK_EQ(sv().supply().set_mv(), 10000);
    go(2000); settle(ui);
    press(ui, Button::Back);                                      // Stop first, then leave
    CHECK(!sv().supply().on());
    CHECK_EQ(int(ui.menu()), int(Menu::Supply));
    go(3000); settle(ui);
    CHECK(g_f.detached);
    CHECK(p->word() == "OFF");
    press(ui, Button::Back);
    CHECK(ui.guard_page(Menu::Supply) == nullptr);
}

void test_fuse_and_limit_keys() {
    world();
    Ui& ui = fresh_ui(1);
    const GuardPage* p = open(ui, Menu::Fuse);
    press(ui, Button::Ok);                                        // the default: 3 A, latch off, alarm inline: no confirm
    CHECK(sv().fuse().armed());
    CHECK_EQ(sv().fuse().cfg().oc_ma, 3000);
    press(ui, Button::Plus);
    press(ui, Button::Ok); press(ui, Button::Plus);               // locked while armed
    CHECK_EQ(sv().fuse().cfg().ov_mv, 0);
    go(1000); g_f.ma = 5000; go(40); settle(ui);
    CHECK(p->word() == "TRIP");
    go(2000); settle(ui);
    CHECK(sv().latched());
    press(ui, Button::Minus, 9);
    press(ui, Button::Ok);                                        // Reset fuse
    CHECK(!sv().latched());
    CHECK(sv().fuse().armed());
    CHECK(p->word() == "ARMED");
    sv().fuse_off();
    settle(ui);
    press(ui, Button::Back);

    world();
    p = open(ui, Menu::ChargeLimit);
    press(ui, Button::Plus, 7);                                   // Inline
    press(ui, Button::Ok);
    press(ui, Button::Minus, 7);
    press(ui, Button::Ok);
    CHECK(p->armed());                                            // resetting a device's link is armed by a second OK
    CHECK(!sv().limiter().on());
    press(ui, Button::Ok);
    CHECK(sv().limiter().on());
    press(ui, Button::Back);                                      // a page change leaves it running
    CHECK(ui.guard_page(Menu::ChargeLimit) == nullptr);
    go(1000);
    CHECK(sv().limiter().on());
    p = open(ui, Menu::ChargeLimit);
    press(ui, Button::Ok);
    CHECK_EQ(int(sv().limiter().why()), int(gd::Stop::User));
}

// Behind a sink: the Charge limit page ends the resets still to come with its own key, and never asks to unplug what
// draws nothing.
void test_inline_limit_cut_on_the_page() {
    world();
    Ui& ui = fresh_ui(0);
    gd::LimitCfg l; l.secs = 1; l.flags = gd::kFuseResetInline;
    CHECK_EQ(int(sv().limit_arm(l, true)), int(gd::Res::Ok));
    g_f.own = gd::Own::InlinePd; g_f.ma = 2000; go(1100);
    const GuardPage* p = open(ui, Menu::ChargeLimit);
    CHECK(sv().cut().resetting());
    CHECK(p->status() == "Link reset. Watching the amps");
    press(ui, Button::Ok);                                        // the first row: End
    CHECK(!sv().cut().resetting());
    CHECK(!sv().cut().busy());
    CHECK(!sv().limiter().on());                                  // End, not a new Start
    press(ui, Button::Back);
    world();                                                      // alarm only
    l.flags = 0;
    sv().limit_off();
    CHECK_EQ(int(sv().limit_arm(l, false)), int(gd::Res::Ok));
    g_f.own = gd::Own::InlinePd; g_f.ma = 2000; go(1100);
    p = open(ui, Menu::ChargeLimit);
    CHECK(p->status() == "K2 can't cut it. Unplug device");
    g_f.ma = 20; go(100); settle(ui);
    CHECK(p->status() != "K2 can't cut it. Unplug device");
}

std::vector<std::uint16_t> snap() { return std::vector<std::uint16_t>(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT); }

// Settings written from the shell or the web show on the open page; a value in an open editor stays the user's.
void test_fuse_word_render() {   // K2_DUMP only: the armed word beside the amps unit
    for (int rot = 0; rot < 2; rot++) {
        world();
        Ui& ui = fresh_ui(rot);
        gd::FuseCfg c;
        c.oc_ma = 3000;
        CHECK_EQ(int(sv().fuse_arm(c, true)), int(gd::Res::Ok));
        const GuardPage* p = open(ui, Menu::Fuse);
        CHECK(p != nullptr);
        go(3000); settle(ui);
        dump("fuse_armed", rot);
        sv().fuse_off();
    }
}

void test_outside_settings() {
    for (int rot = 0; rot < rotations(); rot++) {
        world();
        Ui& ui = fresh_ui(rot);
        const GuardPage* p = open(ui, Menu::ChargeLimit);
        gd::LimitCfg l;
        l.secs = 10;
        CHECK_EQ(int(sv().limit_arm(l, false)), int(gd::Res::Ok));   // the shell's "Time 10s", tail off
        settle(ui);
        dump("limit_outside", rot);
        const std::vector<std::uint16_t> open_page = snap();
        press(ui, Button::Back);
        p = open(ui, Menu::ChargeLimit);
        CHECK(open_page == snap());                                  // what a fresh page shows
        press(ui, Button::Back);
        sv().limit_off();
    }

    world();
    Ui& ui = fresh_ui(0);
    const GuardPage* p = open(ui, Menu::ChargeLimit);
    gd::LimitCfg l;
    l.secs = 10;
    CHECK_EQ(int(sv().limit_arm(l, false)), int(gd::Res::Ok));
    settle(ui);
    sv().limit_off();
    settle(ui);
    press(ui, Button::Ok);                                        // Start: the page arms what it shows
    CHECK_EQ(sv().limiter().cfg().secs, 10);
    CHECK_EQ(sv().limiter().cfg().tail_ma, 0);
    sv().limit_off();
    press(ui, Button::Back);

    world();                                                      // the supply, turned on from outside
    p = open(ui, Menu::Supply);
    CHECK_EQ(int(sv().supply_set(9000, 2000, true)), int(gd::Res::Ok));
    go(3000); settle(ui);
    CHECK_EQ(p->list_state().count, 3);                           // Turn off, Volts, Amps: no stale "Set 5.00V" row
    sv().supply_off();
    go(3000);
    press(ui, Button::Back);

    world();                                                      // ... and while Volts is open: 6 V stays, the amps follow
    p = open(ui, Menu::Supply);
    press(ui, Button::Plus);
    press(ui, Button::Ok); press(ui, Button::Plus);
    CHECK_EQ(int(sv().supply_set(9000, 2000, true)), int(gd::Res::Ok));
    go(3000); settle(ui);
    CHECK(p->editing());
    press(ui, Button::Ok, 2);
    press(ui, Button::Minus);                                     // Set
    press(ui, Button::Ok);
    CHECK_EQ(sv().supply().set_mv(), 6000);
    CHECK_EQ(sv().supply().set_ma(), 2000);
    sv().supply_off();
    go(3000);
    press(ui, Button::Back);

    world();                                                      // the fuse: Over amps open at 3.5 A
    sv().fuse_off();
    p = open(ui, Menu::Fuse);
    press(ui, Button::Plus, 3);
    press(ui, Button::Ok); press(ui, Button::Plus);
    gd::FuseCfg c;
    c.ov_mv = 20000; c.oc_ma = 5000;
    CHECK_EQ(int(sv().fuse_arm(c, false)), int(gd::Res::Ok));
    settle(ui);
    press(ui, Button::Plus);                                      // armed: the key says so, the value stays 3.5 A (checked below)
    sv().fuse_off();
    settle(ui);
    press(ui, Button::Ok, 2);
    press(ui, Button::Minus, 3);
    press(ui, Button::Ok);                                        // Arm
    CHECK_EQ(sv().fuse().cfg().ov_mv, 20000);
    CHECK_EQ(sv().fuse().cfg().oc_ma, 3500);
    const gd::FuseCfg armed = sv().fuse().cfg();
    press(ui, Button::Ok);                                        // Disarm, and 4 A not armed yet
    press(ui, Button::Plus, 3);
    press(ui, Button::Ok); press(ui, Button::Plus); press(ui, Button::Ok, 2);
    CHECK_EQ(int(sv().fuse_arm(armed, false)), int(gd::Res::Ok));   // the same settings armed outside: they are the live ones
    settle(ui);
    sv().fuse_off();
    settle(ui);
    press(ui, Button::Minus, 3);
    press(ui, Button::Ok);
    CHECK_EQ(sv().fuse().cfg().oc_ma, 3500);
    sv().fuse_off();
}

void walk(Ui& ui, const char* name, int rot) {
    char nm[64];
    const GuardPage* p = ui.guard_page(ui.menu());
    for (int i = 0; i < p->list_state().count; i++) {
        std::snprintf(nm, sizeof nm, "%s_%02d", name, i);
        dump(nm, rot);
        press(ui, Button::Ok);                                    // the open value (or the armed action)
        std::snprintf(nm, sizeof nm, "%s_%02d_ok", name, i);
        dump(nm, rot);
        if (p->armed() || p->editing()) press(ui, Button::Back);
        press(ui, Button::Plus);
    }
}

// A fixed level's line names the fuse as the amps limit, whole at the widest volts.
void test_supply_fixed_line() {
    for (const std::uint16_t mv : {std::uint16_t(5000), std::uint16_t(28000), std::uint16_t(48000)})
        for (int rot = 0; rot < rotations(); rot++) {
            world();
            static pd::SourceCaps caps;
            caps = {};
            caps.valid = true;
            caps.num_pdos = 3;
            caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0801912C, 15000};
            caps.pdos[1] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0x0008C1F4, 140000};
            caps.pdos[2] = {pd::PdoType::Fixed, 48000, 48000, 5000, 0x000F01F4, 240000};
            g_f.caps = &caps;
            g_f.cap_mv = 48000;
            sv().poll(g_f);
            Ui& ui = fresh_ui(rot);
            CHECK_EQ(int(sv().supply_set(mv, 1000, true)), int(gd::Res::Ok));
            go(3000);
            const GuardPage* p = open(ui, Menu::Supply);
            char want[40], name[24];
            std::snprintf(want, sizeof want, "Fixed %u.00V. Fuse limits amps", mv / 1000u);
            CHECK(p->status() == want);
            std::snprintf(name, sizeof name, "supply_fixed_%u", mv / 1000u);
            dump(name, rot);
            sv().supply_off();
            go(3000);
        }
}

void test_frames() {
    for (int rot = 0; rot < rotations(); rot++) {
        world();
        Ui& ui = fresh_ui(rot);
        CHECK_EQ(int(sv().supply_set(20000, 3000, true)), int(gd::Res::Ok));
        go(3000);
        g_f.ma = 2950;
        go(60);
        open(ui, Menu::Supply);
        dump("supply_on", rot);
        press(ui, Button::Plus); press(ui, Button::Ok); press(ui, Button::Plus);
        dump("supply_edit", rot);
        press(ui, Button::Back); press(ui, Button::Back);
        go(3000); settle(ui);
        dump("supply_off", rot);
        world();
        gd::FuseCfg c;
        c.ov_mv = 48000; c.uv_mv = 12340; c.oc_ma = 12000; c.op_dw = 2400; c.delay_ms = 10000; c.retries = 5;
        c.flags = gd::kFuseInverse | gd::kFuseResetInline;
        sv().fuse_arm(c, true);
        sv().fuse_off();
        open(ui, Menu::Fuse);
        walk(ui, "fuse", rot);
        world();
        c = {}; c.ov_mv = 4000;
        g_f.mv = 47990; g_f.ma = 11990;
        sv().fuse_arm(c, true);
        go(20);
        open(ui, Menu::Fuse);
        dump("fuse_trip", rot);
        for (const gd::Own own : {gd::Own::InlinePd, gd::Own::Fc}) {   // the longest lines: what the cut could not do
            world();
            g_f.own = own;
            c = {}; c.oc_ma = 3000; c.flags = own == gd::Own::InlinePd ? 0 : gd::kFuseResetInline;
            sv().fuse_arm(c, true);
            go(1000); g_f.ma = 9000; go(12000);
            open(ui, Menu::Fuse);
            dump(own == gd::Own::InlinePd ? "fuse_alarm" : "fuse_fc", rot);
        }
        world();
        gd::LimitCfg l;
        l.mwh = 1000000; l.mah = 1000000; l.secs = 43200; l.tail_ma = 5000; l.start_ma = 10000; l.tail_s = 600; l.flags = gd::kFuseResetInline;
        CHECK_EQ(int(sv().limit_arm(l, true)), int(gd::Res::Ok));
        g_f.mv = 20000; g_f.ma = 11000; go(5000); g_f.ma = 3000; go(5000);
        open(ui, Menu::ChargeLimit);
        dump("limit_on", rot);
        sv().limit_off();
        settle(ui);
        walk(ui, "limit", rot);
    }
}
}  // namespace

int main() {
    CHECK_EQ(kMid.adv, 12);   // the guard page's state word is placed on this advance
    test_supply_keys();
    test_fuse_and_limit_keys();
    test_inline_limit_cut_on_the_page();
    test_supply_fixed_line();
    test_fuse_word_render();
    test_outside_settings();
    test_frames();
    return test_report("test_ui_guard");
}
