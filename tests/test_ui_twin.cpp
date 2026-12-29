// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > Device twins: the list page through the real Ui over the stub library and the simulated live proof (ui_stubs.cpp:
// the REAL twin::live::Runner behind a charger that answers with g_stub.caps).
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "fake_lcd.h"
#include "k2/core/mcu_heat.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "test_tier.hpp"
#include "test_util.h"
#include "ui_stubs.h"

using namespace k2;

namespace {

uint32_t g_t = 100000;

// The CUKTECH C1 list, plain cable: fixed 5/9/12/15/20 V 3 A, PPS 3.3-11 V 3 A at position 6, 3.3-11 V 3 A at 7 (as in test_twin_live).
void charger_c1() {
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC990323Cu})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
}

void reset() {
    g_stub = StubState();
    stub_twin_reset();
    charger_c1();
}

void add_three() {
    stub_twin_add("Pixel 9", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    stub_twin_add("Laptop", {0x3601912C});
    stub_twin_add("OP15", {0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264});
}

Ui &open_page() {
    static Ui ui;
    g_t += 1000;
    ui.init(g_t);
    ui.tick(g_t);
    ui.goto_page(uint8_t(Page::Lines), g_t + 50);
    ui.push_menu(Menu::Twin, g_t + 100);
    g_t += 150;
    ui.tick(g_t);
    while (ui.painting()) { g_t += 2; ui.tick(g_t); }
    return ui;
}

void step(Ui &ui, uint32_t ms) {
    g_t += ms;
    ui.tick(g_t);
}

void press(Ui &ui, Button b) {
    g_t += 30;
    ui.on_button(b, ButtonEvent::Short, g_t);
}

const char *label(Ui &ui, Button b) {
    static char buf[24];
    label_text(buf, ui.labels().b[int(b)], label_max_chars(b));
    return buf;
}

std::string plain(std::string_view s) {   // packed (K2_P) or plain text as plain bytes
    char b[96];
    return std::string(k2::strpack::unpack(s, b));
}
std::string text_of(Ui &ui, int index) {
    kit::RowSpec s;
    ui.twin_page().peek(index, false, s);
    return plain(s.text);
}
std::string tail_of(Ui &ui, int index) {
    kit::RowSpec s;
    ui.twin_page().peek(index, false, s);
    return plain(s.tail);
}
std::string note_of(Ui &ui, int index) {
    kit::RowSpec s;
    ui.twin_page().peek(index, true, s);
    return plain(s.note);
}
kit::RowSpec spec_of(Ui &ui, int index) {
    kit::RowSpec s;
    ui.twin_page().peek(index, true, s);
    return s;
}
std::string footer_of(Ui &ui) { return std::string(ui.twin_page().footer()); }

// Runs the simulated charger until the run is over (the real runner: dark, attach, request, hold, release).
void run_out(Ui &ui) {
    for (int i = 0; i < 600 && twin_hw::live_running(); i++) step(ui, 25);
    step(ui, 100);                               // the page repaints on its own cadence: one more tick shows the end state
}

kit::RowSpec plain_of(Ui &ui, int index) {
    kit::RowSpec s;
    ui.twin_page().peek(index, false, s);
    return s;
}

// OK on list row `index`: the twin's detail opens with Prove live focused.
void open_twin(Ui &ui, int index) {
    for (int i = 0; i < index; i++) press(ui, Button::Plus);
    press(ui, Button::Ok);
    step(ui, 50);
    while (ui.painting()) step(ui, 2);
}

// The source's list once the K2's own vendor chain ran (no AVS), and the list it replaced, in the sink's record.
void charger_after_chain() {
    static const uint32_t after[] = {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC940323Cu, 0xC9902D37u};
    static const uint32_t before[] = {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xE004B12Cu, 0xC8DC323Cu, 0xC1A42D3Cu};
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : after) g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    g_stub.xm = {};
    for (uint32_t w : before) g_stub.xm.opened[g_stub.xm.n_opened++] = w;
    g_stub.xm.relisted = true;   // whatever the chain's outcome (test_pd_sink_xiaomi drives the sink to this record)
}

// A device that never speaks the vendor's SVID is offered the list from before the chain: the prediction and the proof
// read it, not what the chain got the K2.
void test_prediction_reads_the_list_before_the_vendor_chain() {
    const auto setup = [](bool declares) {
        reset();
        stub_twin_add("Phone", {0x3601912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC0DC213Cu, 0xE004B12Cu});
        twin::Twin &tw = g_stub.twins.back().second;
        tw.pref = twin::KindPref::Avs;
        tw.rdo = 0x2004B028u;                    // it asked AVS 15 V 2 A
        tw.rdo_pdo = 0xE004B12Cu;
        if (declares) { tw.decl.n_svids = 1; tw.decl.svids[0] = 0x2717; }
        charger_after_chain();
    };
    setup(false);
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "asked 30W, device max");
    open_twin(ui, 0);
    press(ui, Button::Ok);
    CHECK_STR(footer_of(ui).c_str(), "Asks for AVS up to 15V");
    press(ui, Button::Ok);
    run_out(ui);
    CHECK_STR(note_of(ui, 1).c_str(), "proved 30W");
    // A twin that does declare it runs the chain itself: it is offered the list in hand.
    setup(true);
    Ui &ui2 = open_page();
    CHECK_STR(note_of(ui2, 0).c_str(), "PPS up to 33 of 60W, charger");
    g_stub.xm = {};
}

void test_rows_and_footer() {
    reset();
    add_three();
    Ui &ui = open_page();
    CHECK_EQ(ui.menu() == Menu::Twin, 1);
    CHECK_EQ(ui.twin_page().list_state().count, 4);   // three twins and "Learn from device"
    CHECK_STR(text_of(ui, 0).c_str(), "Pixel 9");
    CHECK_STR(tail_of(ui, 0).c_str(), "");           // no tail: the name runs to the scroll lane
    kit::RowSpec s = plain_of(ui, 0);                 // full power: green filled dot
    CHECK_EQ(int(s.marker), int(kit::Marker::Icon));
    CHECK_EQ(int(s.icon), int(Icon::Full));
    CHECK_EQ(int(s.marker_color), int(kOk));
    s = plain_of(ui, 1);                              // the laptop takes all 15 W at 5 V, the device the limit: green (user 2026-12-05)
    CHECK_EQ(int(s.marker), int(kit::Marker::Icon));
    CHECK_EQ(int(s.icon), int(Icon::Full));
    CHECK_EQ(int(s.marker_color), int(kOk));
    s = plain_of(ui, 2);                              // OP15, held back by the cable: amber diamond
    CHECK_EQ(int(s.marker), int(kit::Marker::Icon));
    CHECK_EQ(int(s.icon), int(Icon::Partial));
    CHECK_EQ(int(s.marker_color), int(kCaution));
    CHECK_STR(note_of(ui, 0).c_str(), "PPS up to 33W, device max");   // a PPS range, said as one: the ceiling, no operating point
    CHECK_STR(note_of(ui, 1).c_str(), "5V only, device");
    // the OP15 lists 5 / 9 / 12 V 3 A and PPS 5-11 V 5 A: PPS beats the 12 V level (rule 4), 33 W of the 55 W it wants
    CHECK_STR(note_of(ui, 2).c_str(), "PPS up to 33 of 55W, cable");
    CHECK_STR(text_of(ui, 3).c_str(), "Learn from device");
    CHECK_STR(footer_of(ui).c_str(), "PD 20V 3A: 1 of 3 full");
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_STR(label(ui, Button::Back), "Back");
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    CHECK_EQ(ui.twin_page().cursor(), 3);
    CHECK_STR(label(ui, Button::Ok), "Learn");
    press(ui, Button::Plus);                     // clamped on the last row
    CHECK_EQ(ui.twin_page().cursor(), 3);
    press(ui, Button::Minus);
    CHECK_EQ(ui.twin_page().cursor(), 2);
}

// A twin made from a sniffed Request alone (no sink PDOs): the note says what it asked for, never "gets" (the figure is the
// contract's power, not what the device draws). The detail opens and paints with "wants" unknown.
void test_request_only_twin_says_asked() {
    reset();
    twin::Twin t;
    const char name[] = "Canon";
    for (std::size_t i = 0; name[i] != 0; i++) t.name[i] = name[i];
    t.rdo = 4u << 28 | (3000u / 10) << 10 | 3000u / 10;   // PDO 4, 3 A
    t.rdo_pdo = 0x0004B12Cu;                              // 15 V 3 A
    g_stub.twins.emplace_back(uint8_t(1), t);
    g_stub.twin_gen++;
    Ui &ui = open_page();
    charger_c1();   // the previous case's detach clears the list on the first tick: the charger offers again
    step(ui, 100);
    CHECK_STR(note_of(ui, 0).c_str(), "asked 45W, device max");
    open_twin(ui, 0);
    step(ui, 1200);   // the body paints; the live draw is sampled once a second
    CHECK_EQ(int(ui.twin_page().in_detail()), 1);
}

