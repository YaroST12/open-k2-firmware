// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > PD Spec, the page (src/ui/ui_pdspec_page.cpp) through the real Ui, the real PdSpecSession and engine over the stub converter
// (tests/ui_stubs.cpp): Review arms and starts, Waiting and Running follow the session, BACK stops, Results lists a row per check,
// Detail opens one, a result is closed once and the page opens on Review again.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/qrshare.hpp"
#include "k2/ui/spec_row.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pdspec_page.hpp"
#include "k2/ui/ui_tools.hpp"
#include "fake_lcd.h"
#include "tier.hpp"
#include "test_util.h"
#include "ui_stubs.h"

using namespace k2;
namespace k2::report_card::hw { extern int k2_stub_run_full; }
namespace sc = pdspec;
using Stage = PdSpecPage::Stage;

namespace {

uint32_t g_now = 1000;

// A 5 / 9 / 15 / 20 V, 3 A charger (no PPS) on a monitor-equipped K2 whose stub converter follows every Request.
void fixture() {
    g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    g_stub.vbus_ceiling_mv = 20000;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 4; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300);
    g_stub.caps.pdos[2] = pd::decode_pdo((300u << 10) | 300);
    g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | 300);
    g_stub.caps.raw_header = 0x1181;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    g_stub.tc_arm_result = transcap::ArmResult::Busy;
    // The source the warm START re-attaches: the Ra detaches it, it returns and reads the presented cable at the Rd after a real 1500 ms gap.
    g_stub.model_ra = g_stub.ra_detach = true;
    g_stub.needs_gap = true; g_stub.clock = &g_now;
}

void run(Ui &ui, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 5) { g_now += 5; ui.tick(g_now); ui.store_poll(g_now, true); }   // the main loop's flash step after the tick
}
void press(Ui &ui, Button b, ButtonEvent e = ButtonEvent::Short) {
    g_now += 30;
    ui.on_button(b, e, g_now);
}
Ui &boot(std::unique_ptr<Ui> &h) {
    h = std::make_unique<Ui>();
    h->init(g_now);
    h->set_rotation(0, g_now);
    run(*h, 20);
    return *h;
}
PdSpecPage &open(Ui &ui) {
    ui.goto_page(uint8_t(Page::Lines), g_now);
    ui.push_menu(Menu::PdSpec, g_now + 10);
    run(ui, 120);
    return *ui.pd_spec_page();
}
std::string foot(Ui &ui) { return std::string(ui.pd_spec_page()->footer()); }
std::string ok_label(Ui &ui) { return ui.labels().b[int(Button::Ok)].shrt; }
std::string back_label(Ui &ui) { return ui.labels().b[int(Button::Back)].shrt; }

// Review -> START (two OK presses), then a few seconds of the run, then BACK stops it and the result opens.
void run_to_results(Ui &ui) {
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run(ui, 4000);
    press(ui, Button::Back);
    for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
    run(ui, 200);
}

void test_tools_entry() {
    CHECK_EQ(kToolPdSpec, 14);
    CHECK_EQ(tool_built(kToolPdSpec), true);
    CHECK_EQ(int(tool_menu(kToolPdSpec)), int(Menu::PdSpec));
}

void test_opens_on_review() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
    CHECK_EQ(int(p.stage()), int(Stage::Review));
    CHECK_EQ(p.armed(), false);
    CHECK_STR(ok_label(ui).c_str(), "Start");
    CHECK_EQ(foot(ui).empty(), true);
}

void test_arm_and_window() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    press(ui, Button::Ok);
    CHECK_EQ(p.armed(), true);
    CHECK_STR(ok_label(ui).c_str(), "Confirm");
    CHECK_EQ(ui.pd_spec().active(), false);
    run(ui, Ui::kConfirmWindowMs + 200);
    CHECK_EQ(p.armed(), false);                     // the window ran out
    CHECK_STR(ok_label(ui).c_str(), "Start");
    CHECK_EQ(ui.pd_spec().active(), false);
}

// Kit rule: any key but OK only disarms; the first BACK on an armed Review stays, the second leaves (as the charger test).
void test_back_disarms_first() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    press(ui, Button::Ok);
    CHECK_EQ(p.armed(), true);
    press(ui, Button::Back);
    run(ui, 60);
    CHECK_EQ(p.armed(), false);
    CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
    CHECK_EQ(int(p.stage()), int(Stage::Review));
    CHECK_STR(ok_label(ui).c_str(), "Start");
    CHECK_EQ(ui.pd_spec().active(), false);
    press(ui, Button::Ok);                          // + and - disarm too
    CHECK_EQ(p.armed(), true);
    press(ui, Button::Plus);
    CHECK_EQ(p.armed(), false);
    CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
    press(ui, Button::Back);                        // nothing armed: leaves
    run(ui, 60);
    CHECK_EQ(int(ui.menu()) != int(Menu::PdSpec), true);
}

void test_self_powered_arms_like_any_other() {
    fixture();
    g_stub.self_powered = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    press(ui, Button::Ok);
    CHECK_EQ(p.armed(), true);   // no refusal: the run skips what cuts VBUS (user, 2026-11-29)
}

void test_start_follow_stop() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    run(ui, 200);
    CHECK_EQ(ui.pd_spec().active(), true);
    CHECK_EQ(p.stage() == Stage::Running || p.stage() == Stage::Waiting, true);
    CHECK_EQ(ui.pd_timing_live(), true);           // the wait and the run refuse a screenshot
    run(ui, 4000);
    CHECK_EQ(int(p.stage()), int(Stage::Running));
    CHECK_EQ(ui.pd_timing_live(), true);
    CHECK_STR(back_label(ui).c_str(), "Stop");
    press(ui, Button::Back);                        // stops the run; the page stays and shows its end
    for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
    run(ui, 200);
    CHECK_EQ(ui.pd_spec().active(), false);
    CHECK_EQ(int(p.stage()), int(Stage::Results));
    CHECK_EQ(ui.pd_timing_live(), false);          // Results: screenshots allowed
    CHECK_EQ(p.tally(0) + p.tally(1) + p.tally(2) > 0, true);
    CHECK_STR(ok_label(ui).c_str(), "View");
    CHECK_STR(ui.labels().b[int(Button::Ok)].lng, "Share");   // held OK reads Share (kit held_label)
    CHECK_EQ(ui.pd_spec().result_ready(), true);
}

