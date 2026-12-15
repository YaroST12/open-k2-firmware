// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the remote Settings command's firmware half (src/ui/settings_set.cpp) on the real Ui over the UI stubs: every
// row read and written through the K2 page's own setter and store, bad values, the USB-link transport guard, the busy refusal,
// and an open Settings / USB Link page taking the remote's write.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "test_util.h"
#include "ui_stubs.h"
#include "k2/ui/settings_set.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/core/idle_hw.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/ui/home_cards.hpp"
#include "k2/ui/ui_ring.hpp"

using namespace k2;
using setwire::Id;

namespace {
uint32_t g_now = 1000;
void run(Ui& ui, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 5) { g_now += 5; ui.tick(g_now); }
}
Ui* boot(std::unique_ptr<Ui>& h) {
    g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    h = std::make_unique<Ui>();
    h->init(g_now);
    h->set_rotation(0, g_now);
    run(*h, 20);
    return h.get();
}
uint16_t val(const Ui& ui, Id id) { return settings::read(ui).v[static_cast<std::size_t>(id)]; }
settings::WriteErr put(Ui& ui, Id id, uint16_t v, bool confirm = false, bool vendor = false) {
    return settings::write(ui, id, v, confirm, vendor);
}
// What the stored record really keeps: the stub's Prefs through the littlefs record and back.
uiprefs::Prefs reloaded() {
    const auto r = uiprefs::encode_ext(g_stub.prefs);
    return uiprefs::decode(std::span<const uint8_t>(r.data(), uiprefs::record_len(g_stub.prefs)));
}
void key(Ui& ui, Button b) { ui.on_button(b, ButtonEvent::Short, g_now += 30); run(ui, 40); }
}  // namespace

static void test_reads_every_row() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    g_stub.usb_stored = {.hid = true, .webusb = true};
    usbcfg::current = {.hid = true};
    g_stub.prefs.ct_level = 2; g_stub.prefs.long_back = 4; g_stub.prefs.home_boxes = {5, 6, 9};
    g_stub.idle_wake = true;
    g_stub.smoothing_applied = smoothing::Preset::High;
    uiprefs::legacy_units_shown = false;
    const setwire::Values s = settings::read(ui);
    CHECK_EQ(int(s.usb_now), 1);
    CHECK_EQ(int(s.v[size_t(Id::UsbLink)]), 9);
    CHECK_EQ(int(s.v[size_t(Id::Autorotate)]), 0);
    CHECK_EQ(int(s.v[size_t(Id::Smoothing)]), 3);
    CHECK_EQ(int(s.v[size_t(Id::WakePort)]), 1);
    CHECK_EQ(int(s.v[size_t(Id::TestLevel)]), 2);
    CHECK_EQ(int(s.v[size_t(Id::LegacyUnits)]), 0);
    CHECK_EQ(int(s.v[size_t(Id::SweepRes)]), 0);   // retired: reads 0
    CHECK_EQ(int(s.v[size_t(Id::LongBack)]), 4);
    CHECK_EQ(int(s.v[size_t(Id::HomeBox1)]), 5);
    CHECK_EQ(int(s.v[size_t(Id::HomeBox3)]), 9);
    CHECK_EQ(int(s.v[size_t(Id::Brightness)]), int(idle_hw::config().brightness));
    uiprefs::legacy_units_shown = true;
    usbcfg::current = {.hid = true};
}

