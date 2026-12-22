// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> PD diagnosis (k2/ui/ui_diagnosis.hpp) through the real Ui: the verdict cell of each severity, the footer
// tone of a report (red for a Fail, amber for a Warn, green only for a healthy link with the power it needs), the rows
// of case 1 (Legion rear port on a 60 W hub) in the screen form's order, PLUS / MINUS moving the focus, the one waiting
// row before any session, and BACK popping the page.
#include <cstdint>

#include "diag_fixture.h"
#include "fake_lcd.h"
#include "k2/pd/diag_screen.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_diagnosis.hpp"
#include "k2/ui/ui_style.hpp"
#include "test_util.h"
#include "ui_stubs.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2;
namespace diag = k2::pd::diag;

static int count_px(std::uint16_t c) {
    int n = 0;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++) n += g_panel[i] == c;
    return n;
}

static void test_cell_of() {
    CHECK_EQ(int(DiagnosisPage::cell_of(diag::Sev::Fail)), int(kit::Verdict::Fail));
    CHECK_EQ(int(DiagnosisPage::cell_of(diag::Sev::Warn)), int(kit::Verdict::Partial));
    CHECK_EQ(int(DiagnosisPage::cell_of(diag::Sev::Info)), int(kit::Verdict::None));
    CHECK_EQ(int(DiagnosisPage::cell_of(diag::Sev::Ok)), int(kit::Verdict::Pass));
}

static void test_tone_of() {
    const diag::Report case1 = diag_fixture::case1();
    CHECK_EQ(int(DiagnosisPage::tone_of(case1)), int(FooterTone::Error));
    diag::Report warn = case1;
    for (unsigned i = 0; i < warn.n; i++)
        if (warn.f[i].sev == diag::Sev::Fail) warn.f[i].sev = diag::Sev::Warn;
    CHECK_EQ(int(DiagnosisPage::tone_of(warn)), int(FooterTone::Caution));
    CHECK_EQ(int(DiagnosisPage::tone_of(diag::Report{})), int(FooterTone::Info));   // no session yet
    diag::Report ok;
    ok.empty = false;
    ok.link = 0;
    ok.power = diag::kPowerOk;
    CHECK_EQ(int(DiagnosisPage::tone_of(ok)), int(FooterTone::Ok));
    ok.link = 1;                                                                    // a degraded link is not green
    CHECK_EQ(int(DiagnosisPage::tone_of(ok)), int(FooterTone::Info));
    ok.link = 0;
    ok.power = diag::kPowerUnseen;                                                  // nor a contract it never saw
    CHECK_EQ(int(DiagnosisPage::tone_of(ok)), int(FooterTone::Info));
}

// The footer chip says "Link OK, K2 is sink": its tone follows those words, not the worst finding (the stamp carries that).
static void test_verdict_tone() {
    diag::Report r = diag_fixture::case1();
    for (unsigned i = 0; i < r.n; i++) r.f[i].sev = diag::Sev::Warn;   // findings stay: an amber stamp is no reason for an amber chip
    r.empty = false;
    r.link = 0;
    r.power = diag::kPowerActive;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Info));
    r.power = diag::kPowerOk;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Ok));
    r.power = diag::kPowerShort;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Error));
    r.power = diag::kPowerOver;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Caution));
    diag::Report fail = diag_fixture::case1();   // a Fail finding under an over-draw verdict: red, like the stamp over it
    fail.empty = false;
    fail.link = 0;
    fail.power = diag::kPowerOver;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(fail)), int(FooterTone::Error));
    r.power = diag::kPowerOk;
    r.link = 1;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Caution));
    r.link = 2;
    CHECK_EQ(int(DiagnosisPage::verdict_tone(r)), int(FooterTone::Error));
    const diag::Report none{};
    CHECK_EQ(int(DiagnosisPage::verdict_tone(none)), int(FooterTone::Info));
}

static Ui &fresh_ui() {
    static Ui ui;
    g_stub.ms = 1000;
    ui.init(g_stub.ms);
    ui.set_rotation(0, g_stub.ms);
    return ui;
}