void test_rows_cover_every_check() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    run_to_results(ui);
    CHECK_EQ(int(p.stage()), int(Stage::Results));
    int sections = 0, units = 0;
    for (int i = 0; i < spectext::kPairRows; i++) {
        kit::ResultRowSpec r;
        p.result_row(i, r);
        CHECK_EQ(r.n >= 1 && r.n <= 2, true);
        for (int h = 0; h < r.n; h++) {
            const std::string_view label = h ? r.label2 : r.label;
            CHECK_EQ(label.empty(), false);
            CHECK_EQ(int(label.size()) * 6 <= kit::kResultPairLabelW - 6, true);
            CHECK_EQ(int(r.cells[h].label.size()) * 6 <= 104 - kit::kResultPairLabelW - 2, true);
            CHECK_EQ(h ? r.focus2 : r.focus, spectext::pair_item(i, h, true) == p.result_selected());
            units++;
        }
        if (r.section) sections++;
    }
    CHECK_EQ(units, PdSpecPage::kItems);
    CHECK_EQ(sections, 6);                          // six groups (CAPS .. EPR), a heading on each
    kit::ResultRowSpec r;
    p.result_row(spectext::kPairRows - 1, r);
    CHECK_STR(std::string(r.heading).c_str(), "EPR");
}

void test_results_navigation_and_toast() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    run_to_results(ui);
    CHECK_EQ(p.result_selected(), 0);
    press(ui, Button::Minus);
    CHECK_EQ(p.result_selected(), 0);               // the top stops
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    CHECK_EQ(p.result_selected(), 2);
    press(ui, Button::Ok);                          // the value and its limit, as a toast over the counter strip
    CHECK_EQ(int(p.stage()), int(Stage::Results));
    CHECK_EQ(ui.context().toast.active(g_now), true);
    CHECK_EQ(ui.context().toast.top, true);
    CHECK_EQ(ui.context().toast.view().empty(), false);
    press(ui, Button::Plus);
    CHECK_EQ(p.result_selected(), 3);
    for (int i = 0; i < PdSpecPage::kItems + 3; i++) press(ui, Button::Plus);
    CHECK_EQ(p.result_selected(), PdSpecPage::kItems - 1);
}

void dump(const char *frame, uint8_t rot);

// A status that stays ("Same as saved run x2") floats over the foot of the page: the grid ends above it, so the focused cell shows
// whole wherever the cursor is, the last row included.
void test_results_stay_clear_of_a_lasting_footer() {
    for (int rot = 0; rot < rotations(); rot++) {
        fixture(); g_now = 1000; stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(uint8_t(rot), g_now);
        PdSpecPage &p = open(ui);
        for (int n = 0; n < 2; n++) {
            CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
            for (int i = 0; i < 400 && ui.pd_spec().running(); i++) run(ui, 200);
            run(ui, 1000);
        }
        CHECK_EQ(int(p.stage()), int(Stage::Results));
        CHECK_STR(foot(ui).c_str(), "Same as saved run x2");
        // the pill's top in panel rows; the body is 240 rows, squeezed to 16..223 between the rails when they lie across
        const bool wide = rot % 2 != 0;
        const int pill = kFooterY - kToastH - kToastMarginBottom, pill_y = wide ? 16 + pill * 208 / 240 : pill;
        int under = 0, unseen = 0;
        for (int i = 0; i < PdSpecPage::kItems; i++) {
            run(ui, 60);
            int above = 0;
            for (int y = wide ? 16 : 0; y < (wide ? 224 : 240); y++)
                for (int x = wide ? 0 : 16; x < (wide ? 240 : 224); x++)
                    if (g_panel[y * 240 + x] == kFocusFill) (y < pill_y ? above : under)++;
            unseen += above < 300;
            press(ui, Button::Plus);
        }
        CHECK_EQ(p.result_selected(), PdSpecPage::kItems - 1);
        CHECK_EQ(under, 0);
        CHECK_EQ(unseen, 0);
        run(ui, 60);
        dump("results_same_last", uint8_t(rot));
    }
    stub_cards_reset();
}

// A run of a part of the families over a card's full run: Results says the full one stays.
void test_results_say_the_full_run_is_kept() {
    for (int rot = 0; rot < rotations(); rot++) {
        fixture(); g_now = 1000; stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(uint8_t(rot), g_now);
        PdSpecPage &p = open(ui);
        const auto part = [&] {
            CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
            for (int i = 0; i < 400 && ui.pd_spec().running(); i++) run(ui, 200);
            run(ui, 1000);
        };
        part();                                                    // the card, with this partial run
        static specsec::ToolWire full{};
        static std::size_t full_len = 0;
        specsec::ToolResult r{};                                   // the card's run becomes one of every family
        full_len = specsec::to_wire(r, full);
        const auto fill = [](void *, std::span<std::uint8_t> out) {
            std::memcpy(out.data(), full.data(), full_len);
            return full_len;
        };
        CHECK_EQ(int(report_card::hw::spec_section(ui.pd_spec().card_no(), fill, nullptr)), int(report_card::Err::Ok));
        part();
        CHECK_EQ(int(p.stage()), int(Stage::Results));
        CHECK_STR(foot(ui).c_str(), "Full run kept");
        dump("results_full_kept", uint8_t(rot));
    }
    stub_cards_reset();
}

// Long OK on Results opens the Share view with the run as a PD Spec record (the header from the session, the cells walked to the last
// byte); a short OK toasts the check.
void test_long_ok_shares_the_result() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    run_to_results(ui);
    CHECK_EQ(int(p.stage()), int(Stage::Results));
    press(ui, Button::Ok, ButtonEvent::Long);
    run(ui, 100);
    CHECK_COND(ui.menu() == Menu::Share);
    if (ui.menu() != Menu::Share) return;
    const SharePage *sp = &ui.share();
    CHECK_EQ(int(sp->type()), int(qrshare::Type::PdSpec));
    CHECK_EQ(int(sp->schema()), int(qrshare::kSchemaPdSpec));
    // The page holds the record as the opener built it, LZ4-packed when that saved a quarter: rebuild it for the walk.
    std::array<std::uint8_t, 600> raw{};
    const std::size_t n = ui.pd_spec().share_record(raw);
    const std::span<const std::uint8_t> rec{raw.data(), n};
    CHECK_EQ(sp->packed() ? sp->record().size() < n : std::equal(rec.begin(), rec.end(), sp->record().begin(), sp->record().end()), true);
    CHECK_EQ(rec.size() > 11, true);
    CHECK_EQ(int(rec[0]), int(specsec::rec::kVer));                 // the record version (cells by id, the matrix)
    CHECK_EQ(int(rec[1] & 0x7F), int(specsec::End::Cancelled));       // BACK stopped the run
    CHECK_EQ(int(rec[2]), int(ui.pd_spec().engine()->stop()));        // why: the stop code of a cut run
    CHECK_EQ(int(rec[3] | rec[4] << 8), int(ui.pd_spec().engine()->fam_mask()));
    CHECK_EQ(int(rec[8]), int(ui.pd_spec().engine()->heard_rev()));
    CHECK_EQ(int(rec[10]), int(specsec::rec::kFlagMatrix));          // a link record: no provenance
    // Every cell the engine judged, and only those, as the engine has it.
    specsec::rec::Index ix;
    CHECK_COND(specsec::rec::parse(rec.data(), rec.size(), ix));
    for (std::size_t id = 0; id < pdspec::kChecks; ++id) {
        const specsec::Cell want = specsec::cell_of(pdspec::Check(id), ui.pd_spec().engine()->agg(pdspec::Check(id)));
        CHECK_EQ(ix.has(id) != 0, want.verdict() != pdspec::Verdict::Pending);
        CHECK_COND(specsec::rec::cell(rec.data(), rec.size(), id) == want);
    }
    CHECK_COND(ui.share_rec().lent());   // built in the page arena's tail, given back when the view closes
    // A short OK on the result toasts the check; the page stays.
    ui.pop_menu(g_now);
    CHECK_COND(!ui.share_rec().lent());
    // The ports busy (here an inline interrogation): every menu is refused, so is the Share view, and the page says so.
    g_stub.twin_iq_busy = true;
    press(ui, Button::Ok, ButtonEvent::Long);
    run(ui, 100);
    CHECK_COND(ui.menu() == Menu::PdSpec);
    CHECK_COND(!ui.share_rec().lent());
    CHECK_COND(ui.pd_spec_page()->note() == "Busy. Share again soon");
    g_stub.twin_iq_busy = false;
    run(ui, 3000);
    run(ui, 100);
    press(ui, Button::Ok);
    CHECK_EQ(int(ui.pd_spec_page()->stage()), int(Stage::Results));
}