void test_no_charger_and_empty() {
    reset();
    add_three();
    g_stub.caps.valid = false;
    Ui &ui = open_page();
    CHECK_STR(footer_of(ui).c_str(), "No charger. No predictions");
    CHECK_EQ(int(plain_of(ui, 0).marker), int(kit::Marker::None));   // nothing to predict: no marker
    CHECK_STR(note_of(ui, 0).c_str(), "no charger to predict from");
    // the detail with no charger: dim words, never "--" (user decision 2.9/2.10)
    open_twin(ui, 0);
    CHECK_STR(std::string(ui.twin_page().info_left(0)).c_str(), "none");
    CHECK_STR(std::string(ui.twin_page().empty_word(1)).c_str(), "none");
    CHECK_STR(plain(ui.twin_page().empty_word(3)).c_str(), "no charger");
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(ui.twin_page().info_left(i).find("--") == std::string_view::npos, true);
        CHECK_EQ(ui.twin_page().info_right(i).find("--") == std::string_view::npos, true);
    }
    press(ui, Button::Back);

    reset();                                     // no twin at all: only the Learn row
    Ui &ui2 = open_page();
    CHECK_EQ(ui2.twin_page().list_state().count, 1);
    CHECK_STR(footer_of(ui2).c_str(), "No twin yet. Learn one");
    CHECK_STR(label(ui2, Button::Ok), "Learn");
}

void test_repredict_on_new_charger() {
    reset();
    add_three();
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "PPS up to 33W, device max");
    g_stub.caps = {};                            // another charger: 5 V and 9 V, 3 A
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu}) g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    step(ui, 100);
    CHECK_STR(note_of(ui, 0).c_str(), "gets 27 of 33W, charger");
    CHECK_STR(footer_of(ui).c_str(), "PD 9V 3A: 0 of 3 full");
    g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(0xC1A42164u);   // a PPS 3.3-21V 5A: the most power there
    step(ui, 100);
    CHECK_EQ(footer_of(ui).rfind("PPS 21V 5A:", 0) == 0, true);
}

void test_detail_opens_and_closes() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 2);                            // OP15
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActProve);   // opens on Prove live, Details above it
    CHECK_STR(text_of(ui, 0).c_str(), "Details");
    CHECK_EQ(plain_of(ui, 0).chevron ? 1 : 0, 1);
    CHECK_STR(text_of(ui, 1).c_str(), "Prove live");
    CHECK_STR(text_of(ui, 2).c_str(), "Compat");
    CHECK_STR(text_of(ui, 3).c_str(), "Re-learn from device");
    CHECK_STR(text_of(ui, 4).c_str(), "Delete twin");
    CHECK_STR(note_of(ui, 1).c_str(), "asks for PPS up to 11V 3A");   // OP15 on a 3 A PPS charger: PPS, not the 12 V level
    CHECK_STR(label(ui, Button::Ok), "Run");
    CHECK_STR(footer_of(ui).c_str(), "Basis: its sink caps");
    press(ui, Button::Plus);
    CHECK_STR(label(ui, Button::Ok), "Open");
    press(ui, Button::Plus);
    CHECK_STR(label(ui, Button::Ok), "Learn");
    CHECK_EQ(ui.twin_page().first_line(), 2);   // the KvTable body (8 rows of 20 px, 2026-12-15): Source and Gets scroll off
    press(ui, Button::Plus);
    CHECK_STR(label(ui, Button::Ok), "Delete");
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActDelete);
    // Five actions do not fit under the whole body: 160 px of KvTable rows + 5 rows + the note room is 304 px of 238, so four
    // lines scroll off while Delete has the focus (two from Re-learn on).
    CHECK_EQ(ui.twin_page().first_line(), 4);
    press(ui, Button::Plus);                     // clamped
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActDelete);
    for (int i = 0; i < 4; i++) press(ui, Button::Minus);
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActDetails);
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_STR(note_of(ui, 0).c_str(), "");                    // a drill-in: no explainer note
    press(ui, Button::Back);                     // back to the list, on the same twin
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 0);
    CHECK_EQ(ui.menu() == Menu::Twin, 1);
    CHECK_EQ(ui.twin_page().cursor(), 2);
}

// The Source column lists the charger's fixed voltages, like the device column; it never shows a max current that only one level
// carries (an Apple brick with 5 V 3 A ... 20 V 1.5 A once read "5-20V 3A", which looks like a PPS range).
void apple_charger() {
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0004B0C8u, 0x00064096u})   // 5 V 3 A, 9 V 3 A, 15 V 2 A, 20 V 1.5 A
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
}

// Details: OK on the row opens the read-only page (every sink PDO, the Request, USB), PLUS / MINUS scroll it, BACK returns to the
// detail with Details still focused.
void test_details_page() {
    reset();
    stub_twin_add("Device 65W", {0x0001912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u});
    g_stub.twins.back().second.rdo = (4u << 28) | (325u << 10) | 325u;
    g_stub.twins.back().second.rdo_pdo = (400u << 10) | 325u;
    g_stub.twin_gen++;
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
    CHECK_STR(text_of(ui, 0).c_str(), "Device 65W");
    std::string all;
    for (int i = 0; i < ui.twin_page().list_state().count; i++) all += tail_of(ui, i) + ";";   // keys are packed (K2_P): tails only
    CHECK_EQ(all.find(";20V 3.25A;20V 3.25A;") != std::string::npos, true);   // Asked, Against (no PDO position: the shell's)
    CHECK_EQ(all.find("4, Fixed") == std::string::npos, true);
    CHECK_EQ(all.find("5V 3A") == std::string::npos, true);   // the sink PDOs are the grid's: "PD 5V/3A", "Var 5-20V/3.2A"
    CHECK_EQ(ui.twin_page().details_grid(), 2);
    CHECK_EQ(ui.twin_page().details_grid_view().visible(), 2);   // both grid lines on screen, the rows under them
    CHECK_STR(label(ui, Button::Ok), "");
    const int max = ui.twin_page().details_max();
    CHECK_EQ(max >= 2, true);   // at least the two grid lines scroll off
    for (int i = 0; i < max + 2; i++) press(ui, Button::Plus);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().details_first(), max);      // clamped at the last row
    CHECK_EQ(ui.twin_page().list_state().offset, max - 2);   // past the grid the rows own the body
    for (int i = 0; i < max; i++) press(ui, Button::Minus);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().details_first(), 0);
    CHECK_EQ(ui.twin_page().list_state().offset, 0);
    press(ui, Button::Back);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 0);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActDetails);
    press(ui, Button::Back);
}

// The Baseus bank learned alone (HW 2026-11-30): its SKEDB PDPs show as the Sink tab's PDP row on Details (information only;
// the name and wants follow the sink PDOs). K2_DUMP: the detail and Details in every rotation.
void settle_ui(Ui &ui);

// The Details grid names its kinds as text (no kit badge outside the visual areas, 2026-12-04); portrait and landscape.
void test_details_kind_badges() {
    reset();
    stub_twin_add("Phone PPS", {0x0001912Cu, 0x0002D12Cu, 0xC1A42164u});   // 5 V 3 A, 9 V 3 A, PPS 3.3-21 V 5 A
    g_stub.twin_gen++;
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
    for (int r = 0; r < 2; r++) {
        ui.set_rotation(static_cast<uint8_t>(r), g_t);
        settle_ui(ui);
        int n[5] = {};
        for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++)
            for (int k = 1; k < 5; k++) n[k] += g_panel[i] == kit::kKindFill[k];
        CHECK_EQ(n[1] + n[2] + n[3] + n[4], 0);   // no kind fill anywhere
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_twin_details_grid_rot%d.panel", dir, r);
            if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
        }
    }
    ui.set_rotation(0, g_t);
    settle_ui(ui);
    press(ui, Button::Back);
}

void test_details_bank_pdp() {
    reset();
    stub_twin_add("Device 15W", {0x1A01912Cu});
    twin::Twin &b = g_stub.twins.back().second;
    b.method = twin::Method::Alone;
    b.sink_ext_len = 24;
    b.sink_ext[18] = 5; b.sink_ext[19] = 100; b.sink_ext[20] = 100;
    g_stub.twin_gen++;
    Ui &ui = open_page();
    open_twin(ui, 0);
    step(ui, 50);
    auto dump = [&](const char *what, int rot) {
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_twin_bank_%s_rot%d.panel", dir, what, rot);
            if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
        }
    };
    settle_ui(ui);
    dump("detail", 0);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    step(ui, 50);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
    std::string all;
    for (int i = 0; i < ui.twin_page().list_state().count; i++) all += tail_of(ui, i) + ";";
    CHECK_EQ(all.find(";more than 5V;SPR 100W;") != std::string::npos, true);   // Needs, then PDP
    for (int r = 0; r < rotations(); r++) {
        ui.set_rotation(static_cast<uint8_t>(r), g_t);
        settle_ui(ui);
        for (int i = 0; i < 8; i++) { press(ui, Button::Plus); settle_ui(ui); }
        dump("details", r);
    }
    ui.set_rotation(0, g_t);
    settle_ui(ui);
    press(ui, Button::Back);
    press(ui, Button::Back);
}