static void test_page_case1() {
    const diag::Report case1 = diag_fixture::case1();
    g_stub.diag_report = case1;
    g_stub.diag_state = 1;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    CHECK(ui.push_menu(Menu::Diagnosis, t));
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(int(ui.menu()), int(Menu::Diagnosis));
    CHECK_EQ(ui.page_index(), kMenuPageBase + static_cast<int>(Menu::Diagnosis));
    const unsigned rows = diag::screen::row_count(case1);
    CHECK(rows >= 6);
    CHECK_EQ(ui.diagnosis_page().list_state().count, int(rows));
    CHECK_EQ(ui.diagnosis_page().selected(), 0);
    // The first row is the worst finding: a Fail cell (solid red) and the solid red fact line.
    diag::screen::Row r0;
    CHECK(diag::screen::row(case1, 0, r0));
    CHECK_EQ(int(r0.sev), int(diag::Sev::Fail));
    CHECK(count_px(kErrorT) > 1000);                 // the verdict pill (it replaced the solid footer band): error tint
    CHECK(count_px(kError) > 100);                   // the fail cell
    // PLUS walks down to the last row and stops there; MINUS walks back.
    for (unsigned i = 0; i < rows + 3; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 1300 + i);
    CHECK_EQ(ui.diagnosis_page().selected(), int(rows) - 1);
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);    // the list stops: Dn dims on the last row
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, false);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1400);
    CHECK_EQ(ui.diagnosis_page().selected(), int(rows) - 2);
    ui.on_button(Button::Back, ButtonEvent::Short, 1500);
    CHECK_EQ(int(ui.menu()), int(Menu::Count));
}

static void test_page_empty() {
    g_stub.diag_report = diag::Report{};
    g_stub.diag_state = 0;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    CHECK(ui.push_menu(Menu::Diagnosis, t));
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(ui.diagnosis_page().list_state().count, 1);   // the waiting row
    CHECK_EQ(count_px(kErrorT), 0);
    CHECK_EQ(count_px(kCautionT), 0);
    CHECK_EQ(count_px(kOkT), 0);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1300);
    CHECK_EQ(ui.diagnosis_page().selected(), 0);
    ui.on_button(Button::Back, ButtonEvent::Short, 1400);
    CHECK_EQ(int(ui.menu()), int(Menu::Count));
}

// The Log place: the stamp names the top finding, so the list does not repeat it (it starts at the second finding) and the
// finding's evidence note moves under the stamp's word; with no finding to name, the list is the whole screen form.
static void test_place_stamp_replaces_top() {
    const diag::Report case1 = diag_fixture::case1();
    CHECK(diag::screen::names_top_finding(case1));
    const pd::Contract kept = g_stub.contract;
    g_stub.contract = {};
    g_stub.contract.valid = true; g_stub.contract.mv = 20000; g_stub.contract.op_ma = 3000; g_stub.contract.max_ma = 3000;
    g_stub.diag_report = case1;
    g_stub.diag_state = 1;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    ui.open_place(bench::Place::Log, t);
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    const unsigned rows = diag::screen::row_count(case1);
    const int facts = 2;   // the contract in force and the session's length, after the findings
    CHECK_EQ(ui.diagnosis_page().list_state().count, int(rows) - 1 + facts);   // the screen rows less the stamped one
    CHECK(!ui.context().toast.active(t));   // the stamp says the verdict: no pill repeats it
    // the stamp's sub-line (y = stamp + 31 .. 43) carries ink: the top finding's note
    const int y0 = kit::kBelowBar + DiagnosisPage::kStampSubY;
    int ink = 0;
    const std::uint16_t ground = g_panel[(y0 + 1) * LCD_WIDTH + 226];
    for (int y = y0; y < y0 + 12; y++)
        for (int x = DiagnosisPage::kStampWordX; x < 222; x++) ink += g_panel[y * LCD_WIDTH + x] != ground;
    CHECK(ink > 40);

    diag::Report healthy{};
    healthy.empty = false; healthy.link = 0; healthy.power = diag::kPowerOk;
    healthy.quiet_contract = healthy.quiet_link = true;
    CHECK(!diag::screen::names_top_finding(healthy));
    diag::Report sink = healthy;   // the K2 as the sink: an info finding whose label is the word
    sink.power = diag::kPowerActive;
    sink.n = 1;
    sink.f[0] = {};
    sink.f[0].code = diag::Code::ActiveSink;
    sink.f[0].sev = diag::Sev::Info;
    CHECK(diag::screen::names_top_finding(sink));
    char w[24];
    diag::Sev sev;
    diag::screen::word(sink, w, sev);
    diag::screen::Row top;
    CHECK(diag::screen::row(sink, 0, top));
    CHECK_STR(w, top.label.data());
    sink.f[0].code = diag::Code::Retries;   // another info finding leads: the word does not name it
    CHECK(!diag::screen::names_top_finding(sink));
    g_stub.diag_report = healthy;
    ui.tick(t += 100);
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(ui.diagnosis_page().list_state().count, int(diag::screen::row_count(healthy)) + facts);
    CHECK(!ui.context().toast.active(t));
    g_stub.diag_state = 2;   // a finished session: its contract is gone, its length stays
    ui.tick(t += 300);
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(ui.diagnosis_page().list_state().count, int(diag::screen::row_count(healthy)) + 1);
    g_stub.contract = kept;
    ui.on_button(Button::Back, ButtonEvent::Short, t + 100);
}