// BACK on Results closes the result; leaving and coming back opens Review, not the same result again.
void test_close_result_once() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    run_to_results(ui);
    ui.goto_page(uint8_t(Page::Home), g_now);       // away, the result unseen
    run(ui, 50);
    PdSpecPage &q = open(ui);
    CHECK_EQ(int(q.stage()), int(Stage::Results));  // an unclosed result shows again
    press(ui, Button::Back);
    CHECK_EQ(int(q.stage()), int(Stage::Review));
    ui.goto_page(uint8_t(Page::Home), g_now);
    run(ui, 50);
    PdSpecPage &r = open(ui);
    CHECK_EQ(int(r.stage()), int(Stage::Review));   // closed: Review
    (void)p;
}

// A run started elsewhere (the remote, the shell) shows on the page, and the page opens on a run going on.
void test_run_from_elsewhere() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    CHECK_EQ(int(ui.pd_spec().start(0, g_now)), int(sc::StartResult::Ok));
    run(ui, 400);
    CHECK_EQ(int(p.stage()), int(Stage::Running));
    ui.goto_page(uint8_t(Page::Home), g_now);
    run(ui, 50);
    PdSpecPage &q = open(ui);
    CHECK_EQ(int(q.stage()), int(Stage::Running));
    press(ui, Button::Back);
    for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
    run(ui, 200);
    CHECK_EQ(int(q.stage()), int(Stage::Results));
}

// A run holding the ports refuses START with the other tool's reason (nothing to confirm).
void test_refuses_while_busy() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    ui.pd_spec().start(0, g_now);                   // the run itself is the busy one
    run(ui, 400);
    ui.goto_page(uint8_t(Page::Home), g_now);
    run(ui, 50);
    CHECK_EQ(ui.pd_spec().active(), true);
    ui.pd_spec().cancel();
    for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
    (void)p;
}

// The copy tables are packed text: what reaches the glyph painter must be the words (a cell once drew "Fix\x..s").
std::string g_text;
void on_text(const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) {
    g_text.append(s);
    g_text.push_back('\n');
}
void test_cells_paint_plain_words() {
    fixture();
    g_stub.caps.valid = false;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    g_text.clear();
    trunc::set_text_hook(on_text);
    open(ui);
    run(ui, 400);
    trunc::set_text_hook(nullptr);
    CHECK_EQ(g_text.find("none yet") != std::string::npos, true);          // Review: no charger yet

    fixture();
    std::unique_ptr<Ui> h2; Ui &u2 = boot(h2);
    u2.set_rotation(3, g_now);                                             // landscape: the content starts at panel y 16
    open(u2);
    press(u2, Button::Ok); press(u2, Button::Ok);
    g_text.clear();
    trunc::set_text_hook(on_text);
    run(u2, 4000);
    trunc::set_text_hook(nullptr);
    CHECK_EQ(g_text.find("Fixed steps") != std::string::npos, true);       // Running: the family cell
    for (std::size_t i = 0; i < g_text.size(); ++i) {
        if (i + 1 < g_text.size() && uint8_t(g_text[i]) == 0xCE && uint8_t(g_text[i + 1]) == 0x94) { ++i; continue; }   // UTF-8 Δ
        CHECK_EQ(uint8_t(g_text[i]) < 0x80, true);
    }
    int lit = 0;                                                           // the last glyphs of "Fixed steps" (9th..11th) stayed on the panel
    for (int y = 20; y < 36; y++)
        for (int x = 6 + 8 * 8; x < 6 + 11 * 8; x++) lit += g_panel[y * LCD_WIDTH + x] != 0;
    CHECK_EQ(lit > 20, true);
    press(u2, Button::Back);
    for (int i = 0; i < 200 && u2.pd_spec().active(); i++) run(u2, 200);
}

// K2_DUMP=dir: every page of the tool in the four rotations (k2_pdspec_<frame>_r<rot>.panel; tools/panel2png.py).
void dump(const char *frame, uint8_t rot) {
    if (const char *dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_pdspec_%s_r%u.panel", dir, frame, unsigned(rot));
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
}
void settle(Ui &ui) {
    run(ui, 400);
    for (int more = 0; more < 40 && ui.painting(); ++more) run(ui, 20);
}

void seed_section(std::uint32_t fp, const char *name);

// Review with the "Last result" row: a short name (it shows in the tail) and the 20-character worst case (only the note has it).
void test_dump_last_result() {
    if (!std::getenv("K2_DUMP")) return;
    const char *names[2] = {"Anker IQ4", "Worst case 20 chars"};
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        for (int n = 0; n < 2; n++) {
            fixture();
            stub_cards_reset();
            seed_section(0x1000 + n, names[n]);
            std::unique_ptr<Ui> h; Ui &ui = boot(h);
            ui.set_rotation(rot, g_now);
            open(ui);
            settle(ui); dump(n ? "last_long" : "last_short", rot);
            press(ui, Button::Plus);
            settle(ui); dump(n ? "last_long_focus" : "last_short_focus", rot);
        }
    }
    stub_cards_reset();
}