static void test_each_row_writes_through_the_page_path_and_persists() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    g_stub.usb_stored = {true};
    CHECK_EQ(int(put(ui, Id::UsbLink, 9)), int(settings::WriteErr::Ok));   // HID + WebUSB: HID stays, no confirm
    CHECK_EQ(g_stub.usb_stored.webusb && g_stub.usb_stored.hid, true);
    CHECK_EQ(int(val(ui, Id::UsbLink)), 9);

    CHECK_EQ(int(put(ui, Id::Autorotate, 3)), int(settings::WriteErr::Ok));   // locked at 180 deg
    run(ui, 50);
    CHECK_EQ(ui.rotation_locked(), true);
    CHECK_EQ(g_stub.prefs.rotation_manual, true);
    CHECK_EQ(int(g_stub.prefs.rotation), 2);
    CHECK_EQ(int(val(ui, Id::Autorotate)), 3);
    CHECK_EQ(int(put(ui, Id::Autorotate, 0)), int(settings::WriteErr::Ok));
    CHECK_EQ(ui.rotation_locked(), false);
    CHECK_EQ(g_stub.prefs.rotation_manual, false);

    CHECK_EQ(int(put(ui, Id::RotateButtons, 1)), int(settings::WriteErr::Ok));
    CHECK_EQ(ui.rotate_buttons(), true);
    CHECK_EQ(reloaded().rotate_buttons, true);

    // The Screenshot row went 2026-12-05 (screenshots always allowed): its id is refused and stores nothing.
    const bool shot_before = reloaded().screenshot;
    CHECK_EQ(int(put(ui, Id::Screenshot, 0)), int(settings::WriteErr::BadArg));
    CHECK_EQ(reloaded().screenshot, shot_before);
    CHECK_EQ(setwire::present(Id::Screenshot), false);

    CHECK_EQ(int(put(ui, Id::Smoothing, 0)), int(settings::WriteErr::Ok));
    CHECK_EQ(g_stub.smoothing_applied == smoothing::Preset::Off, true);
    CHECK_EQ(reloaded().smoothing == smoothing::Preset::Off, true);

    CHECK_EQ(int(put(ui, Id::WakePort, 1)), int(settings::WriteErr::Ok));
    CHECK_EQ(g_stub.idle_wake, true);
    CHECK_EQ(reloaded().idle_wake, true);

    CHECK_EQ(int(put(ui, Id::TestLevel, 2)), int(settings::WriteErr::Ok));   // saved and the next run's level
    CHECK_EQ(int(reloaded().ct_level), 2);
    CHECK_EQ(int(ui.charger_test_selection() >> 28 & 3u), 2);
    CHECK_EQ(int(val(ui, Id::TestLevel)), 2);

    CHECK_EQ(int(put(ui, Id::LegacyUnits, 0)), int(settings::WriteErr::Ok));
    CHECK_EQ(uiprefs::legacy_units_shown, false);
    CHECK_EQ(reloaded().legacy_units, false);
    CHECK_EQ(int(put(ui, Id::LegacyUnits, 1)), int(settings::WriteErr::Ok));
    CHECK_EQ(uiprefs::legacy_units_shown, true);

    CHECK_EQ(setwire::present(Id::SweepRes), false);   // the retired Sweep step: never present, a write is refused
    CHECK_EQ(int(put(ui, Id::SweepRes, 1)), int(settings::WriteErr::BadArg));

    CHECK_EQ(int(put(ui, Id::LongBack, 6)), int(settings::WriteErr::Ok));   // K2, the last of the seven stops
    CHECK_EQ(int(reloaded().long_back), 6);
    CHECK_EQ(int(val(ui, Id::LongBack)), 6);
    CHECK_EQ(int(put(ui, Id::LongBack, 7)), int(settings::WriteErr::BadArg));   // past the ring

    CHECK_EQ(int(put(ui, Id::HomeBox2, 9)), int(settings::WriteErr::Ok));   // box 2 Off, the others kept
    const auto hb = reloaded().home_boxes;
    CHECK_EQ(int(hb[0]), int(uiprefs::kDefaultHomeBoxes[0]));
    CHECK_EQ(int(hb[1]), 9);
    CHECK_EQ(int(hb[2]), int(uiprefs::kDefaultHomeBoxes[2]));

    CHECK_EQ(int(put(ui, Id::Brightness, 40)), int(settings::WriteErr::Ok));
    CHECK_EQ(int(put(ui, Id::DimAfter, 120)), int(settings::WriteErr::Ok));
    CHECK_EQ(int(put(ui, Id::ScreenOff, 1800)), int(settings::WriteErr::Ok));
    CHECK_EQ(int(idle_hw::config().brightness), 40);
    CHECK_EQ(int(idle_hw::config().dim_after_s), 120);
    CHECK_EQ(int(idle_hw::config().off_after_s), 1800);
    CHECK_EQ(int(val(ui, Id::ScreenOff)), 1800);

    // Deep + Spec (Test level 3, user 2026-12-15) replaces Then PD Spec: the old row is never present, a write is refused; the level
    // writes both stored fields, so leaving Deep + Spec clears the bit and a later Deep is plain Deep
    CHECK_EQ(setwire::present(Id::SpecAfter), false);
    CHECK_EQ(setwire::kBuild & setwire::kBuildDeepSpec, setwire::kBuildDeepSpec);   // the reply tells tools the image takes Test level 3
    CHECK_EQ(int(put(ui, Id::SpecAfter, 1)), int(settings::WriteErr::BadArg));
    CHECK_EQ(int(put(ui, Id::TestLevel, 3)), int(settings::WriteErr::Ok));
    CHECK_EQ(int(reloaded().ct_level), 2); CHECK_EQ(reloaded().spec_after, true);
    CHECK_EQ(int(val(ui, Id::TestLevel)), 3);
    CHECK_EQ(int(val(ui, Id::SpecAfter)), 0);
    CHECK_EQ(ui.charger_test_spec_chain(), true);
    CHECK_EQ(int(put(ui, Id::TestLevel, 0)), int(settings::WriteErr::Ok));
    CHECK_EQ(reloaded().spec_after, false);
    CHECK_EQ(int(put(ui, Id::TestLevel, 2)), int(settings::WriteErr::Ok));
    CHECK_EQ(reloaded().spec_after, false); CHECK_EQ(ui.charger_test_spec_chain(), false);
    CHECK_EQ(int(val(ui, Id::TestLevel)), 2);
    // the rows nobody wrote kept their stored values all along
    CHECK_EQ(reloaded().qc_after_pd, false);
}