// A device's Details page is a results grid: the "K2 is hot" line stays off it and comes back after.
void test_details_no_heat_line() {
    reset();
    stub_twin_add("Device 15W", {0x1A01912Cu});
    g_stub.twin_gen++;
    mcuheat::monitor = {};
    Ui &ui = open_page();
    open_twin(ui, 0);
    mcuheat::monitor.inject(800);
    for (int i = 0; i < 8; i++) step(ui, 1000);
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning) ? 1 : 0, 1);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    for (int i = 0; i < 40; i++) step(ui, 100);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning) ? 1 : 0, 0);
    press(ui, Button::Back);
    for (int i = 0; i < 40; i++) step(ui, 100);
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning) ? 1 : 0, 1);
    mcuheat::monitor = {};
    step(ui, 50);
    press(ui, Button::Back);
}

// The device column shows a variable (or battery) sink PDO in the range row, like PPS: "5V" then "var 5-20V 3.2A".
void test_device_column_shows_variable() {
    reset();
    stub_twin_add("Device 65W", {0x0001912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u});
    Ui &ui = open_page();
    open_twin(ui, 0);
    CHECK_STR(std::string(ui.twin_page().info_right(0)).c_str(), "5V");
    CHECK_STR(std::string(ui.twin_page().info_right(1)).c_str(), "var 5-20V 3.2A");
    CHECK_STR(std::string(ui.twin_page().info_left(1)).c_str(), "PPS 5-20V 3A");
    press(ui, Button::Back);
}

// A dual-role phone alone powering the K2 (5 V 0.9 A, DRP + USB comms): no prediction, the no-charger state everywhere; a
// charger's list still predicts.
void phone_source() {
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(0x3601905Au);
}

// The page predicts from the charger's list: while it shows one it keeps the contract (the driver drops a contract nobody uses
// after 30 s, and the list and the prediction with it).
void test_twin_page_keeps_the_contract_it_predicts_from() {
    for (const bool charger : {true, false}) {
        reset();
        stub_twin_add("Device 65W", {0x0001912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u});
        if (!charger) g_stub.caps = {};
        Ui &ui = open_page();
        const unsigned before = g_stub.in_use_calls;
        ui.tick(100000);
        ui.tick(100100);
        CHECK_EQ(g_stub.in_use_calls != before, charger);
        const unsigned listed = g_stub.in_use_calls;
        open_twin(ui, 0);
        ui.tick(100200);
        CHECK_EQ(g_stub.in_use_calls != listed, charger);   // the opened twin too
    }
}

void test_device_source_predicts_nothing() {
    reset();
    stub_twin_add("Device 65W", {0x0001912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u});
    twin::Outcome o;
    twin::Twin t;
    t.pdos[t.num_pdos++] = 0x0001912Cu;
    CHECK_EQ(twin_hw::predict(t, o) ? 1 : 0, 1);   // the C1 charger predicts
    phone_source();
    CHECK_EQ(twin_hw::predict(t, o) ? 1 : 0, 0);
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "no charger. Device is source");
    open_twin(ui, 0);
    CHECK_STR(std::string(ui.twin_page().info_left(0)).c_str(), "none");
    CHECK_EQ(int(plain_of(ui, 1).text_color), int(kDim));   // Prove live dim
    press(ui, Button::Back);
}

void test_learn_reads_a_device_source() {
    reset();
    phone_source();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    Ui &ui = open_page();
    g_stub.ident.state = pd::IdState::Running;
    press(ui, Button::Ok);                          // the Learn row (no twins)
    CHECK_EQ(g_stub.identifies, 1);
    CHECK_EQ(ui.twin_page().reading() ? 1 : 0, 1);

    reset();                                        // a charger is never read as a device
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    Ui &ui2 = open_page();
    press(ui2, Button::Ok);
    CHECK_EQ(g_stub.identifies, 0);
    CHECK_EQ(ui2.twin_page().reading() ? 1 : 0, 0);
}

void test_source_column_lists_fixed_levels() {
    reset();
    add_three();
    apple_charger();
    Ui &ui = open_page();
    open_twin(ui, 0);                            // Pixel 9: 5 V, 9 V, PPS
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
    CHECK_STR(std::string(ui.twin_page().info_left(0)).c_str(), "5 9 15 20V");
    press(ui, Button::Back);
    // Too many levels for the column: a span with the best power, never a current.
    reset();
    add_three();
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 3;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x0006412Cu, 0x0008C12Cu, 0x000B412Cu, 0x000F012Cu})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);   // 5 9 12 15 20 28 36 48 V, 3 A each
    Ui &ui2 = open_page();
    open_twin(ui2, 0);
    CHECK_STR(std::string(ui2.twin_page().info_left(0)).c_str(), "5-48V 144W");
    press(ui2, Button::Back);
    // One level: the level and its current.
    reset();
    add_three();
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(0x0A01912Cu);
    Ui &ui3 = open_page();
    open_twin(ui3, 0);
    CHECK_STR(std::string(ui3.twin_page().info_left(0)).c_str(), "5V 3A");
}

void test_arm_confirm_run() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);                       // first press arms, starts nothing
    CHECK_EQ(g_stub.twin_starts, 0);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 1);
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    CHECK_STR(footer_of(ui).c_str(), "Asks for PPS up to 11V");
    press(ui, Button::Ok);                       // second press starts, confirmed
    CHECK_EQ(g_stub.twin_starts, 1);
    CHECK_EQ(g_stub.twin_start_confirmed ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.twin_start_seqs.size()), 1);
    CHECK_EQ(int(g_stub.twin_start_seqs[0]), 1);
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 1);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);
    CHECK_STR(label(ui, Button::Back), "Stop");
    CHECK_STR(label(ui, Button::Ok), "");
    CHECK_STR(footer_of(ui).c_str(), "Live proof running");
    run_out(ui);
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 0);
    kit::RowSpec s = spec_of(ui, 1);
    CHECK_EQ(int(s.marker), int(kit::Marker::Verdict));
    CHECK_EQ(int(s.state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 1).c_str(), "proved 33W");
    CHECK_STR(label(ui, Button::Back), "Back");
    CHECK_STR(label(ui, Button::Ok), "Run");
    press(ui, Button::Back);                     // the list wears the verdict too
    CHECK_EQ(int(spec_of(ui, 0).state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 0).c_str(), "proved 33W");
    CHECK_STR(footer_of(ui).c_str(), "1 of 1 proved");
}

std::string g_drawn;
bool drew(Ui &ui, const char *s) {   // the page painted whole holds this text
    g_drawn.clear();
    trunc::set_text_hook([](const Font *, std::string_view text, int, int, int, int, int, int, int, bool, unsigned) {
        g_drawn += text;
        g_drawn += '\n';
    });
    ui.repaint(g_t);
    for (int i = 0; i < 40; i++) step(ui, 10);
    trunc::set_text_hook(nullptr);
    return g_drawn.find(s) != std::string::npos;
}

void list_of(pd::SourceCaps &c, std::initializer_list<uint32_t> words) {
    c = {};
    c.valid = true;
    c.spec_rev = 2;
    for (uint32_t w : words) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
}

// A twin that asked AVS 15 V 2 A, on the UGREEN 65W (hardware 2026-12-23): each attach lists six PDOs, the AVS one follows ~0.4 s later.
constexpr uint32_t kAvs = 0xE0000000u | (300u << 10) | 300u;
void ugreen(bool sink_pdos) {
    reset();
    if (sink_pdos) stub_twin_add("Phone", {0x3601912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC0DC213Cu, 0xE004B12Cu});
    else {
        twin::Twin t;
        t.name[0] = 'S';
        g_stub.twins.emplace_back(uint8_t(1), t);
        g_stub.twin_gen++;
    }
    twin::Twin &tw = g_stub.twins.back().second;
    tw.pref = twin::KindPref::Avs;
    tw.rdo = 0x2004B028u;
    tw.rdo_pdo = 0xE004B12Cu;
    list_of(g_stub.twin_attach_caps, {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC9A4323Cu});
    list_of(g_stub.caps, {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC9A4323Cu, kAvs});
}
void relist() { list_of(g_stub.caps, {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC9A4323Cu, kAvs}); }