void test_dump_renders() {
    if (!std::getenv("K2_DUMP")) return;
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        ui.goto_page(uint8_t(Page::Lines), g_now);
        ui.goto_page(uint8_t(kMenuPageBase + uint8_t(Menu::Tools)), g_now);
        for (int i = 0; i < 20; i++) press(ui, Button::Plus);   // down to the last row, PD Spec
        settle(ui); dump("tools", rot);
        ui.goto_page(uint8_t(Page::Lines), g_now);
        ui.push_menu(Menu::PdSpec, g_now + 10);
        settle(ui); dump("review", rot);
        press(ui, Button::Ok);
        settle(ui); dump("review_armed", rot);
        press(ui, Button::Ok);
        run(ui, 300); settle(ui); dump("running_a", rot);
        run(ui, 3500); settle(ui); dump("running_b", rot);
        press(ui, Button::Back);
        for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
        settle(ui); dump("results", rot);
        ui.set_pressed(Button::Ok, true, g_now);           // OK held: the slot reads Share
        run(ui, 20); dump("results_held", rot);        ui.set_pressed(Button::Ok, false, g_now);
        run(ui, 300); settle(ui);
        for (int i = 0; i < 14; i++) press(ui, Button::Plus);
        settle(ui); dump("results_scrolled", rot);
        press(ui, Button::Ok);
        settle(ui); dump("toast", rot);
        press(ui, Button::Plus);
        settle(ui); dump("toast_next", rot);
        {   // a run whose small PPS steps sent PS_RDY at 30-39 ms: P60 passes (the USB-IF source test's 327 ms), P61 reads a note
            auto& rdy = const_cast<sc::Agg&>(ui.pd_spec().engine()->agg(sc::Check::PpsPsRdy));
            auto& note = const_cast<sc::Agg&>(ui.pd_spec().engine()->agg(sc::Check::PpsRdySpec));
            rdy = {}; rdy.n = 508; rdy.worst = 92000; rdy.hi = 277000; rdy.skip = sc::Skip::None;
            note = {}; note.n = 506; note.fails = 15; note.worst = 39000; note.hi = 27000; note.skip = sc::Skip::None;
            CHECK_COND(specsec::cell_of(sc::Check::PpsPsRdy, rdy).verdict() == sc::Verdict::Pass);
            CHECK_COND(specsec::cell_of(sc::Check::PpsRdySpec, note).verdict() == sc::Verdict::Unverified);
        }
        for (int i = 0; i < 16; i++) press(ui, Button::Plus);   // the PPS group: P60 and the P61 note row under it
        settle(ui); dump("results_pps", rot);
        {   // a large step 1 ms over 277.0 ms, inside the 2 ms wire allowance: a marginal note ("278ms"), never a fail
            auto& rdy = const_cast<sc::Agg&>(ui.pd_spec().engine()->agg(sc::Check::PpsPsRdy));
            rdy = {}; rdy.n = 508; rdy.fails = 3; rdy.worst = 278000; rdy.worst_failed = true; rdy.hi = 277000; rdy.skip = sc::Skip::None;
            CHECK_COND(specsec::cell_of(sc::Check::PpsPsRdy, rdy).verdict() == sc::Verdict::Unverified);
            ui.goto_page(uint8_t(Page::Lines), g_now);
            g_text.clear();
            trunc::set_text_hook(on_text);
            PdSpecPage& pm = open(ui);
            settle(ui);
            for (int i = 0; i < 60 && g_text.find("278ms") == std::string::npos; i++) { press(ui, Button::Plus); settle(ui); }
            trunc::set_text_hook(nullptr);
            CHECK_COND(g_text.find("278ms") != std::string::npos);
            CHECK_COND(pm.tally_note() > 0);
            dump("results_marginal", rot);
        }
    }
    // Waiting (no capabilities yet) and the self-powered refusal.
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        fixture();
        g_stub.caps.valid = false; g_stub.pm.vbus_mv = 0;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        PdSpecPage &p = open(ui);
        press(ui, Button::Ok); press(ui, Button::Ok);
        run(ui, 600); settle(ui); dump("waiting", rot);
        press(ui, Button::Back);
        for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
        (void)p;
        fixture();
        g_stub.self_powered = true;
        std::unique_ptr<Ui> h2; Ui &u2 = boot(h2);
        u2.set_rotation(rot, g_now);
        open(u2);
        press(u2, Button::Ok);
        settle(u2); dump("self_powered", rot);
    }
}

// A card with a PD SPEC section on it (the store as the run leaves it): the section of a finished run, a few cells failed.
void seed_section(std::uint32_t fp, const char *name) {
    namespace rc = report_card;
    specsec::ToolResult r;
    r.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        r.cells[i] = specsec::make_cell(i % 3 == 1 ? sc::Verdict::Fail : sc::Verdict::Pass, sc::Skip::None, i % 3 == 1 ? 2 : 0, std::int16_t(i));
    std::array<std::uint8_t, specsec::kToolWireBytes> wbuf{};
    const std::span<const std::uint8_t> w(wbuf.data(), specsec::to_wire(r, wbuf));
    rc::Card c{};
    c.id = {fp, 0x2B05, 0x1234};
    c.num_pdos = 4;
    rc::set_name(c, name);
    CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
    rc::Card seed = c;
    CHECK_EQ(int(rc::hw::put_spec(seed, w)), int(rc::Err::Ok));
}