static void test_bad_values_store_nothing() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    const int prefs = g_stub.prefs_sets, usb = g_stub.usb_sets;
    const struct { Id id; uint16_t v; } bad[] = {
        {Id::TestLevel, 4}, {Id::SweepRes, 1}, {Id::SpecAfter, 1}, {Id::Smoothing, 4}, {Id::Autorotate, 5}, {Id::WakePort, 2}, {Id::LongBack, 9},
        {Id::HomeBox1, 10}, {Id::Brightness, 9}, {Id::Brightness, 101}, {Id::DimAfter, 31}, {Id::ScreenOff, 60},
        {Id::UsbLink, 6}, {Id::UsbLink, 11}, {Id::UsbLink, 16}, {Id::Count, 0}};
    for (const auto& b : bad) CHECK_EQ(int(put(ui, b.id, b.v)), int(settings::WriteErr::BadArg));
    CHECK_EQ(g_stub.prefs_sets, prefs);
    CHECK_EQ(g_stub.usb_sets, usb);
}

// A next-boot mode without the request's own transport needs the confirm flag; the K2's USB Link page has no such guard.
static void test_usb_guard_keeps_the_transport_in_use() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    g_stub.usb_stored = {true};
    const int before = g_stub.usb_sets;
    for (int v : {2, 3, 10, 11})                                                        // the retired drive bit: never stored
        CHECK_EQ(int(put(ui, Id::UsbLink, static_cast<uint16_t>(v), true)), int(settings::WriteErr::BadArg));
    CHECK_EQ(int(put(ui, Id::UsbLink, 0)), int(settings::WriteErr::NeedConfirm));       // off
    CHECK_EQ(int(put(ui, Id::UsbLink, 8)), int(settings::WriteErr::NeedConfirm));       // WebUSB alone has no HID
    CHECK_EQ(g_stub.usb_sets, before);
    CHECK_EQ(g_stub.usb_stored.hid, true);
    CHECK_EQ(int(put(ui, Id::UsbLink, 9)), int(settings::WriteErr::Ok));                // HID + WebUSB keeps HID
    CHECK_EQ(int(put(ui, Id::UsbLink, 8, true)), int(settings::WriteErr::Ok));          // confirmed: stored
    CHECK_EQ(g_stub.usb_stored.hid, false);
    CHECK_EQ(g_stub.usb_stored.webusb, true);
    // over the WebUSB pipe the guard watches the WebUSB function
    CHECK_EQ(int(put(ui, Id::UsbLink, 1, false, true)), int(settings::WriteErr::NeedConfirm));   // HID only drops WebUSB
    CHECK_EQ(int(put(ui, Id::UsbLink, 9, false, true)), int(settings::WriteErr::Ok));            // HID + WebUSB keeps it
    CHECK_EQ(g_stub.usb_stored.webusb, true);
    CHECK_EQ(int(put(ui, Id::UsbLink, 8, false, true)), int(settings::WriteErr::Ok));
}

static void test_flash_refusal_is_reported() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    g_stub.usb_stored = {true};
    g_stub.usb_set_ok = false;
    CHECK_EQ(int(put(ui, Id::UsbLink, 9)), int(settings::WriteErr::Flash));
    CHECK_EQ(int(val(ui, Id::UsbLink)), 1);
}