// The run ends on the tick the source's claim is back, which moves the prediction stamp too: the verdict stays. So it does when the
// charger adds an offer on the same attach; another charger (a new attach, another list) takes it off.
void test_result_stays_until_another_charger() {
    reset();
    add_three();
    g_stub.twin_claim_w = 65;
    Ui &ui = open_page();
    open_twin(ui, 0);
    CHECK_EQ(drew(ui, "Proved") ? 1 : 0, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    CHECK_EQ(int(g_stub.twin_claim_w), 65);
    CHECK_EQ(int(spec_of(ui, 1).state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 1).c_str(), "proved 33W");
    CHECK_EQ(drew(ui, "Proved") ? 1 : 0, 1);
    g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(kAvs);
    step(ui, 100);
    CHECK_STR(note_of(ui, 1).c_str(), "proved 33W");
    press(ui, Button::Back);
    CHECK_EQ(int(spec_of(ui, 0).state), int(kit::Verdict::Pass));
    CHECK_STR(footer_of(ui).c_str(), "1 of 1 proved");
    g_stub.session++;
    g_stub.caps = {};
    step(ui, 100);
    g_stub.session++;
    charger_c1();
    step(ui, 100);
    CHECK_EQ(int(spec_of(ui, 0).marker), int(kit::Marker::Icon));
    CHECK_STR(note_of(ui, 0).c_str(), "PPS up to 33W, device max");
}

// Pixels of the bottom pill's rows that a capture shows otherwise than the panel does.
uint16_t g_cap[240 * 240];
int pill_lost_in_capture(Ui &ui) {
    static unsigned x0, x1, x, y;
    static const lcd::Sink sink{[](uint16_t a, uint16_t b, uint16_t c, uint16_t) { x0 = x = a; y = b; x1 = c; },
                                [](const uint16_t *px, uint32_t n) { for (; n; n--) { g_cap[y * 240 + x] = *px++; if (++x > x1) x = x0, y++; } },
                                [](uint16_t c, uint32_t n) { for (; n; n--) { g_cap[y * 240 + x] = c; if (++x > x1) x = x0, y++; } }};
    lcd::set_sink(&sink);
    ui.render_for_capture(g_t);
    lcd::set_sink(nullptr);
    const int top = ui.rotation() & 1 ? 206 : 220;
    int n = 0;
    for (int i = top * 240; i < (top + 16) * 240; i++) n += g_cap[i] != g_panel[i];
    return n;
}

// Prove live from the list to the verdict: no single pass paints the page whole. Each phase (armed, running, ended) lays its lines and
// its box out over the passes the frame budget gives.
void test_prove_passes_are_bounded() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        reset();
        add_three();
        Ui &ui = open_page();
        ui.set_rotation(rot, g_t);
        for (int i = 0; i < 40; i++) step(ui, 10);
        open_twin(ui, 0);
        int over = 0;
        const auto pass = [&](const char *what, auto &&f) {
            const unsigned px0 = g_lcd_pixels;
            f();
            const unsigned px = g_lcd_pixels - px0;
            constexpr unsigned cap = 20000;   // the armed cell alone fills 12288
            if (px > cap) std::printf("rot %u %s t=%u: %u px asked in one pass, at most %u\n", rot, what, g_t, px, cap);
            over += px > cap;
        };
        const auto settle = [&](const char *what, int ms) { for (int t = 0; t < ms; t += 5) pass(what, [&] { step(ui, 5); }); };
        pass("arm", [&] { press(ui, Button::Ok); });
        settle("armed", 300);
        CHECK_EQ(pill_lost_in_capture(ui), 0);
        pass("start", [&] { press(ui, Button::Ok); });
        for (int i = 0; i < 3000 && twin_hw::live_running(); i++) pass("run", [&] { step(ui, 5); });
        settle("ended", 4000);
        CHECK_EQ(over, 0);
        ui.set_rotation(0, g_t);
    }
}

// The page is not the owner of that fact: the charger is swapped while another page is up. The runner's slots ("twin result") go too.
void test_result_does_not_follow_to_another_charger() {
    reset();
    stub_twin_add("Pixel 9", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    Ui &ui = open_page();
    const auto away = [&] { ui.goto_page(uint8_t(Page::Home), g_t + 10); step(ui, 50); };
    const auto back = [&] { ui.goto_page(uint8_t(Page::Lines), g_t + 10); ui.push_menu(Menu::Twin, g_t + 20); step(ui, 50); step(ui, 50); };
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    away();
    back();   // the same attach: the result is still about this charger
    CHECK_EQ(int(spec_of(ui, 0).state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 0).c_str(), "proved 33W");
    CHECK_STR(footer_of(ui).c_str(), "1 of 1 proved");
    away();
    g_stub.session++;
    g_stub.caps = {};
    step(ui, 100);
    g_stub.session++;
    list_of(g_stub.caps, {0x0A01912Cu, 0x0002D12Cu});   // 5 V and 9 V, 3 A
    step(ui, 100);
    CHECK_EQ(int(twin_hw::live().slot(1).verdict), int(twin::live::Verdict::None));
    back();
    CHECK_EQ(int(spec_of(ui, 0).marker), int(kit::Marker::Icon));
    CHECK_STR(note_of(ui, 0).c_str(), "gets 27 of 33W, charger");
    CHECK_STR(footer_of(ui).c_str(), "PD 9V 3A: 0 of 1 full");
    open_twin(ui, 0);
    CHECK_EQ(drew(ui, "Proved") ? 1 : 0, 0);
}

// The run asked PPS 11 V 3 A (no AVS level listed yet), the prediction on the longer list says AVS 15 V 2 A: the result is what was granted.
void test_proved_says_what_was_granted() {
    ugreen(true);
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "asked 30W, device max");
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    relist();
    step(ui, 100);
    CHECK_EQ(int(spec_of(ui, 1).state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 1).c_str(), "proved 33W");
    CHECK_EQ(drew(ui, "Proved") ? 1 : 0, 1);
    CHECK_EQ(g_drawn.find("33W") != std::string::npos ? 1 : 0, 1);
    CHECK_EQ(g_drawn.find("30W") == std::string::npos ? 1 : 0, 1);
}

void test_skipped_says_so() {
    ugreen(false);
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "asked 30W, device max");
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    for (int i = 0; i < 2; i++) {   // on the short list, then on the longer one
        CHECK_EQ(int(spec_of(ui, 1).marker), int(kit::Marker::Verdict));
        CHECK_EQ(int(spec_of(ui, 1).state), int(kit::Verdict::Skip));
        CHECK_STR(note_of(ui, 1).c_str(), "skipped, nothing usable");
        CHECK_EQ(drew(ui, "Proved") ? 1 : 0, 0);
        relist();
        step(ui, 100);
    }
    press(ui, Button::Back);
    CHECK_EQ(int(spec_of(ui, 0).state), int(kit::Verdict::Skip));
    CHECK_STR(note_of(ui, 0).c_str(), "skipped, nothing usable");
}

void test_reject_is_a_fail() {
    reset();
    add_three();
    g_stub.twin_reject = true;                   // the charger refuses the Request the twin chose
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    CHECK_EQ(int(spec_of(ui, 1).state), int(kit::Verdict::Fail));
    CHECK_STR(note_of(ui, 1).c_str(), "charger refused 11V");
    press(ui, Button::Back);
    CHECK_STR(footer_of(ui).c_str(), "0 of 1 proved");
}

void test_arm_expires_and_moves() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 1);
    press(ui, Button::Plus);                     // a cursor move disarms
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);
    press(ui, Button::Minus);
    press(ui, Button::Ok);                       // armed again
    step(ui, Ui::kConfirmWindowMs + 100);        // the window runs out
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);
    press(ui, Button::Ok);                       // so this press only arms
    CHECK_EQ(g_stub.twin_starts, 0);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 1);
    press(ui, Button::Back);                     // BACK disarms and stays on the detail
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
}

void test_refusals() {
    struct Case { twin::live::Refusal r; const char *footer; } cases[] = {
        {twin::live::Refusal::Busy, "Tool or test running"},
        {twin::live::Refusal::Inline, "Load attached. Unplug it"},
        {twin::live::Refusal::NoMonitor, "Power monitor not ready"},
        {twin::live::Refusal::NoSource, "No charger to run against"},
    };
    for (const Case &c : cases) {
        reset();
        add_three();
        g_stub.twin_refusal = c.r;
        Ui &ui = open_page();
        open_twin(ui, 0);
        press(ui, Button::Ok);
        CHECK_STR(footer_of(ui).c_str(), c.footer);
        CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);   // nothing to confirm
        CHECK_EQ(g_stub.twin_starts, 0);
    }
}

void test_back_stops_the_run() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    step(ui, 150);
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 1);
    press(ui, Button::Back);                     // BACK ends the run and stays on the page
    CHECK_EQ(g_stub.twin_cancels, 1);
    CHECK_EQ(ui.menu() == Menu::Twin, 1);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
    run_out(ui);                                 // the runner puts 5 V back, then it is over
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 0);
    press(ui, Button::Back);                     // idle: BACK goes to the list,
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 0);
    press(ui, Button::Back);                     // then leaves the page: out to the Link ring page
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
}

void test_leaving_cancels_own_run() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    step(ui, 150);
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 1);
    ui.goto_page(uint8_t(Page::Home), g_t + 10);  // paged away while it runs
    CHECK_EQ(g_stub.twin_cancels, 1);
}

void test_delete_confirm() {
    reset();
    add_three();
    Ui &ui = open_page();
    open_twin(ui, 1);                            // Laptop
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    press(ui, Button::Ok);                       // arms, deletes nothing
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.twins.size()), 3);
    CHECK_STR(footer_of(ui).c_str(), "Deletes this twin");
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    press(ui, Button::Ok);
    CHECK_EQ(int(g_stub.twins.size()), 2);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 0);
    CHECK_STR(footer_of(ui).c_str(), "Twin deleted");
    CHECK_EQ(ui.twin_page().list_state().count, 3);
    CHECK_STR(text_of(ui, 1).c_str(), "OP15");
}