// "Last result": no row while no card has a section; the row appears when one is stored (also with the page open), Plus focuses it, OK
// opens that card on its section and BACK comes back to Review.
void test_last_result_row() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecPage &p = open(ui);
    CHECK_EQ(p.has_last(), false);
    CHECK_STR(ui.labels().b[int(Button::Plus)].shrt, "Dn");   // START, then the Unlocks row
    CHECK_STR(ui.labels().b[int(Button::Minus)].shrt, "Up");
    press(ui, Button::Plus);
    CHECK_EQ(p.last_focused(), false);              // nothing to focus below Unlocks
    CHECK_EQ(p.unlocks_focused(), true);
    CHECK_STR(ok_label(ui).c_str(), "Toggle");
    press(ui, Button::Plus);
    CHECK_EQ(p.unlocks_focused(), true);            // the last row of a list without a result
    press(ui, Button::Minus);
    CHECK_EQ(p.unlocks_focused(), false);
    seed_section(0x1111, "First charger");
    run(ui, 120);
    CHECK_EQ(p.has_last(), true);                   // a section stored while the page is open
    CHECK_STR(std::string(p.last_title()).c_str(), "First charger");
    seed_section(0x2222, "Second charger");
    run(ui, 120);
    CHECK_STR(std::string(p.last_title()).c_str(), "Second charger");   // the newest
    seed_section(0x1111, "First charger");          // a repeat run on the first card joins it and is the newest again
    run(ui, 120);
    CHECK_STR(std::string(p.last_title()).c_str(), "First charger");
    seed_section(0x2222, "Second charger");
    run(ui, 120);
    CHECK_STR(std::string(p.last_title()).c_str(), "Second charger");
    CHECK_EQ(p.last_focused(), false);
    CHECK_STR(ok_label(ui).c_str(), "Start");
    CHECK_STR(ui.labels().b[int(Button::Plus)].shrt, "Dn");
    press(ui, Button::Plus);
    run(ui, 60);
    CHECK_EQ(p.unlocks_focused(), true);
    press(ui, Button::Plus);
    run(ui, 60);
    CHECK_EQ(p.last_focused(), true);
    CHECK_EQ(p.unlocks_focused(), false);
    CHECK_STR(ok_label(ui).c_str(), "Open");
    press(ui, Button::Minus);
    press(ui, Button::Minus);
    run(ui, 60);
    CHECK_EQ(p.last_focused(), false);
    CHECK_EQ(p.unlocks_focused(), false);
    CHECK_STR(ok_label(ui).c_str(), "Start");
    press(ui, Button::Ok);                          // START arms as before
    CHECK_EQ(p.armed(), true);
    press(ui, Button::Plus);                        // any other key disarms; Plus also moves the focus
    press(ui, Button::Plus);
    run(ui, 60);
    CHECK_EQ(p.armed(), false);
    CHECK_EQ(p.last_focused(), true);
    CHECK_EQ(ui.pd_spec().active(), false);
    press(ui, Button::Ok);                          // OK on the row opens it
    run(ui, 120);
    CHECK_EQ(int(ui.menu()), int(Menu::Cards));
    CardsPage *cp = ui.cards_page();
    CHECK_EQ(cp != nullptr, true);
    if (cp) CHECK_EQ(int(cp->mode()), int(CardsPage::Mode::Spec));
    press(ui, Button::Back);                        // BACK leaves the pinned section: PD Spec, not the card list
    run(ui, 120);
    CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
    CHECK_EQ(int(ui.pd_spec_page()->stage()), int(Stage::Review));
    CHECK_EQ(ui.pd_spec().active(), false);
    // A deleted card takes its row along: the next newest section shows, and none at all hides the row.
    PdSpecPage &pr = *ui.pd_spec_page();
    {
        std::uint16_t nums[4] = {};
        const std::size_t n = report_card::hw::numbers(nums);
        CHECK_EQ(n, size_t(2));
        CHECK_EQ(int(report_card::hw::remove(nums[0])), int(report_card::Err::Ok));   // the newest card
        run(ui, 120);
        CHECK_EQ(pr.has_last(), true);
        CHECK_STR(std::string(pr.last_title()).c_str(), "First charger");
        CHECK_EQ(int(report_card::hw::remove(nums[1])), int(report_card::Err::Ok));
        run(ui, 120);
        CHECK_EQ(pr.has_last(), false);
        CHECK_EQ(pr.last_focused(), false);
        CHECK_STR(ui.labels().b[int(Button::Plus)].shrt, "Dn");
        seed_section(0x1111, "First charger");
        seed_section(0x2222, "Second charger");
    }
    // After a restart (a fresh Ui over the same store) the row is still there.
    std::unique_ptr<Ui> h2; Ui &u2 = boot(h2);
    PdSpecPage &p2 = open(u2);
    CHECK_EQ(p2.has_last(), true);
    CHECK_STR(std::string(p2.last_title()).c_str(), "Second charger");
}

}  // namespace

// The revision claim: the line over the grid and the Claim row first in CAPS (OK: the first rule missed). K2_DUMP: each state in the
// four rotations (claim_meets: an R3.2 answer; claim_missed: a list out of order; claim_header: no answer; claim_none: caps not run).
void test_claim_line_and_row() {
    struct Case { const char* name; bool answer; bool swap; uint32_t mask; const char* line; const char* toast; };
    const Case cases[] = {
        {"claim_meets", true, false, 1u << int(sc::Family::Pps), "Claims R3.2 (Revision): meets", nullptr},
        {"claim_missed", true, true, 1u << int(sc::Family::Pps), "Claims R3.2 (Revision): 1 missed", nullptr},
        {"claim_header", false, false, 1u << int(sc::Family::Pps), "Claims R3.0 (header): meets", nullptr},
        {"claim_none", false, false, (1u << int(sc::Family::Pps)) | sc::kFamNew, "No claim. Caps not judged", "Skipped: "},
    };
    for (const Case& k : cases)
        for (uint8_t rot = 0; rot < rotations(); rot++) {
            fixture(); g_now = 1000; stub_cards_reset();
            if (k.answer) { g_stub.source_revision.valid = true; g_stub.source_revision.rev_major = 3; g_stub.source_revision.rev_minor = 2; }
            if (k.swap) std::swap(g_stub.caps.pdos[1], g_stub.caps.pdos[2]);   // 15 V before 9 V: out of order at every revision
            std::unique_ptr<Ui> h; Ui &ui = boot(h);
            ui.set_rotation(rot, g_now);
            PdSpecPage &p = open(ui);
            CHECK_EQ(int(ui.pd_spec().start(k.mask, g_now)), int(sc::StartResult::Ok));
            for (int i = 0; i < 400 && ui.pd_spec().running(); i++) run(ui, 200);
            run(ui, 600);
            settle(ui);
            CHECK_EQ(int(p.stage()), int(Stage::Results));
            StrBuf<40> t;
            spectext::claim_line(t, p.claim());
            CHECK_STR(std::string(t.view()).c_str(), k.line);
            kit::ResultRowSpec r;
            p.result_row(0, r);
            { char d[16]; CHECK_STR(std::string(k2::strpack::unpack(r.label, d)).c_str(), "Claim"); }   // packed or not, as the dictionary has it
            CHECK_EQ(r.section, true);
            CHECK_STR(std::string(r.heading).c_str(), "CAPS");
            p.result_row(1, r);
            CHECK_EQ(r.section, false);   // the PDO order row stays under the Claim row's heading
            CHECK_EQ(p.result_selected(), 0);
            press(ui, Button::Ok);
            CHECK_EQ(ui.context().toast.active(g_now), true);
            const std::string toast(ui.context().toast.view());
            if (k.toast) CHECK_EQ(toast.rfind(k.toast, 0), 0u);
            if (k.swap) CHECK_EQ(toast.rfind("Order rule: ", 0), 0u);
            if (rot == 0) std::printf("  %s: \"%s\" / toast \"%s\"\n", k.name, std::string(t.view()).c_str(), toast.c_str());
            run(ui, 4000);   // the toast gone: the page as it rests
            dump(k.name, rot);
        }
    stub_cards_reset();
}