static void test_open_settings_page_takes_the_remote_write() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    ui.open_place(bench::Place::K2, g_now);
    run(ui, 50);
    CHECK_EQ(ui.page() == Page::Settings, true);
    for (int i = 0; i < SettingsPage::kCtRow; i++) key(ui, Button::Plus);   // USB Link, Autorotate, Rotate buttons, Smoothing, Charger test
    CHECK_EQ(int(ui.context().keep.settings_sel), SettingsPage::kCtRow);
    key(ui, Button::Ok);   // the charger test settings, on Test level
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    const uint8_t epoch = settings::remote_epoch;
    CHECK_EQ(int(put(ui, Id::TestLevel, 2)), int(settings::WriteErr::Ok));   // Deep from the web while the page shows Medium
    CHECK_EQ(settings::remote_epoch != epoch, true);
    run(ui, 50);
    key(ui, Button::Ok);      // opens the value on Deep (what is stored now), not on its stale Medium
    key(ui, Button::Minus);   // Deep -> Medium (Light < Medium < Deep); from a stale Medium it would be Light
    key(ui, Button::Ok);      // closes and stores
    CHECK_EQ(int(g_stub.prefs.ct_level), int(charger_test::Level::Medium));
}

static void test_open_usb_link_page_takes_the_remote_write() {
    std::unique_ptr<Ui> h; Ui& ui = *boot(h);
    g_stub.usb_stored = {true};
    ui.open_place(bench::Place::K2, g_now);
    run(ui, 50);
    while (ui.context().keep.settings_sel > 0) key(ui, Button::Minus);
    key(ui, Button::Ok);   // opens USB Link on its HID row
    CHECK_EQ(ui.menu() == Menu::UsbLink, true);
    CHECK_EQ(int(put(ui, Id::UsbLink, 8, true)), int(settings::WriteErr::Ok));   // WebUSB alone, confirmed
    run(ui, 50);
    key(ui, Button::Ok);   // HID on beside the stored WebUSB: HID + WebUSB, not "HID off" from the stale copy
    CHECK_EQ(g_stub.usb_stored.hid, true);
    CHECK_EQ(g_stub.usb_stored.webusb, true);
}

// K2_DUMP/settings_table.json: the firmware's row table for tests/test_settings_table.py, which checks k2_remote.py and
// k2proto.js against it (key, kind, range, and every value valid() takes for a List or USB row in a full build).
void dump_table() {
    const char* dir = std::getenv("K2_DUMP");
    if (dir == nullptr) return;
    const std::string path = std::string(dir) + "/settings_table.json";
    FILE* f = std::fopen(path.c_str(), "w");
    if (f == nullptr) return;
    static constexpr const char* kKinds[] = {"toggle", "pick", "range", "list", "usb"};
    constexpr std::uint8_t full = setwire::kBuildScreenshot | setwire::kBuildNet | setwire::kBuildWebusb | setwire::kBuildPdSpec;
    std::fputs("[", f);
    for (std::size_t i = 0; i < setwire::kCount; ++i) {
        const auto d = setwire::kDefs[i];
        std::fprintf(f, "%s\n {\"key\": \"%s\", \"kind\": \"%s\", \"min\": %u, \"max\": %u, \"values\": [", i ? "," : "",
                     setwire::kKeys[i], kKinds[static_cast<int>(d.kind)], d.min, d.max);
        bool first = true;
        if (d.kind == setwire::Kind::List || d.kind == setwire::Kind::UsbMode)
            for (unsigned v = d.min; v <= d.max; ++v)
                if (setwire::valid(static_cast<Id>(i), static_cast<std::uint16_t>(v), full)) {
                    std::fprintf(f, "%s%u", first ? "" : ", ", v);
                    first = false;
                }
        std::fputs("], \"names\": [", f);
        // the firmware's own words where a shared name function exists (the Settings tails)
        const unsigned n = d.max + 1U;
        for (unsigned v = 0; v < n; ++v) {
            const char* w = nullptr;
            if (i == static_cast<std::size_t>(Id::LongBack)) w = ring::name(static_cast<ring::Pos>(v));
            else if (i >= static_cast<std::size_t>(Id::HomeBox1) && i <= static_cast<std::size_t>(Id::HomeBox3))
                w = home::box_short_name(static_cast<home::BoxKind>(v));
            if (w == nullptr) break;
            char buf[32];
            const std::string_view u = strpack::unpack(w, buf);
            std::fprintf(f, "%s\"%.*s\"", v ? ", " : "", static_cast<int>(u.size()), u.data());
        }
        std::fputs("]}", f);
    }
    std::fputs("\n]\n", f);
    std::fclose(f);
}

int main() {
    dump_table();
    test_reads_every_row();
    test_each_row_writes_through_the_page_path_and_persists();
    test_bad_values_store_nothing();
    test_usb_guard_keeps_the_transport_in_use();
    test_flash_refusal_is_reported();
    test_open_settings_page_takes_the_remote_write();
    test_open_usb_link_page_takes_the_remote_write();
    return test_report("test_settings_set");
}