// A new twin takes the lowest free number: the verdict of the deleted twin that had it is not the new one's.
void test_new_twin_has_no_verdict() {
    reset();
    stub_twin_add("Pixel 9", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    Ui &ui = open_page();
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run_out(ui);
    CHECK_EQ(int(twin_hw::live().slot(1).verdict), int(twin::live::Verdict::Granted));
    CHECK_EQ(int(storage::twin_remove(1)), int(twin::Err::Ok));
    step(ui, 100);
    CHECK_EQ(int(twin_hw::live().slot(1).verdict), int(twin::live::Verdict::None));
    twin::Twin t;
    t.name[0] = 'N';
    t.pdos[t.num_pdos++] = 0x3601912Cu;
    CHECK_EQ(int(storage::twin_save(t).seq), 1);
    step(ui, 100);
    CHECK_STR(text_of(ui, 0).c_str(), "N");
    CHECK_EQ(int(spec_of(ui, 0).marker), int(kit::Marker::Icon));
    CHECK_STR(note_of(ui, 0).c_str(), "5V only, device");
}

// Learn and Re-learn say the setup a learn needs; a dual-role device learned alone (a power bank) is told to learn inline.
void test_learn_inline_hint() {
    reset();
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "Best inline: K2 on a charger");
    auto dump = [](const char *what) {
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_twin_learn_%s.panel", dir, what);
            if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
        }
    };
    settle_ui(ui);
    dump("list");
    twin::Twin t;
    const char name[] = "BANK";
    for (std::size_t i = 0; i + 1 < sizeof name; i++) t.name[i] = name[i];
    t.pdos[t.num_pdos++] = 0x1A01912Cu;
    t.method = twin::Method::Alone;
    g_stub.twin_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_learned.twin = t;
    g_stub.ident.dual_role = pd::kIdDrpToggle;
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_learns, 1);
    CHECK_STR(footer_of(ui).c_str(), "Saved. Best done inline");
    step(ui, 5);
    dump("toast");
    g_stub.ident.dual_role = 0;   // not dual-role: the plain toast
    g_stub.twin_learned.twin.pdos[0] = 0x0A01912Cu;
    open_twin(ui, 0);
    CHECK_STR(note_of(ui, TwinPage::kActLearn).c_str(), "Best inline: K2 on a charger");
    CHECK_STR(note_of(ui, TwinPage::kActDelete).c_str(), "");
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActLearn);
    settle_ui(ui);
    dump("relearn");
    press(ui, Button::Back);
    reset();
}

void test_learn_row() {
    reset();
    Ui &ui = open_page();
    g_stub.twin_learned.how = twin_hw::Learn::NotReady;
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_learns, 1);
    CHECK_STR(footer_of(ui).c_str(), "Plug a device in alone");

    twin::Twin t;
    const char name[] = "Phone";
    for (std::size_t i = 0; i + 1 < sizeof name; i++) t.name[i] = name[i];
    t.pdos[t.num_pdos++] = 0x3601912C;
    t.pdos[t.num_pdos++] = 0x0002D12C;
    g_stub.twin_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_learned.twin = t;
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_learns, 2);
    CHECK_EQ(int(g_stub.twins.size()), 1);
    CHECK_STR(footer_of(ui).c_str(), "Twin learned");
    CHECK_EQ(ui.twin_page().list_state().count, 2);
    CHECK_EQ(ui.twin_page().cursor(), 0);        // the cursor goes to the new twin
    CHECK_STR(text_of(ui, 0).c_str(), "Phone");

    g_stub.twin_learned.how = twin_hw::Learn::Store;
    g_stub.twin_learned.store.err = twin::Err::Full;
    press(ui, Button::Plus);
    press(ui, Button::Ok);
    CHECK_STR(footer_of(ui).c_str(), "Library full");
}

// A phone alone on the K2 (VBUS dark, no source caps, its Rp toggling): OK on the Learn row reads it first (the same Identify as
// Who's attached > Sink), shows that it is reading, and learns once the Identify is over. Red first: the row only learned from an
// Identify the user had run by hand ("Run Identify first").
void make_alone(Ui &ui) {
    g_stub.cc = 1;
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 0;
    g_stub.caps.valid = false;
    g_stub.caps_this_attach = false;
    for (int i = 0; i < 15; i++) {   // the dual-role toggle: Rp on CC2 every other 100 ms
        adc::Reading r;
        r.cc2_mv = static_cast<uint16_t>(i % 2 == 0 ? 3300 : 0);
        g_stub.adc = r;
        step(ui, 100);
    }
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::DualRolePort));
}

void test_learn_reads_a_device_alone() {
    reset();
    Ui &ui = open_page();
    make_alone(ui);
    g_stub.ident.state = pd::IdState::Running;   // the driver is busy from identify_start() on
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.identifies, 1);
    CHECK_EQ(g_stub.twin_learns, 0);
    CHECK_EQ(ui.twin_page().reading() ? 1 : 0, 1);
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Reading the device");
    CHECK_STR(label(ui, Button::Back), "Stop");
    press(ui, Button::Ok);                          // a second OK while it reads starts nothing
    CHECK_EQ(g_stub.identifies, 1);

    twin::Twin t;
    const char name[] = "Pixel";
    for (std::size_t i = 0; i + 1 < sizeof name; i++) t.name[i] = name[i];
    t.pdos[t.num_pdos++] = 0x3601912C;
    g_stub.twin_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_learned.twin = t;
    g_stub.ident.state = pd::IdState::Done;
    g_stub.ident_current = true;
    step(ui, 100);
    CHECK_EQ(g_stub.twin_learns, 1);
    CHECK_EQ(ui.twin_page().reading() ? 1 : 0, 0);
    CHECK_STR(footer_of(ui).c_str(), "Twin learned");
    CHECK_STR(text_of(ui, 0).c_str(), "Pixel");
}

void test_learn_read_without_answer() {
    reset();
    Ui &ui = open_page();
    make_alone(ui);
    g_stub.ident.state = pd::IdState::Running;
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.identifies, 1);
    g_stub.ident.state = pd::IdState::Aborted;     // no contract, or the VDMs went unanswered
    step(ui, 100);
    CHECK_EQ(g_stub.twin_learns, 0);
    CHECK_STR(footer_of(ui).c_str(), "Device did not answer");

    step(ui, 3000);
    make_alone(ui);                                 // the phone keeps toggling
    g_stub.ident.state = pd::IdState::Running;     // Back stops a read in flight; nothing is learned
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.identifies, 2);
    CHECK_EQ(ui.twin_page().reading() ? 1 : 0, 1);
    press(ui, Button::Back);
    CHECK_EQ(int(ui.menu_depth()) > 0 ? 1 : 0, 1);  // Back stopped the read, it did not pop the page
    if (ui.menu_depth() == 0) return;
    CHECK_EQ(ui.twin_page().reading() ? 1 : 0, 0);
    CHECK_EQ(g_stub.twin_learns, 0);
}

// ---- learning inline: the device asked on its own charger's link (twin_hw::inline_*) ----
// A device drawing current behind the K2: the Link latches inline.
void make_inline(Ui &ui) {
    g_stub.cc = 1;
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 15000;
    g_stub.pm.current_ma = 1500;
    for (int i = 0; i < 4; i++) step(ui, 100);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
}

// The device and its charger leave; the Link lets go of inline after kInlineHoldMs (the Ui is shared by every case).
void unplug_inline(Ui &ui) {
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;
    g_stub.pm.current_ma = 0;
    for (int i = 0; i < 4; i++) step(ui, 100);
    step(ui, pd::kInlineHoldMs + 1000);
    step(ui, 100);
    CHECK_EQ(int(ui.link().inline_mode()), 0);
}

twin::Twin named_twin(const char *name) {
    twin::Twin t;
    for (std::size_t i = 0; name[i] != 0 && i < twin::kNameMax; i++) t.name[i] = name[i];
    t.rdo = 0x4344B12Cu;
    t.rdo_pdo = 0x0004B12Cu;
    return t;
}

// OK arms (the run resets the link twice: VBUS drops), the second OK starts it; the footer says the step; the end learns.
// Red first: inline, the Learn row only learned from the last Identify ("Plug a device in alone").
void test_learn_inline_interrogates_after_a_confirm() {
    reset();
    Ui &ui = open_page();
    make_inline(ui);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_iq_starts, 0);
    CHECK_EQ(g_stub.twin_learns, 0);
    CHECK_STR(footer_of(ui).c_str(), "Resets the link. Confirm");
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_iq_starts, 1);
    CHECK_EQ(g_stub.twin_iq_confirmed ? 1 : 0, 1);
    CHECK_EQ(g_stub.twin_iq_save ? 1 : 0, 1);
    g_stub.twin_iq_status.phase = pd::IqPhase::Sniff1;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Resetting the link");
    CHECK_STR(label(ui, Button::Back), "Stop");
    press(ui, Button::Ok);                               // a second OK while it runs starts nothing
    CHECK_EQ(g_stub.twin_iq_starts, 1);
    g_stub.twin_iq_status.phase = pd::IqPhase::Ask;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Asking the device");
    g_stub.twin_iq_status.phase = pd::IqPhase::Reset2;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Resetting the link");
    g_stub.twin_iq_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_iq_learned.twin = named_twin("Canon");
    g_stub.twin_iq_status.phase = pd::IqPhase::Done;
    g_stub.twin_iq_status.match = pd::IqMatch::Same;
    step(ui, 100);
    CHECK_EQ(int(g_stub.twins.size()), 1);
    CHECK_STR(footer_of(ui).c_str(), "Twin learned");
    CHECK_STR(text_of(ui, 0).c_str(), "Canon");
    CHECK_EQ(g_stub.twin_learns, 0);                     // never the last-Identify path
    unplug_inline(ui);
}