// A Done run whose run file the store refuses for room: the section is on the card, the footer says the run was not kept (a Caution
// line, never silent). K2_DUMP: the Results page with that footer in the four rotations.
void test_run_file_refused_footer() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        fixture(); g_now = 50000000; stub_cards_reset();   // far from the stub's systick: the give-up clock runs on the poll's time only
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        PdSpecPage &p = open(ui);
        report_card::hw::k2_stub_run_full = 1;
        CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 400 && ui.pd_spec().running(); i++) run(ui, 200);
        run(ui, 600);
        CHECK_EQ(int(ui.pd_spec().save()), int(PdSpecSession::Save::Partial));
        CHECK_EQ(int(p.stage()), int(Stage::Results));
        CHECK_STR(foot(ui).c_str(), "Storage full. Run unsaved");
        settle(ui);
        CHECK_STR(foot(ui).c_str(), "Storage full. Run unsaved");
        CHECK_EQ(int(ui.pd_spec().save()), int(PdSpecSession::Save::Partial));
        dump("run_unsaved", rot);
    }
    report_card::hw::k2_stub_run_full = 0;
    stub_cards_reset();
}

// A charger with no scan keeps its run (since 2026-12-19: no "Run a charger test first" footer); a re-run with the saved run's outcome is
// counted (Ok tone).
void test_run_kept_footers() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        fixture(); g_now = 1000; stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        open(ui);
        const auto run_once = [&] {
            CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
            for (int i = 0; i < 400 && ui.pd_spec().running(); i++) run(ui, 200);
            run(ui, 600);
            settle(ui);
        };
        run_once();
        CHECK_EQ(int(ui.pd_spec().save()), int(PdSpecSession::Save::Saved));
        CHECK_STR(foot(ui).c_str(), "");
        dump("run_saved", rot);
        run_once();
        CHECK_EQ(int(ui.pd_spec().save()), int(PdSpecSession::Save::Same));
        CHECK_STR(foot(ui).c_str(), "Same as saved run x2");
        dump("run_same", rot);
    }
    stub_cards_reset();
}

// ---- the list warning (START found the charger's list differing from its card's last run) ----------------------------------------------

void set_known_charger() {
    g_stub.vdm.identity.valid = true; g_stub.vdm.identity.vid = 0x2717; g_stub.vdm.identity.pid = 0x1234;
    g_stub.ext.caps_ext.valid = true;
}