// A healthy verdict ("Link OK, power OK") is no exception: it floats as a toast, times out, and does not come back on the repaint
// that clears it. A finding's pill stays for as long as the finding does.
static void test_verdict_toast_times_out() {
    diag::Report healthy{};
    healthy.empty = false; healthy.link = 0; healthy.power = diag::kPowerOk;
    healthy.quiet_contract = healthy.quiet_link = true;
    g_stub.diag_report = healthy;
    g_stub.diag_state = 1;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    CHECK(ui.push_menu(Menu::Diagnosis, t));
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK(ui.context().toast.active(t));
    CHECK_EQ(int(ui.context().toast.tone), int(FooterTone::Ok));
    for (int i = 0; i < 160; i++) ui.tick(t += 20);   // 3.2 s
    while (ui.painting()) ui.tick(t += 20);
    CHECK(!ui.context().toast.active(t));
    CHECK(!ui.context().toast.drawn);
    for (int i = 0; i < 160; i++) ui.tick(t += 20);
    CHECK(!ui.context().toast.active(t));             // nothing re-raised it

    g_stub.diag_report = diag_fixture::case1();       // a finding: its pill is persistent, no toast
    for (int i = 0; i < 400; i++) ui.tick(t += 20);
    CHECK(!ui.context().toast.active(t));
    const int err = count_px(kError);
    for (int i = 0; i < 400; i++) ui.tick(t += 20);
    CHECK_EQ(count_px(kError), err);
    CHECK(err > 30);   // the finding's cell and the pill's frame
}

// "Link OK, K2 is sink" over a Warn finding: the stamp stays amber for the finding, the chip is neutral and times out (no standing pill).
static void test_sink_verdict_is_no_standing_pill() {
    diag::Report r = diag_fixture::case1();
    for (unsigned i = 0; i < r.n; i++) r.f[i].sev = diag::Sev::Warn;
    r.empty = false; r.link = 0; r.power = diag::kPowerActive;
    g_stub.diag_report = r;
    g_stub.diag_state = 1;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    CHECK(ui.push_menu(Menu::Diagnosis, t));
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK(ui.context().toast.active(t));
    CHECK_EQ(int(ui.context().toast.tone), int(FooterTone::Info));
    CHECK(!ui.context().toast.drawn || ui.context().toast.tone != FooterTone::Caution);
    for (int i = 0; i < 160; i++) ui.tick(t += 20);
    while (ui.painting()) ui.tick(t += 20);
    CHECK(!ui.context().toast.active(t));
    CHECK(!ui.context().toast.drawn);
    const int caution = count_px(kCautionT);   // the footer slot stays clear of a caution pill; only the stamp's own tint remains
    for (int i = 0; i < 160; i++) ui.tick(t += 20);
    CHECK_EQ(count_px(kCautionT), caution);
    CHECK(!ui.context().toast.active(t));
    // the pill rows: no caution-tinted pixels in the footer pill strip
    const int y0 = ui.context().content.h - kToastH - kToastMarginBottom;
    int pill = 0;
    for (int y = y0; y < y0 + kToastH; y++)
        for (int x = 0; x < ui.context().content.w; x++) pill += g_panel[(kit::kBelowBar + y) * LCD_WIDTH + x] == kCautionT;
    CHECK_EQ(pill, 0);
}

// Every ring page keeps its focused row: Long Back to the ring then OK, or a walk round the ring and back, lands on it again.
static void test_place_keeps_row() {
    g_stub.diag_report = diag_fixture::case1();
    g_stub.diag_state = 1;
    Ui &ui = fresh_ui();
    ui.tick(1000);
    std::uint32_t t = 1100;
    ui.open_place(bench::Place::Log, t);
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK(ui.diagnosis_page().list_state().count >= 3);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 10);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 10);
    CHECK_EQ(ui.diagnosis_page().selected(), 2);
    ui.on_button(Button::Back, ButtonEvent::Long, t += 10);
    CHECK(ui.ring_view());
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK(!ui.ring_view());
    CHECK_EQ(ui.diagnosis_page().selected(), 2);
    // out to the ring, one page on and back: the menu is rebuilt, the row stays
    ui.on_button(Button::Back, ButtonEvent::Long, t += 10);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 10);
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 10);
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Log));
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(ui.diagnosis_page().selected(), 2);
    ui.on_button(Button::Back, ButtonEvent::Long, t += 10);
}

int main() {
    test_cell_of();
    test_tone_of();
    test_verdict_tone();
    test_page_case1();
    test_page_empty();
    test_place_stamp_replaces_top();
    test_verdict_toast_times_out();
    test_sink_verdict_is_no_standing_pill();
    test_place_keeps_row();
    return test_report("test_ui_diagnosis");
}