// The renegotiated contract differs from the first one: learned, said in amber. Nothing to learn: said so.
void test_learn_inline_results() {
    reset();
    Ui &ui = open_page();
    make_inline(ui);
    g_stub.twin_iq_learned.how = twin_hw::Learn::Ok;
    g_stub.twin_iq_learned.twin = named_twin("Canon");
    g_stub.twin_iq_status.match = pd::IqMatch::Differs;
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    g_stub.twin_iq_status.phase = pd::IqPhase::Done;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Learned. Contract changed");
    step(ui, 3000);
    g_stub.twin_iq_learned = twin_hw::Learned{};
    g_stub.twin_iq_learned.how = twin_hw::Learn::NoContract;
    g_stub.twin_iq_status.match = pd::IqMatch::Unknown;
    press(ui, Button::Plus);                             // the Learn row (one twin above it)
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_iq_starts, 2);
    g_stub.twin_iq_status.phase = pd::IqPhase::Aborted;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Device did not answer");
    // A charger that Hard Resets on the first question: the cause is named, not "did not answer".
    step(ui, 3000);
    g_stub.twin_iq_status.phase = pd::IqPhase::Sniff1;
    g_stub.twin_iq_status.why = pd::IqWhy::None;
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_iq_starts, 3);
    g_stub.twin_iq_status.phase = pd::IqPhase::Aborted;
    g_stub.twin_iq_status.why = pd::IqWhy::SourceResets;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Charger resets when asked");
    // A charger that renegotiates when asked (a laptop port): the same, in its own words.
    step(ui, 3000);
    g_stub.twin_iq_status.phase = pd::IqPhase::Sniff1;
    g_stub.twin_iq_status.why = pd::IqWhy::None;
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_iq_starts, 4);
    g_stub.twin_iq_status.phase = pd::IqPhase::Aborted;
    g_stub.twin_iq_status.why = pd::IqWhy::SourceRestarts;
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Charger restarts if asked");
    unplug_inline(ui);
}

// BACK stops the run (its final reset still goes out) and learns nothing; the refusals say why.
void test_learn_inline_stop_and_refusals() {
    reset();
    Ui &ui = open_page();
    make_inline(ui);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    g_stub.twin_iq_status.phase = pd::IqPhase::Ask;
    step(ui, 100);
    press(ui, Button::Back);
    CHECK_EQ(g_stub.twin_iq_cancels, 1);
    CHECK_EQ(int(ui.menu_depth()) > 0 ? 1 : 0, 1);       // Back stopped the run, it did not pop the page
    if (ui.menu_depth() == 0) return;
    CHECK_STR(footer_of(ui).c_str(), "Stopped. Link reset");
    step(ui, 100);
    CHECK_EQ(int(g_stub.twins.size()), 0);
    const struct { pd::IqRefusal r; const char *text; } cases[] = {
        {pd::IqRefusal::Busy, "Tool or test running"},
        {pd::IqRefusal::SelfPowered, "K2 runs on this VBUS"},
        {pd::IqRefusal::OwnContract, "K2 holds the contract"},
    };
    for (const auto &c : cases) {
        step(ui, 3000);
        g_stub.twin_iq_refusal = c.r;
        press(ui, Button::Ok);
        press(ui, Button::Ok);
        CHECK_STR(footer_of(ui).c_str(), c.text);
    }
    g_stub.twin_iq_refusal = pd::IqRefusal::None;
    unplug_inline(ui);
}

// Not inline, not a phone alone, VBUS dark, no Identify to learn from: nothing can be asked.
void test_learn_without_power() {
    reset();
    Ui &ui = open_page();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 0;
    g_stub.caps.valid = false;
    step(ui, 100);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.twin_learns, 0);
    CHECK_EQ(g_stub.twin_iq_starts, 0);
    CHECK_STR(footer_of(ui).c_str(), "No power. Add a charger");
    CHECK_EQ(g_stub.reread_starts, 0);                      // no Rp: nothing to wake
}

// The same plug with a charger asleep (steady Rp, VBUS dark): Learn wakes it as pd attach does. Inline it never does.
void make_waiting(Ui &ui);
void unplug_inline(Ui &ui);
void test_learn_wakes_sleeping_charger() {
    reset();
    Ui &ui = open_page();
    make_waiting(ui);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.reread_starts, 1);
    CHECK_STR(footer_of(ui).c_str(), "Charger asleep. Waking");
    CHECK_EQ(g_stub.twin_learns, 0);
}

// ---- a device inline, no charger list: "Ask charger again" forces the renegotiation (the inline Hard Reset, after a confirm) ----
void test_ask_charger_again() {
    reset();
    add_three();
    g_stub.caps.valid = false;
    Ui &ui = open_page();
    CHECK_EQ(ui.twin_page().list_state().count, 4);        // no device inline: three twins and Learn, no extra row
    make_inline(ui);
    step(ui, 100);
    CHECK_EQ(ui.twin_page().list_state().count, 5);        // the new row sits after Learn
    CHECK_STR(text_of(ui, 3).c_str(), "Learn from device");
    CHECK_STR(text_of(ui, 4).c_str(), "Ask charger again");
    CHECK_STR(footer_of(ui).c_str(), "No charger. No predictions");
    for (int i = 0; i < 4; i++) press(ui, Button::Plus);
    CHECK_STR(label(ui, Button::Ok), "Ask");
    press(ui, Button::Ok);                                  // the first OK only arms: the reset drops VBUS
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_STR(footer_of(ui).c_str(), "Resets the link. Confirm");
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lab_hard_resets, 1);                   // the inline override, exactly as `pd reset --inline --confirm`
    CHECK_EQ(g_stub.twin_iq_starts, 0);                    // not an interrogation
    CHECK_STR(footer_of(ui).c_str(), "Asking the charger again");
    step(ui, 2000);
    CHECK_STR(footer_of(ui).c_str(), "Asking the charger again");
    press(ui, Button::Ok);                                  // a second OK while it waits sends nothing
    CHECK_EQ(g_stub.hard_resets, 1);
    charger_c1();                                           // the charger lists again: the predictions fill in
    step(ui, 100);
    CHECK_STR(footer_of(ui).c_str(), "Charger offered again");
    CHECK_STR(note_of(ui, 0).c_str(), "PPS up to 33W, device max");
    CHECK_EQ(ui.twin_page().list_state().count, 4);        // the row is gone: the list is there now
    step(ui, 3000);
    CHECK_STR(footer_of(ui).c_str(), "PD 20V 3A: 1 of 3 full");
    unplug_inline(ui);
}

void test_ask_charger_again_unanswered_stop_and_refusals() {
    reset();
    add_three();
    g_stub.caps.valid = false;
    Ui &ui = open_page();
    make_inline(ui);
    step(ui, 100);
    for (int i = 0; i < 4; i++) press(ui, Button::Plus);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.hard_resets, 1);
    step(ui, 12000);                                        // nobody lists: said, the row is back to ask again
    CHECK_STR(footer_of(ui).c_str(), "Charger did not offer");
    step(ui, 3000);
    CHECK_STR(footer_of(ui).c_str(), "No charger. No predictions");
    CHECK_EQ(ui.twin_page().list_state().count, 5);

    press(ui, Button::Ok);                                  // arm, then BACK disarms
    CHECK_STR(footer_of(ui).c_str(), "Resets the link. Confirm");
    press(ui, Button::Back);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 0);
    CHECK_EQ(g_stub.hard_resets, 1);
    press(ui, Button::Ok);                                  // armed, the window runs out
    step(ui, Ui::kConfirmWindowMs + 100);
    press(ui, Button::Ok);                                  // so this press only arms
    CHECK_EQ(g_stub.hard_resets, 1);

    g_stub.hard_reset_refuses = true;                       // the driver says no (no CC): said, nothing waits
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_STR(footer_of(ui).c_str(), "Reset not sent");
    unplug_inline(ui);
}

void test_footer_note_times_out() {
    reset();
    Ui &ui = open_page();
    g_stub.twin_learned.how = twin_hw::Learn::NotReady;
    press(ui, Button::Ok);
    CHECK_STR(footer_of(ui).c_str(), "Plug a device in alone");
    step(ui, 3000);
    CHECK_STR(footer_of(ui).c_str(), "No twin yet. Learn one");
}

// ---- wake on prove (docs/ui/UI_SYSTEM.md 9.9) ----
// A charger that has not offered: its Rp sits steady on CC1, VBUS is dark, nothing was listed. g_stub.twin_offer is what it lists
// once the K2 presents Rd (the stub's Env::wake delivers it after g_stub.twin_wake_ms).
void make_waiting(Ui &ui) {
    g_stub.twin_offer = g_stub.caps;
    g_stub.caps = {};
    g_stub.caps_this_attach = false;
    g_stub.cc = 0;
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 0;
    adc::Reading r;
    r.cc1_mv = 3300;
    g_stub.adc = r;
    for (int i = 0; i < 15; i++) step(ui, 100);
    CHECK_EQ(int(ui.link().wait_kind()), int(raguard::WaitKind::ChargerWaiting));
}