// A charger that adds a PDO ~0.4 s after the attach (UGREEN 65W, hardware 2026-12-09: 6 PDOs, then 7 with the AVS) sends the shorter list
// first. The run plans and judges the settled list, so its section and run file go to that list's card: one card, the run saved in full.
static void long_list() { g_stub.caps.num_pdos = 4; g_stub.caps.rx_count++; }    // the fixture's 5/9/15/20 V
static void short_list() { g_stub.caps.num_pdos = 3; g_stub.caps.rx_count++; }   // 20 V not listed yet
void test_save_keys_on_the_settled_list() {
    fixture(); g_now = 1000; stub_cards_reset(); set_known_charger();
    g_stub.accept_requests = true;
    std::unique_ptr<Ui> h; Ui &u = boot(h);
    u.pd_spec().set_cable(sc::kPickOff);
    // the charger's card, with a charger test, made from the settled (long) list
    long_list();
    CHECK_EQ(int(u.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
    for (int i = 0; i < 400 && u.pd_spec().running(); i++) run(u, 200);
    run(u, 600);
    CHECK_EQ(int(u.pd_spec().save()), int(PdSpecSession::Save::Saved));
    const std::uint16_t card = u.pd_spec().card_no();
    report_card::Card c;
    CHECK_EQ(report_card::hw::get(card, c), true);
    c.group[0].verdict = report_card::GV::Pass;
    CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    // a new attach: the short list first, the long one 400 ms later (inside the start's settle window)
    short_list();
    CHECK_EQ(int(u.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
    run(u, 400);
    long_list();
    for (int i = 0; i < 400 && u.pd_spec().running(); i++) run(u, 200);
    run(u, 600);
    CHECK_EQ(int(u.pd_spec().save()), int(PdSpecSession::Save::Same));   // the settled list's card: the same outcome as its saved run, counted
    CHECK_EQ(u.pd_spec().card_no(), card);
    std::uint16_t nums[4] = {};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);   // no card from the short list
    stub_cards_reset();
}

// A PD Spec save records its own build and cable seen in the section (no spoof, no e-marker: not read).
void test_save_records_provenance() {
    fixture(); g_now = 1000; stub_cards_reset(); set_known_charger();
    std::unique_ptr<Ui> h; Ui &u = boot(h);
    u.pd_spec().set_cable(sc::kPickOff);
    CHECK_EQ(int(u.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
    for (int i = 0; i < 400 && u.pd_spec().running(); i++) run(u, 200);
    run(u, 600);
    CHECK_EQ(int(u.pd_spec().save()), int(PdSpecSession::Save::Saved));
    std::uint16_t nums[4] = {};
    std::array<std::uint8_t, k2::provenance::kBytes> rec{};
    k2::provenance::Prov p;
    CHECK_EQ(report_card::hw::numbers(nums) == 1u && report_card::hw::prov_of(nums[0], rec, true) && k2::provenance::decode(rec, p), true);
    CHECK_EQ(int(p.seen), int(k2::provenance::Seen::NotRead));
    CHECK_EQ(p.fw.iter, 3u); CHECK_EQ(p.fw.known, true);
    CHECK_EQ(report_card::hw::prov_of(nums[0], rec), false);   // the charger-test part never ran
    // the standalone result blob ends with the same record
    std::vector<std::uint8_t> blob(u.pd_spec().blob_len());
    CHECK_EQ(u.pd_spec().result_read(0, blob), blob.size());
    k2::provenance::Prov q;
    CHECK_EQ(blob.size() > k2::provenance::kBytes &&
                 k2::provenance::decode(std::span<const std::uint8_t>(blob).last(k2::provenance::kBytes), q), true);
    CHECK_EQ(q == p, true);
}

// A card with a PD Spec result for the charger (the fixture's 20 V 3 A list), then a new boot whose charger offers 20 V at 2.25 A.
Ui &warn_scene(std::unique_ptr<Ui> &h, uint8_t rot) {
    fixture(); g_now = 1000; stub_cards_reset(); set_known_charger();
    {
        std::unique_ptr<Ui> first; Ui &u = boot(first);
        u.pd_spec().set_cable(sc::kPickOff);
        CHECK_EQ(int(u.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 400 && u.pd_spec().running(); i++) run(u, 200);
        run(u, 600);
        CHECK_EQ(int(u.pd_spec().save()), int(PdSpecSession::Save::Saved));
    }
    fixture(); g_now = 1000; set_known_charger();
    g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | 225);
    Ui &ui = boot(h);
    ui.set_rotation(rot, g_now);
    ui.pd_spec().set_cable(sc::kPickOff);
    open(ui);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    settle(ui);
    return ui;
}

void test_list_warning_stage() {
    std::unique_ptr<Ui> h; Ui &ui = warn_scene(h, 0);
    PdSpecPage &p = *ui.pd_spec_page();
    CHECK_EQ(int(p.stage()), int(Stage::Warning));
    CHECK_EQ(ui.pd_spec().list_held(), true);
    CHECK_EQ(ui.pd_spec().running(), false);
    CHECK_EQ(ui.pd_timing_busy(), true);                  // store reads wait for the held run ...
    CHECK_EQ(ui.pd_timing_live(), false);                 // ... a screenshot of the warning is allowed
    CHECK_STR(ok_label(ui).c_str(), "Start");
    CHECK_STR(foot(ui).c_str(), "");                    // the hint is a line of the band, not a pill
    run(ui, 3000);
    CHECK_EQ(int(p.stage()), int(Stage::Warning));        // it waits for the user
    press(ui, Button::Plus);
    CHECK_STR(ok_label(ui).c_str(), "Cancel");
    press(ui, Button::Ok);                                // Cancel: Review, nothing started
    settle(ui);
    CHECK_EQ(int(p.stage()), int(Stage::Review));
    CHECK_EQ(ui.pd_spec().list_held(), false);
    CHECK_EQ(ui.pd_spec().active(), false);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(p.stage()), int(Stage::Warning));
    press(ui, Button::Back);                              // BACK cancels too
    CHECK_EQ(int(p.stage()), int(Stage::Review));
    CHECK_EQ(ui.pd_spec().active(), false);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(p.stage()), int(Stage::Warning));
    ui.pd_spec().cancel();                                // stopped elsewhere (the remote): the page follows
    run(ui, 100);
    CHECK_EQ(int(p.stage()), int(Stage::Review));
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(p.stage()), int(Stage::Warning));
    press(ui, Button::Ok);                                // Start anyway: the run
    run(ui, 300);
    CHECK_EQ(int(p.stage()), int(Stage::Running));
    CHECK_EQ(ui.pd_spec().running(), true);
    CHECK_STR(back_label(ui).c_str(), "Stop");
    press(ui, Button::Back);
    for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
    // leaving the page while it holds gives the START up
    run(ui, 400);
    press(ui, Button::Back);
    run(ui, 100);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(p.stage()), int(Stage::Warning));
    ui.goto_page(uint8_t(Page::Lines), g_now);
    run(ui, 100);
    CHECK_EQ(ui.pd_spec().list_held(), false);
    CHECK_EQ(ui.pd_spec().active(), false);
}

// Verify Engine::live() + enriched Running UI (target chip, phase/limit, bounds, HeroTail, live grid) and Results (4-col P/N/F/S, summary, where-toast).
void test_enriched_running_and_results() {
    for (uint8_t rot : {uint8_t{0}, uint8_t{3}}) {
        fixture(); g_now = 1000; stub_cards_reset();
        g_stub.accept_requests = true;
        g_stub.caps.num_pdos = 5;
        // PDO 5: PPS 3.3-21 V 3.0 A (APDO raw: (0x3 << 30) | (210 << 17) | (33 << 8) | 60)
        g_stub.caps.pdos[4] = pd::decode_pdo((3u << 30) | (210u << 17) | (33u << 8) | 60u);
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        ui.pd_spec().set_cable(sc::kPickOff);
        PdSpecPage &p = open(ui);
        CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
        // Advance past CapsWait (1000 ms) into Pps family Entry/Sweep
        run(ui, 1600);
        CHECK_EQ(int(p.stage()), int(Stage::Running));
        const sc::Engine *e = ui.pd_spec().engine();
        CHECK_COND(e != nullptr && e->running());
        const sc::Engine::Live lv = e->live();
        CHECK_COND(lv.phase != sc::Engine::PhaseKind::None);
        CHECK_EQ(lv.target_mv > 0, true);
        CHECK_EQ(lv.band_hi > lv.band_lo, true);
        // Advance into the PPS pass steps and inspect painted text + HeroTail
        for (int i = 0; i < 200 && e->running() && (e->live().phase == sc::Engine::PhaseKind::Setup || e->live().phase == sc::Engine::PhaseKind::Probe); ++i)
            run(ui, 100);
        g_stub.pm.vbus_mv = static_cast<int32_t>(e->live().target_mv) + 23;
        p.invalidate();
        g_text.clear();
        trunc::set_text_hook(on_text);
        run(ui, 300);
        trunc::set_text_hook(nullptr);
        CHECK_EQ(g_text.find("PPS and AVS") != std::string::npos, true);
        CHECK_EQ(g_text.find("A max") == std::string::npos, true);   // no limit word on Running (2026-12-15): nothing is loaded
        settle(ui);
        dump("running_pps", rot);

        // Stop and verify Results enrichment: the strip with its noted slot, summary line, and OK toast with put_where on Unverified / Fail
        press(ui, Button::Back);
        for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
        settle(ui);
        CHECK_EQ(int(p.stage()), int(Stage::Results));
        // Seed an AcceptTime fail with PDO 1 -> 4 and an Unverified PpsSettle cell to test 4-col + where-toast
        auto &acc = const_cast<sc::Agg &>(e->agg(sc::Check::AcceptTime));
        acc = {}; acc.n = 12; acc.fails = 2; acc.worst = 22000; acc.hi = 17000; acc.a = 1; acc.b = 4; acc.skip = sc::Skip::None;
        auto &ps = const_cast<sc::Agg &>(e->agg(sc::Check::PpsSettle));
        ps = {}; ps.n = 10; ps.worst = 19000; ps.hi = 25000; ps.a = 5 | (1 << 4); ps.b = 90; ps.skip = sc::Skip::None;
        // Re-open Results via enter() so count() recomputes tally_note_ and res_sig_, capturing full painted text
        ui.goto_page(uint8_t(Page::Lines), g_now);
        g_text.clear();
        trunc::set_text_hook(on_text);
        PdSpecPage &p2 = open(ui);
        settle(ui);
        trunc::set_text_hook(nullptr);
        CHECK_EQ(p2.tally_note() > 0, true);
        CHECK_EQ(g_text.find("FAIL") != std::string::npos, true);
        // the strip's amber noted slot: its count drawn on its own (no letter since the strip, 2026-12-15)
        CHECK_EQ(g_text.find("\n" + std::to_string(p2.tally_note()) + "\n") != std::string::npos, true);
        dump("results_rich", rot);

        // Navigate to AcceptTime (CAPS = Claim + 5 checks -> index 6) and press OK: toast should name PDO 1 to 4
        while (p2.result_selected() < 6) press(ui, Button::Plus);
        press(ui, Button::Ok);
        CHECK_EQ(ui.context().toast.active(g_now), true);
        CHECK_EQ(std::string(ui.context().toast.view()).find("PDO 1 to 4") != std::string::npos, true);
    }
    // 20-char summary ("STOP  1000pt  100:00") + "  EPR" (5 chars) must omit "EPR" rather than truncating past 24 chars
    {
        fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.pd_spec().set_cable(sc::kPickEpr);
        open(ui);
        CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 40 && !(ui.pd_spec().engine() && ui.pd_spec().engine()->running()); ++i) run(ui, 100);
        const sc::Engine *e = ui.pd_spec().engine();
        CHECK_COND(e != nullptr && e->running());
        g_now += 6000000u;
        run(ui, 200);
        if (ui.pd_spec().active()) press(ui, Button::Back);
        for (int i = 0; i < 200 && ui.pd_spec().active(); i++) run(ui, 200);
        const_cast<sc::Agg &>(e->agg(sc::Check::PpsPsRdy)).fails = 500;
        ui.goto_page(uint8_t(Page::Lines), g_now);
        g_text.clear();
        trunc::set_text_hook(on_text);
        PdSpecPage &p2 = open(ui);
        settle(ui);
        trunc::set_text_hook(nullptr);
        CHECK_EQ(int(p2.stage()), int(Stage::Results));
        CHECK_EQ(g_text.find("pt  100:") != std::string::npos, true);
        CHECK_EQ(g_text.find("100:00  EPR") == std::string::npos, true);
    }
    stub_cards_reset();
}

// The warning in four rotations (K2_DUMP): the alert band, the two lines and the two choices.
void test_dump_list_warning() {
    if (!std::getenv("K2_DUMP")) return;
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        std::unique_ptr<Ui> h; Ui &ui = warn_scene(h, rot);
        settle(ui); dump("list_warn", rot);
        press(ui, Button::Plus);
        settle(ui); dump("list_warn_cancel", rot);
    }
}

// Review's Unlocks row flips with OK and START carries it; a START of several runs ends on the Lists page, one row per run: OK opens the run
// in RAM on Results (BACK returns to Lists) and an earlier run on its card. K2_DUMP: Review with the row and Lists in four rotations.
void test_unlocks_and_lists() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        fixture(); g_now = 50000000; stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        PdSpecPage &p = open(ui);
        press(ui, Button::Plus);
        press(ui, Button::Ok);                          // the toggle
        run(ui, 60);
        CHECK_EQ(p.unlocks_focused(), true);
        CHECK_EQ(ui.pd_spec().unlocks(), false);        // a START carries it, nothing is running now
        dump("review_unlocks", rot);
        press(ui, Button::Minus);
        press(ui, Button::Ok);
        press(ui, Button::Ok);                          // arm, then START: every family with the passes
        run(ui, 60);
        CHECK_EQ(ui.pd_spec().unlocks(), true);
        ui.pd_spec().cancel();
        run(ui, 600);
        ui.pd_spec().cancel();
        press(ui, Button::Back);
        run(ui, 120);
    }
    for (uint8_t rot = 0; rot < rotations(); rot++) {   // a list change in the run: two runs, two rows
        fixture(); g_now = 50000000; stub_cards_reset();
        g_stub.ext.caps_ext.valid = true;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        ui.set_rotation(rot, g_now);
        PdSpecPage &p = open(ui);
        CHECK_EQ(int(ui.pd_spec().start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
        run(ui, 3000);
        g_stub.caps.pdos[3] = pd::decode_pdo((240u << 10) | 300);   // 20 V -> 12 V
        ++g_stub.caps.rx_count;
        for (int i = 0; i < 3000 && (ui.pd_spec().active() || p.stage() != Stage::Lists); i++) { run(ui, 100); if (p.stage() == Stage::Lists && !ui.pd_spec().active()) break; }
        run(ui, 400);
        CHECK_EQ(int(ui.pd_spec().run_rows()), 2);
        CHECK_EQ(int(p.stage()), int(Stage::Lists));
        CHECK_EQ(p.list_selected(), 1);
        kit::RowSpec r0, r1;
        p.list_row(0, r0);
        CHECK_STR(std::string(r0.text).c_str(), "20V 3A");
        CHECK_COND(r0.state == uint8_t(kit::Verdict::Pass) || r0.state == uint8_t(kit::Verdict::Fail));
        p.list_row(1, r1);
        CHECK_STR(std::string(r1.text).c_str(), "15V 3A");   // the 12 V list: its best fixed offer is the 15 V one
        dump("lists", rot);
        press(ui, Button::Ok);                         // the last run is the one in RAM
        run(ui, 120);
        CHECK_EQ(int(p.stage()), int(Stage::Results));
        press(ui, Button::Back);
        run(ui, 60);
        CHECK_EQ(int(p.stage()), int(Stage::Lists));
        press(ui, Button::Minus);
        press(ui, Button::Ok);                         // the first run: its card
        run(ui, 120);
        CHECK_EQ(int(ui.menu()), int(Menu::Cards));
        press(ui, Button::Back);
        run(ui, 120);
        CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
        CHECK_EQ(int(ui.pd_spec_page()->stage()), int(Stage::Lists));
        press(ui, Button::Back);                       // BACK closes the result
        run(ui, 60);
        CHECK_EQ(int(ui.pd_spec_page()->stage()), int(Stage::Review));
    }
}

int main() {
    test_unlocks_and_lists();
    test_dump_last_result();
    test_save_records_provenance();
    test_save_keys_on_the_settled_list();
    test_dump_renders();
    test_cells_paint_plain_words();
    test_enriched_running_and_results();
    test_tools_entry();
    test_opens_on_review();
    test_arm_and_window();
    test_back_disarms_first();
    test_self_powered_arms_like_any_other();
    test_start_follow_stop();
    test_rows_cover_every_check();
    test_results_navigation_and_toast();
    test_results_stay_clear_of_a_lasting_footer();
    test_results_say_the_full_run_is_kept();
    test_long_ok_shares_the_result();
    test_close_result_once();
    test_run_from_elsewhere();
    test_claim_line_and_row();
    test_run_file_refused_footer();
    test_run_kept_footers();
    test_refuses_while_busy();
    test_last_result_row();
    test_list_warning_stage();
    test_dump_list_warning();
    return test_report("test_ui_pdspec_tool");
}