// Inline (a device behind the K2 on a live charger) Learn never wakes: no Rd, no Rp reading of its own.
void test_learn_inline_never_wakes() {
    reset();
    Ui &ui = open_page();
    make_inline(ui);
    g_stub.wait_kind = raguard::WaitKind::ChargerWaiting;
    step(ui, 100);
    press(ui, Button::Ok);
    CHECK_EQ(g_stub.reread_starts, 0);
    unplug_inline(ui);
}

void test_wake_not_before_confirm() {
    reset();
    add_three();
    Ui &ui = open_page();
    make_waiting(ui);
    CHECK_STR(footer_of(ui).c_str(), "Charger has not offered");   // the list: a charger waits, it is not "No charger"
    CHECK_STR(note_of(ui, 0).c_str(), "charger has not offered");
    CHECK_EQ(int(plain_of(ui, 0).marker), int(kit::Marker::None));   // nothing to predict yet
    open_twin(ui, 0);
    CHECK_STR(footer_of(ui).c_str(), "Charger has not offered");
    CHECK_STR(note_of(ui, 1).c_str(), "wakes the charger first");
    CHECK_STR(label(ui, Button::Ok), "Run");
    press(ui, Button::Ok);                       // arms, presents nothing
    CHECK_EQ(g_stub.twin_starts, 0);
    CHECK_EQ(ui.twin_page().armed() ? 1 : 0, 1);
    CHECK_STR(footer_of(ui).c_str(), "Wakes charger. Confirm");
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    step(ui, 200);
    CHECK_EQ(g_stub.rd_run_changes, 0);          // opening the page and arming never touched Rd
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 0);
}

void test_wake_then_prove() {
    reset();
    add_three();
    Ui &ui = open_page();
    make_waiting(ui);
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);                       // confirmed: Rd goes on, the charger is woken
    CHECK_EQ(g_stub.twin_starts, 1);
    CHECK_EQ(g_stub.twin_start_confirmed ? 1 : 0, 1);
    CHECK_EQ(g_stub.twin_start_keep_wake ? 1 : 0, 1);   // the page keeps the woken Rd until it is left
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 1);
    CHECK_EQ(twin_hw::live().waking() ? 1 : 0, 1);
    CHECK_STR(footer_of(ui).c_str(), "Waking charger");
    CHECK_STR(label(ui, Button::Back), "Stop");
    step(ui, 100);
    CHECK_STR(note_of(ui, 1).c_str(), "waking the charger");
    run_out(ui);                                 // caps arrive, the prediction is made, the proof runs and ends
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 0);
    CHECK_EQ(int(g_stub.caps.valid), 1);
    CHECK_EQ(int(spec_of(ui, 1).state), int(kit::Verdict::Pass));
    CHECK_STR(note_of(ui, 1).c_str(), "proved 33W");
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 1);          // held: without Rd the caps would vanish under the verdict
    CHECK_EQ(g_stub.twin_wake_releases, 0);
    press(ui, Button::Back);                     // to the list
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 1);
    press(ui, Button::Back);                     // leaves the page: Rd goes back
    CHECK_EQ(g_stub.twin_wake_releases, 1);
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 0);
}

void test_wake_refused_without_a_charger() {
    reset();
    add_three();
    g_stub.caps.valid = false;                   // nothing on the plug: Unknown
    Ui &ui = open_page();
    open_twin(ui, 0);
    CHECK_STR(footer_of(ui).c_str(), "No charger. No prediction");
    CHECK_STR(note_of(ui, 1).c_str(), "no charger to predict from");
    press(ui, Button::Ok);
    CHECK_STR(footer_of(ui).c_str(), "No charger to run against");
    CHECK_EQ(g_stub.twin_starts, 0);
    CHECK_EQ(g_stub.rd_run_changes, 0);

    reset();                                     // a phone toggling its Rp (dual-role): never woken
    add_three();
    Ui &ui2 = open_page();
    make_alone(ui2);
    open_twin(ui2, 0);
    CHECK_STR(footer_of(ui2).c_str(), "No charger. No prediction");
    press(ui2, Button::Ok);
    CHECK_STR(footer_of(ui2).c_str(), "No charger to run against");
    CHECK_EQ(g_stub.twin_starts, 0);
    CHECK_EQ(g_stub.rd_run_changes, 0);
}

void test_wake_no_offer() {
    reset();
    add_three();
    g_stub.twin_wake_answers = false;            // the charger never lists
    Ui &ui = open_page();
    make_waiting(ui);
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    step(ui, 500);
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 1);
    CHECK_STR(footer_of(ui).c_str(), "Waking charger");
    run_out(ui);
    CHECK_EQ(int(twin_hw::live().reason()), int(twin::live::Reason::NoOffer));
    CHECK_STR(footer_of(ui).c_str(), "Charger did not offer");
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 0);          // given back at once, the page has nothing to hold
    CHECK_EQ(g_stub.twin_unwakes, 1);
    CHECK_EQ(g_stub.twin_starts, 1);
}

void test_wake_back_stops() {
    reset();
    add_three();
    g_stub.twin_wake_answers = false;
    Ui &ui = open_page();
    make_waiting(ui);
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    step(ui, 150);
    CHECK_EQ(twin_hw::live().waking() ? 1 : 0, 1);
    press(ui, Button::Back);
    CHECK_EQ(g_stub.twin_cancels, 1);
    CHECK_STR(footer_of(ui).c_str(), "Stopped. Charger released");
    run_out(ui);
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 0);
    CHECK_EQ(g_stub.twin_unwakes, 1);
    CHECK_EQ(twin_hw::live_running() ? 1 : 0, 0);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);   // BACK stopped the wake, it did not leave the page
}

void test_wake_leaving_releases() {
    reset();
    add_three();
    g_stub.twin_wake_answers = false;
    Ui &ui = open_page();
    make_waiting(ui);
    open_twin(ui, 0);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    step(ui, 150);
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 1);
    ui.goto_page(uint8_t(Page::Home), g_t + 10);   // paged away mid-wake
    step(ui, 300);
    CHECK_EQ(g_stub.twin_cancels, 1);
    CHECK_EQ(g_stub.rd_run ? 1 : 0, 0);
}

void settle_ui(Ui &ui) {
    for (int i = 0; i < 4; i++) step(ui, 20);
    while (ui.painting()) step(ui, 2);
}

void test_steady_state_zero_paint_all_rotations() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        reset();
        add_three();
        Ui &ui = open_page();
        ui.set_rotation(rot, g_t);
        settle_ui(ui);

        // List mode steady state (Info footer)
        uint32_t px0 = g_lcd_pixels, win0 = g_lcd_windows;
        for (int i = 0; i < 20; i++) step(ui, 50);
        if (g_lcd_pixels != px0) std::printf("BEFORE rot=%u list steady: +%u px (%u win)\n", rot, g_lcd_pixels - px0, g_lcd_windows - win0);
        CHECK_EQ(g_lcd_pixels, px0);
        CHECK_EQ(g_lcd_windows, win0);

        // Detail mode steady state
        open_twin(ui, 0);
        settle_ui(ui);
        px0 = g_lcd_pixels; win0 = g_lcd_windows;
        for (int i = 0; i < 20; i++) step(ui, 50);
        if (g_lcd_pixels != px0) std::printf("BEFORE rot=%u detail steady: +%u px (%u win)\n", rot, g_lcd_pixels - px0, g_lcd_windows - win0);
        CHECK_EQ(g_lcd_pixels, px0);
        CHECK_EQ(g_lcd_windows, win0);

        // Details mode steady state
        press(ui, Button::Minus);   // Details row
        press(ui, Button::Ok);
        settle_ui(ui);
        CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
        px0 = g_lcd_pixels; win0 = g_lcd_windows;
        for (int i = 0; i < 20; i++) step(ui, 50);
        if (g_lcd_pixels != px0) std::printf("BEFORE rot=%u details steady: +%u px (%u win)\n", rot, g_lcd_pixels - px0, g_lcd_windows - win0);
        CHECK_EQ(g_lcd_pixels, px0);
        CHECK_EQ(g_lcd_windows, win0);

        // Prove live -> List mode with Ok/Caution toast pill steady state
        press(ui, Button::Back);   // back to Detail
        press(ui, Button::Plus);   // Prove live
        press(ui, Button::Ok);     // arm
        press(ui, Button::Ok);     // confirm & run
        run_out(ui);
        press(ui, Button::Back);   // back to List (toast "1 of 1 proved" is up!)
        settle_ui(ui);
        px0 = g_lcd_pixels; win0 = g_lcd_windows;
        for (int i = 0; i < 20; i++) step(ui, 50);
        if (g_lcd_pixels != px0) std::printf("BEFORE rot=%u list+toast steady: +%u px (%u win)\n", rot, g_lcd_pixels - px0, g_lcd_windows - win0);
        CHECK_EQ(g_lcd_pixels, px0);
        CHECK_EQ(g_lcd_windows, win0);
    }
}

void test_navigation_and_detail_bounded_paint() {
    reset();
    add_three();
    Ui &ui = open_page();
    ui.set_rotation(0, g_t);
    settle_ui(ui);

    // List: clamp at top (0 -> 0) paints 0 px
    uint32_t px0 = g_lcd_pixels;
    press(ui, Button::Minus);
    settle_ui(ui);
    if (g_lcd_pixels != px0) std::printf("BEFORE list clamp top: +%u px\n", g_lcd_pixels - px0);
    CHECK_EQ(g_lcd_pixels, px0);

    // List: move 1 row (0 -> 1) repaints only 2 changed rows (bounded)
    px0 = g_lcd_pixels;
    press(ui, Button::Plus);
    settle_ui(ui);
    const uint32_t list_move_px = g_lcd_pixels - px0;
    std::printf("list move 1 row: %u px\n", list_move_px);
    CHECK_COND(list_move_px > 0 && list_move_px <= 16000);

    // Open Detail: no double body clear (< 65000 px)
    px0 = g_lcd_pixels;
    press(ui, Button::Minus);   // back to 0
    settle_ui(ui);
    px0 = g_lcd_pixels;
    press(ui, Button::Ok);
    settle_ui(ui);
    const uint32_t open_det_px = g_lcd_pixels - px0;
    std::printf("open detail: %u px\n", open_det_px);
    CHECK_COND(open_det_px > 0 && open_det_px <= 92000);

    // Detail: move 1 action row (Prove live -> Re-learn) repaints only 2 rows
    px0 = g_lcd_pixels;
    press(ui, Button::Plus);
    settle_ui(ui);
    const uint32_t det_move_px = g_lcd_pixels - px0;
    std::printf("detail action move: %u px\n", det_move_px);
    // Re-learn scrolls two KvTable lines off (UI slim 2026-12-15, user: the action rows start lower and scroll): one body repaint
    CHECK_COND(det_move_px > 0 && det_move_px <= 90000);

    // Details: open and test clamp at top (0 -> 0) = 0 px, and scroll 1 line (no full-body wipe)
    press(ui, Button::Minus);
    press(ui, Button::Minus);
    press(ui, Button::Ok);
    settle_ui(ui);
    CHECK_EQ(ui.twin_page().in_details() ? 1 : 0, 1);
    px0 = g_lcd_pixels;
    press(ui, Button::Minus);
    settle_ui(ui);
    if (g_lcd_pixels != px0) std::printf("BEFORE details clamp top: +%u px\n", g_lcd_pixels - px0);
    CHECK_EQ(g_lcd_pixels, px0);

    px0 = g_lcd_pixels;
    press(ui, Button::Plus);
    settle_ui(ui);
    const uint32_t details_scroll_px = g_lcd_pixels - px0;
    std::printf("details grid scroll: %u px\n", details_scroll_px);
    CHECK_COND(details_scroll_px > 0 && details_scroll_px <= 52000);

    // Request-only twin (det_pdos_ == 0): 0.1 W live draw change repaints only line 1 (<= 7000 px)
    reset();
    {
        twin::Twin t;
        const char nm[] = "Phone";
        for (std::size_t i = 0; nm[i] != 0; i++) t.name[i] = nm[i];
        t.rdo = 4u << 28 | (3000u / 10) << 10 | 3000u / 10;
        t.rdo_pdo = 0x0004B12Cu;
        g_stub.twins.emplace_back(uint8_t(1), t);
        g_stub.twin_gen++;
    }
    g_stub.pm_online = true;
    g_stub.pm.power_mw = 12000;
    Ui &ui2 = open_page();
    charger_c1();
    step(ui2, 100);
    open_twin(ui2, 0);
    settle_ui(ui2);
    step(ui2, 1100);
    settle_ui(ui2);
    g_stub.pm.power_mw = 18500;
    px0 = g_lcd_pixels;
    step(ui2, 1100);
    settle_ui(ui2);
    const uint32_t draw_chg_px = g_lcd_pixels - px0;
    std::printf("detail draw_mw change: %u px\n", draw_chg_px);
    CHECK_COND(draw_chg_px > 0 && draw_chg_px <= 9000);
}

}  // namespace

// AVS and EPR twins on a charger that lists SPR AVS after PPS and an EPR list beside its SPR one: the texts, the caution row.
void charger_avs_late() {
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    // 5 / 9 / 20 V 5 A, PPS 3.3-11 V 3 A, then SPR AVS 9-20 V (3 A to 15 V, 5 A to 20 V): AVS after PPS
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x000641F4u, 0xC8DC323Cu, 0xE0000000u | (300u << 10) | 500u})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
}

void test_avs_epr_twins() {
    reset();
    charger_avs_late();
    stub_twin_add("Fruit", {0x0A01912C, 0x0002D12C, 0xE0000000u | (200u << 10) | 225u});   // 5 / 9 V, SPR AVS: wants AVS
    stub_twin_add("Pixel 9", {0x3601912C, 0x0002D12C, 0xC0DC323C});                          // PPS only: no caution
    Ui &ui = open_page();
    CHECK_STR(note_of(ui, 0).c_str(), "AVS up to 45W, device max");
    CHECK_STR(note_of(ui, 1).c_str(), "PPS up to 33W, device max");
    open_twin(ui, 0);
    CHECK_EQ(ui.twin_page().in_detail() ? 1 : 0, 1);
    CHECK_STR(note_of(ui, 1).c_str(), "asks for AVS up to 20V 2.25A");
    CHECK_EQ(ui.twin_page().avs_late_row() ? 1 : 0, 1);   // the Note row: "AVS after PPS"
    press(ui, Button::Back);
    open_twin(ui, 1);
    CHECK_EQ(ui.twin_page().avs_late_row() ? 1 : 0, 0);   // the PPS-only twin has none

    // EPR: a 140 W charger's EPR list beside its SPR list, a 5 A / 50 V cable read: the twin with EPR words is asked 28 V
    reset();
    stub_twin_reset();
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x2A01912Cu, 0x0002D12Cu, 0x000641F4u}) g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    g_stub.epr_info_caps = {};
    g_stub.epr_info_caps.valid = true;
    g_stub.epr_info_caps.epr = true;
    for (uint32_t w : {0x2A01912Cu, 0x0002D12Cu, 0x000641F4u, 0u, 0u, 0u, 0u, (560u << 10) | 500u}) g_stub.epr_info_caps.pdos[g_stub.epr_info_caps.num_pdos++] = pd::decode_pdo(w);
    g_stub.cable_limits.observed = true;
    g_stub.cable_limits.max_ma = 5000;
    g_stub.cable_limits.max_mv = 50000;
    stub_twin_add_epr("Laptop 140", {0x2A01912C, 0x0002D12C, 0x000641F4}, {(560u << 10) | 500u});
    Ui &ui2 = open_page();
    CHECK_STR(note_of(ui2, 0).c_str(), "gets 140W, full");
    open_twin(ui2, 0);
    CHECK_STR(note_of(ui2, 1).c_str(), "asks for EPR 28V 5A");
    // without the cable read the same twin falls back to the 20 V level
    g_stub.cable_limits = {};
    g_stub.epr_info_caps.valid = true;
    Ui &ui3 = open_page();
    CHECK_STR(note_of(ui3, 0).c_str(), "gets 100 of 140W, charger");
}

int main() {
    test_avs_epr_twins();
    test_prediction_reads_the_list_before_the_vendor_chain();
    test_rows_and_footer();
    test_request_only_twin_says_asked();
    test_no_charger_and_empty();
    test_repredict_on_new_charger();
    test_detail_opens_and_closes();
    test_delete_confirm();
    test_source_column_lists_fixed_levels();
    test_device_column_shows_variable();
    test_twin_page_keeps_the_contract_it_predicts_from(); test_device_source_predicts_nothing();
    test_learn_reads_a_device_source();
    test_details_page();
    test_arm_confirm_run();
    test_result_stays_until_another_charger();
    test_prove_passes_are_bounded();
    test_result_does_not_follow_to_another_charger();
    test_new_twin_has_no_verdict();
    test_proved_says_what_was_granted();
    test_skipped_says_so();
    test_reject_is_a_fail();
    test_arm_expires_and_moves();
    test_refusals();
    test_back_stops_the_run();
    test_leaving_cancels_own_run();
    test_learn_row();
    test_learn_reads_a_device_alone();
    test_learn_read_without_answer();
    test_learn_inline_interrogates_after_a_confirm();
    test_learn_inline_results();
    test_learn_inline_stop_and_refusals();
    test_learn_without_power();
    test_learn_wakes_sleeping_charger();
    test_learn_inline_never_wakes();
    test_ask_charger_again();
    test_ask_charger_again_unanswered_stop_and_refusals();
    test_footer_note_times_out();
    test_wake_not_before_confirm();
    test_wake_then_prove();
    test_wake_refused_without_a_charger();
    test_details_bank_pdp();
    test_details_no_heat_line();
    test_details_kind_badges();
    test_wake_no_offer();
    test_learn_inline_hint();
    test_wake_back_stops();
    test_wake_leaving_releases();
    test_steady_state_zero_paint_all_rotations();
    test_navigation_and_detail_bounded_paint();
    return test_report("test_ui_twin");
}
