// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > Report cards: the row / card text (pure) and the page through the real Ui over the RAM card store.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "card_fixtures.h"
#include "card_steps_fixture.h"
#include "fake_lcd.h"
#include "k2/chargertest/report_card_hw.hpp"
#include "test_util.h"
#include "k2/core/strpack.hpp"
#include "k2/ui/spec_row.hpp"
#include "k2/ui/ui.hpp"
#include "ui_stubs.h"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/core/scratch.hpp"
#include <optional>

using namespace k2;
namespace rc = report_card;
namespace ct = charger_test;

static rc::Card make_card(uint32_t fp, const char *name, uint16_t vid = 0, uint16_t pid = 0) {
    rc::Card c;
    c.id = {fp, vid, pid};
    c.num_pdos = 5; c.spec_rev = 2; c.boots = 4; c.fw = 0x0FF2C610; c.uptime_s = 300;
    c.group[0] = {rc::GV::Pass, 20000, 0, 0};
    c.group[1] = {rc::GV::Pass, 12000, 0, 0};                                  // QC2
    c.group[2] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};           // QC3
    c.group[4] = {rc::GV::Skip, 0, 0, uint8_t(ct::Reason::NoOffer)};           // AFC
    c.n_ranges = 2;
    c.range[0] = {uint8_t(ct::Algorithm::Pps), 0, 33, 210, 200, 130};
    c.range[1] = {uint8_t(ct::Algorithm::SprAvs), 0, 150, 280, 280, 0};
    c.handover = ct::HandoverOutcome::FellBack; c.handover_ds = 32;
    if (name) rc::set_name(c, name);
    return c;
}

static void test_text() {
    StrBuf<24> s;
    rc::Card c = make_card(0x1A2B3C4D, "Anker 735");
    cards_title_text(c, s);
    CHECK_STR(s.view().data(), "Anker 735");
    StrBuf<32> n;
    c = make_card(0x1A2B3C4D, nullptr, 0x0B05, 0x1234);
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), "0B05:1234");
    c = make_card(0x1A2B3C4D, nullptr);
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), "#1A2B3C4D");
    c = make_card(0x1A2B3C4D, "A very long name 20ch");   // stored 20 characters long: the list row's name box holds it uncut
    s.clear(); cards_title_text(c, s);
    CHECK_EQ(int(s.view().size()), 20);
    CHECK_EQ(int(s.view().size() * kSmall.adv <= size_t(kit::kTailIconX0 - 4 - kit::kMarkX)), 1);
    c.boots = 27;

    c = make_card(0x1A2B3C4D, nullptr, 0x0B05, 0x1234);
    StrBuf<32> t;
    cards_range_text(c.range[0], t);
    CHECK_STR(t.view().data(), "3.3-21V");
    StrBuf<16> m;
    cards_range_status_text(c, c.range[0], m);                  // failed at 13 V after passing up to 20 V
    CHECK_STR(m.view().data(), "at 13V");                       // the verdict cell carries the cross
    m.clear(); cards_range_status_text(c, c.range[1], m);       // the whole offered range passed: the cell says it
    CHECK_EQ(int(m.view().size()), 0);
    m.clear(); cards_range_status_text(c, {uint8_t(ct::Algorithm::SprAvs), 0, 150, 280, 200, 0}, m);   // stopped early, no failure
    CHECK_STR(m.view().data(), "reached 20V");
    m.clear(); cards_range_status_text(c, {uint8_t(ct::Algorithm::Pps), 0, 50, 110, 0, 0}, m);         // nothing measured
    CHECK_EQ(int(m.view().size()), 0);
    m.clear(); cards_range_status_text(c, {uint8_t(ct::Algorithm::SprAvs), 7, 90, 200, 194, 0}, m);    // 20 V step measured 19.4 V: a pass
    CHECK_EQ(int(m.view().size()), 0);

    // FH22 card #18: AVS green and silent, PPS "caps 19.4V" (the source plateaued), the summary in the badge tones.
    const rc::Card fh = cardfx::fh22_full();
    m.clear(); cards_range_status_text(fh, fh.range[0], m);
    CHECK_EQ(int(m.view().size()), 0);
    m.clear(); cards_range_status_text(fh, fh.range[1], m);
    CHECK_STR(m.view().data(), "caps 19.4V");
    // The list row's icons: T from the test (red any fail, amber any caution, green, grey = never run); no spec section = S grey.
    using V = kit::Verdict;
    std::uint8_t ic[2];
    cards_tail_icons(fh, nullptr, ic);
    CHECK_EQ(int(ic[0]), int(V::Partial)); CHECK_EQ(int(ic[1]), int(V::None));   // never red: the unanswered protocols are not failures
    cards_tail_icons(rc::Card{}, nullptr, ic);
    CHECK_EQ(int(ic[0]), int(V::None)); CHECK_EQ(int(ic[1]), int(V::None));
    cards_tail_icons(c, nullptr, ic);                           // make_card: PPS fails at 13 V (a capped, amber row), QC3 never answered
    CHECK_EQ(int(ic[0]), int(V::Partial));
    rc::Card bad = c;
    bad.group[0] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    cards_tail_icons(bad, nullptr, ic);
    CHECK_EQ(int(ic[0]), int(V::Fail));
    StrBuf<32> tn;
    cards_tally_note_text(fh, nullptr, tn);
    CHECK_STR(tn.view().data(), "T 3P 0F 6S");                    // a caution counts as a pass; the 6 unanswered protocols are skips
    tn.clear(); cards_tally_note_text(rc::Card{}, nullptr, tn);
    CHECK_EQ(int(tn.view().size()), 0);

    // A voltage fold on a range that failed nothing is a caution: the row says what it fell to, the sheet carries the word and the
    // note in full (26 cells, under its key), the summary counts it with the amber rows.
    rc::Card fold = cardfx::fh22_full();
    fold.sweep[0].fold_dv = 194;
    fold.sweep[0].fold_from_dv = 200;
    m.clear(); cards_range_status_text(fold, fold.range[0], m);
    CHECK_STR(m.view().data(), "folds to 19.4V");
    StrBuf<32> fn;
    cards_fold_text(fold, fold.range[0], fn);
    CHECK_STR(fn.view().data(), "folds to 19.4V above 19.9V");
    fn.clear(); cards_fold_text(fold, fold.range[1], fn);       // no fold stored on the PPS range
    CHECK_EQ(int(fn.view().size()), 0);
    cards_tail_icons(fold, nullptr, ic);
    CHECK_EQ(int(ic[0]), int(V::Partial));
    CardSheet sheet;
    cards_sheet(fold, true, 0, sheet);
    CHECK_STR(std::string(sheet.row[0].line[0]).c_str(), "Caution");
    bool noted = false;
    for (unsigned i = 0; i < sheet.n; ++i)
        if (std::string_view(sheet.row[i].key) == "Note") {
            noted = true;
            CHECK_STR(std::string(sheet.row[i].line[0]).c_str(), "folds to 19.4V above 19.9V");
            CHECK_EQ(int(sheet.row[i].lines), 1);
            CHECK_EQ(int(sheet.row[i].below), 1);
        }
    CHECK_EQ(int(noted), 1);
    CHECK_EQ(int(sheet.height() <= kFooterY - 60), 1);

    // The PD row's cause: the reason when it fits 136 px, else "see detail" (the group screen has it in full; nothing is cut).
    StrBuf<24> why;
    cards_pd_why_text({rc::GV::Fail, 0, 0, uint8_t(ct::Reason::NoOffer), 0}, why);
    CHECK_STR(why.view().data(), ct::name(ct::Reason::NoOffer));
    why.clear(); cards_pd_why_text({rc::GV::Skip, 0, 0, uint8_t(ct::Reason::ShutOff), 0}, why);
    CHECK_STR(why.view().data(), "see detail");

    StrBuf<8> am;
    cards_amps_text(3000, am); CHECK_STR(am.view().data(), "3A");
    am.clear(); cards_amps_text(1500, am); CHECK_STR(am.view().data(), "1.5A");
    am.clear(); cards_amps_text(4550, am); CHECK_STR(am.view().data(), "4.55A");
    am.clear(); cards_amps_text(0, am); CHECK_EQ(int(am.view().size()), 0);

    // Fast-charge groups: the cell keeps the passing ceiling and the first failing target.
    StrBuf<16> g;
    cards_group_cell_text({rc::GV::Pass, 12000, 0, 0}, g); CHECK_STR(g.view().data(), "\x01" "12V");
    g.clear(); cards_group_cell_text({rc::GV::Pass, 0, 0, 0}, g); CHECK_STR(g.view().data(), "\x01");
    g.clear(); cards_group_cell_text({rc::GV::Pass, 0, uint8_t(k2::fc::Fail::Detected), 0}, g); CHECK_STR(g.view().data(), "\x01");     // detected: the same check as any pass
    g.clear(); cards_group_cell_text({rc::GV::Pass, 0, uint8_t(k2::fc::Fail::NoVoltage), 0}, g); CHECK_STR(g.view().data(), "\x01");   // handshake ok too
    g.clear(); cards_group_cell_text({rc::GV::Pass, 5000, 0, 0}, g); CHECK_STR(g.view().data(), "\x01" "5V only");
    g.clear(); cards_group_cell_text({rc::GV::Fail, 12000, 8, 11, 20000}, g); CHECK_STR(g.view().data(), "12V\x02" "20V");
    g.clear(); cards_group_cell_text({rc::GV::Fail, 5000, 7, 11, 9000}, g); CHECK_STR(g.view().data(), "5V\x02" "9V");
    g.clear(); cards_group_cell_text({rc::GV::Fail, 12000, 8, 11, 0}, g); CHECK_STR(g.view().data(), "12V\x02");   // old card: no target
    g.clear(); cards_group_cell_text({rc::GV::Fail, 0, 0, 12, 5000}, g); CHECK_STR(g.view().data(), "\x02" "5V");
    g.clear(); cards_group_cell_text({rc::GV::Fail, 0, 0, 12, 0}, g); CHECK_STR(g.view().data(), "\x02");
    g.clear(); cards_group_cell_text({rc::GV::Skip, 0, 0, 2, 0}, g); CHECK_STR(g.view().data(), "skip");
    g.clear(); cards_group_max_text({rc::GV::Fail, 20000, 0, 11, 28000}, g); CHECK_STR(g.view().data(), "max 20V");
    g.clear(); cards_group_fail_text({rc::GV::Fail, 20000, 0, 11, 28000}, g); CHECK_STR(g.view().data(), "\x02" "28V");

    t.clear(); cards_handover_text(c, t);
    CHECK_STR(t.view().data(), "fell back 3.2s");
    c.handover = ct::HandoverOutcome::NotTried; c.handover_ds = 0;
    t.clear(); cards_handover_text(c, t);
    CHECK_STR(t.view().data(), "not tried");
    c.handover = ct::HandoverOutcome::StayedPd; c.handover_ds = 125;
    t.clear(); cards_handover_text(c, t);
    CHECK_STR(t.view().data(), "stayed in PD 12.5s");

    c.runs = 3;
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 fw 0FF2C610");
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);   // the line is a footer: 27 cells
    c.resumed = 2;   // a run that went through power losses says so
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 resumed 2");
    c.runs = 99; c.boots = 99999; c.resumed = 16;   // the words shorten before anything is cut
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 99 boot 99999 r16");
    c.runs = 3; c.boots = 4; c.resumed = 0;
    c.cable.flags = rc::kCableSelfPowered;   // a run the charger itself powered says so, in place of the firmware
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 self-powered");
    c.resumed = 2;   // ...and keeps the resume count in what is left of the line
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 self-pwr r2");
    c.runs = 99; c.boots = 99999; c.resumed = 16;
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 99 boot 99999");
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);
    c.runs = 3; c.boots = 4; c.resumed = 0; c.cable.flags = 0;
    c.cable.flags = rc::kCableReattach;   // the planned re-attach says so in place of the firmware, without a resume count
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 re-attach");
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);
    c.runs = 99; c.boots = 99999;   // the words shorten before anything is cut
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 99 boot 99999 reatt");
    c.runs = 3; c.boots = 4; c.cable.flags = 0;

    // A card the charger was tested on again with the same result: how often and when it last was, the fullest form that fits.
    c.times = 3; c.last_boots = 9;
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 3 boot 4 x3 b9");
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);
    c.runs = 99; c.boots = 99999; c.times = 99; c.last_boots = 9999; c.resumed = 16;
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 99 boot 99999 x99 r16");
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);
    c.runs = 255; c.times = 255; c.last_boots = 65535;
    t.clear(); cards_stats_text(c, t);
    CHECK_STR(t.view().data(), "run 255 boot 99999 x255");   // 25 cells: the resume count no longer fits
    CHECK_EQ(t.view().size() <= static_cast<size_t>(kFooterCells), 1);
    c.times = 1; c.last_boots = 0;
    c.runs = 3; c.boots = 4; c.resumed = 0; c.cable.flags = 0;
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), "0B05:1234  fp 1A2B3C4D");
    c.id.pdp_w = 65;   // the charger's rated power follows the VID:PID, and the line still fits
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), "0B05:1234  65W  fp 1A2B3C4D");
    c.id.pdp_w = 255; c.id.vid = c.id.pid = 0;
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), "255W  fp 1A2B3C4D");
    CHECK_EQ(t.view().size() <= 28, 1);
}

static Ui &open_cards(uint32_t t) {
    static Ui ui;
    ui.init(t); ui.tick(t);
    ui.goto_page(uint8_t(Page::Lines), t + 50);
    ui.push_menu(Menu::Cards, t + 100);
    ui.tick(t + 150);
    return ui;
}

static const char *label(Ui &ui, Button b) {
    static char buf[24];
    label_text(buf, ui.labels().b[int(b)], label_max_chars(b));
    return buf;
}

static void test_page() {
    g_stub = StubState();
    stub_cards_reset();
    Ui &ui = open_cards(40000);
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    CHECK_STR(label(ui, Button::Ok), "");                       // empty: nothing to open
    ui.on_button(Button::Ok, ButtonEvent::Short, 40200);
    ui.tick(40350);
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    ui.on_button(Button::Back, ButtonEvent::Short, 40400);
    CHECK_EQ(ui.ring_view(), true);                             // out to the Charger ring page
    CHECK_EQ(ui.menu() == Menu::Cards, 0);

    rc::Card a = make_card(0x11111111, "First"), b = make_card(0x22222222, nullptr, 0x0B05, 0x1234), d = make_card(0x33333333, nullptr);
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(b)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
    ui.goto_page(uint8_t(Page::Lines), 40480);
    ui.push_menu(Menu::Cards, 40500);                           // re-enter: the store is re-read
    ui.tick(40550);
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_STR(label(ui, Button::Back), "Back");
    ui.on_button(Button::Plus, ButtonEvent::Short, 40600);      // newest first: Third, Second, First
    ui.on_button(Button::Plus, ButtonEvent::Short, 40650);
    ui.on_button(Button::Plus, ButtonEvent::Short, 40660);      // clamped at the end
    ui.on_button(Button::Ok, ButtonEvent::Short, 40700);        // open "First"
    ui.tick(40750);
    CHECK_STR(label(ui, Button::Back), "Back");
    CHECK_STR(label(ui, Button::Ok), "Open");                   // rows of the card are selectable
    ui.on_button(Button::Plus, ButtonEvent::Short, 40760);      // focus the first range
    ui.on_button(Button::Ok, ButtonEvent::Short, 40770);        // its detail sub-screen
    ui.tick(40775);
    CHECK_STR(label(ui, Button::Back), "Back");
    ui.on_button(Button::Back, ButtonEvent::Short, 40790);      // back to the card, same row
    ui.tick(40795);
    CHECK_STR(label(ui, Button::Back), "Back");
    CHECK_STR(label(ui, Button::Ok), "Open");
    ui.on_button(Button::Minus, ButtonEvent::Short, 40800);     // focus up to the PD row
    ui.on_button(Button::Back, ButtonEvent::Short, 40850);      // back to the list, still in the tool
    ui.on_button(Button::Minus, ButtonEvent::Short, 40860);     // the list focus moves to "Second", which gets deleted
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    CardsPage &cp = *ui.cards_page();
    ui.on_button(Button::Ok, ButtonEvent::Short, 40900);        // open it
    ui.tick(40910);
    for (int i = 0; i < 20 && cp.mode() != CardsPage::Mode::Delete; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, 40920 + i * 5); ui.tick(40922 + i * 5); }
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Delete));     // down past the last unit
    ui.tick(40950);
    CHECK_STR(label(ui, Button::Ok), "Delete");
    CHECK_STR(label(ui, Button::Back), "Back");
    rc::Card keep;
    CHECK_EQ(rc::hw::find(0x22222222, keep), 1);
    ui.on_button(Button::Ok, ButtonEvent::Short, 41000);        // arms
    ui.tick(41010);
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    ui.on_button(Button::Back, ButtonEvent::Short, 41020);      // any other key only disarms
    ui.tick(41030);
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Delete));
    CHECK_STR(label(ui, Button::Ok), "Delete");
    CHECK_EQ(rc::hw::find(0x22222222, keep), 1);
    ui.on_button(Button::Ok, ButtonEvent::Short, 41040);        // arm again, let the window close
    ui.tick(41050);
    ui.tick(41050 + Ui::kConfirmWindowMs + 50);
    CHECK_STR(label(ui, Button::Ok), "Delete");
    ui.on_button(Button::Ok, ButtonEvent::Short, 41100 + Ui::kConfirmWindowMs);   // that OK arms again, it does not delete
    CHECK_EQ(rc::hw::find(0x22222222, keep), 1);
    ui.on_button(Button::Back, ButtonEvent::Short, 41110 + Ui::kConfirmWindowMs);   // disarm
    ui.on_button(Button::Back, ButtonEvent::Short, 41120 + Ui::kConfirmWindowMs);   // back to the card
    ui.tick(41130 + Ui::kConfirmWindowMs);
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Detail));
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    ui.on_button(Button::Plus, ButtonEvent::Short, 41140 + Ui::kConfirmWindowMs);   // the focus was kept on the last unit
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Delete));
    ui.on_button(Button::Ok, ButtonEvent::Short, 41150 + Ui::kConfirmWindowMs);
    ui.on_button(Button::Ok, ButtonEvent::Short, 41200 + Ui::kConfirmWindowMs);   // confirm
    ui.tick(41250 + Ui::kConfirmWindowMs);
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::List));
    CHECK_EQ(rc::hw::find(0x22222222, keep), 0);
    CHECK_EQ(rc::hw::find(0x11111111, keep), 1);
    CHECK_EQ(rc::hw::find(0x33333333, keep), 1);
    std::array<rc::Card, 8> all;
    CHECK_EQ(int(rc::hw::list(all)), 2);
    ui.on_button(Button::Back, ButtonEvent::Short, 41300);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.menu() == Menu::Cards, 0);
    stub_cards_reset();
}

// ---- the PD Spec section on a card ----------------------------------------------------------------------------------------------------

namespace sc = pdspec;
// A section with p passes, f fails and s skips from the front of kToolOrder; the rest pending.
static std::vector<uint8_t> spec_wire(unsigned p, unsigned f, unsigned s, unsigned fail_count = 1) {
    specsec::ToolResult r;
    r.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        const sc::Verdict v = i < p ? sc::Verdict::Pass : i < p + f ? sc::Verdict::Fail : i < p + f + s ? sc::Verdict::Skip : sc::Verdict::Pending;
        r.cells[i] = specsec::make_cell(v, v == sc::Verdict::Skip ? sc::Skip::NoPps : sc::Skip::None, v == sc::Verdict::Fail ? 1 : 0);
    }
    specsec::ToolWire w{};
    specsec::to_wire(r, w);
    if (fail_count > 1) {   // the first failed cell holds a long count: rebuild the record with it
        std::array<sc::Agg, sc::kChecks> agg{};
        for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
            sc::Agg& a = agg[static_cast<std::size_t>(specsec::kToolOrder[i])];
            if (r.cells[i].verdict() != sc::Verdict::Fail) continue;
            a.add(sc::Kind::Max, {900000, 0, 0, 25000, 1, 2});
            a.fails = std::uint16_t(fail_count);
            break;
        }
        specsec::ToolMeta m{};
        const std::size_t n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false, m);
        return {w.begin(), w.begin() + std::ptrdiff_t(n)};
    }
    const std::size_t n = specsec::wire_version(w.data(), specsec::kToolWireV3) == 3 ? specsec::kToolWireV3 : specsec::kToolWireV2;
    return {w.begin(), w.begin() + std::ptrdiff_t(n)};
}

static void test_spec_text() {
    const auto w = spec_wire(30, 2, 5);
    unsigned n[3];
    cards_spec_counts(w.data(), n);
    CHECK_EQ(n[0], 30u); CHECK_EQ(n[1], 2u); CHECK_EQ(n[2], 5u);
    rc::Card c = make_card(0x1A2B3C4D, "Anker 735");
    CHECK_EQ(cards_has_test(c), true);
    using V = kit::Verdict;
    StrBuf<32> s;
    cards_tally_note_text(c, &n, s);
    CHECK_STR(s.view().data(), "T 4P 0F 2S  S 30P 2F 5S");   // make_card: PD, QC2, a range and a capped range count as passes; QC3 and AFC are skips
    const unsigned only[3] = {41, 0, 0};
    c = rc::Card{};
    CHECK_EQ(cards_has_test(c), false);
    s.clear(); cards_tally_note_text(c, &only, s);
    CHECK_STR(s.view().data(), "S 41P 0F 0S");               // a missing section is left out
    const unsigned worst[3] = {999, 999, 999};
    c = make_card(1, "x");
    s.clear(); cards_tally_note_text(c, &worst, s);
    CHECK_EQ(s.view().size() <= 32, true);
    CHECK_EQ(int(s.view().size() * kLabelFont.adv <= size_t(kit::note_max_px(kit::kMarkX))), 1);
    // S icon: red any fail; amber any unverified (skips alone stay green); green.
    std::uint8_t ic[2];
    const auto w_fail = spec_wire(30, 2, 5), w_skip = spec_wire(30, 0, 5);
    cards_tail_icons(c, w_fail.data(), ic);
    CHECK_EQ(int(ic[1]), int(V::Fail)); CHECK_EQ(int(ic[0]), int(V::Partial));
    cards_tail_icons(rc::Card{}, w_skip.data(), ic);
    CHECK_EQ(int(ic[1]), int(V::Pass)); CHECK_EQ(int(ic[0]), int(V::None));
    specsec::ToolResult ur;
    ur.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        ur.cells[i] = specsec::make_cell(i == 3 ? sc::Verdict::Unverified : sc::Verdict::Pass, sc::Skip::None, 0);
    specsec::ToolWire uw{};
    specsec::to_wire(ur, uw);
    CHECK_EQ(cards_spec_unverified(uw.data()), 1u);
    cards_tail_icons(rc::Card{}, uw.data(), ic);
    CHECK_EQ(int(ic[1]), int(V::Partial));
}

// A section from a check that failed over 255 times shows the true count; a v2 section shows the byte it has.
static void test_spec_true_count() {
    const auto w = spec_wire(10, 1, 0, 1234);
    CHECK_COND(w.size() > specsec::kToolWireV3);
    int fi = -1;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        if (specsec::get_cell(w.data(), w.size(), i).verdict() == sc::Verdict::Fail) { fi = int(i); break; }
    CHECK_EQ(fi >= 0, true);
    StrBuf<32> text;
    kit::ResultRowSpec out;
    int fv = 0;   // its Results row (the rows are grouped)
    while (k2::spectext::view_tool(fv) != fi) ++fv;
    k2::spectext::tool_row(fv, specsec::get_cell(w.data(), w.size(), std::size_t(fi)), false, text, out,
                       specsec::get_fails(w.data(), w.size(), std::size_t(fi)));
    CHECK_COND(out.cells[0].label.find("1234 fail") != std::string_view::npos);
    unsigned n[3];
    cards_spec_counts(w.data(), n);
    CHECK_EQ(n[1], 1u);   // one failing check, however often it failed
}

static void test_spec_section_page() {
    g_stub = StubState();
    stub_cards_reset();
    rc::Card a = make_card(0x11111111, "Both"), d = make_card(0x33333333, "Only test");
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
    rc::Card seed_a = make_card(0x11111111, "Both");
    CHECK_EQ(int(rc::hw::put_spec(seed_a, spec_wire(30, 2, 5))), int(rc::Err::Ok));
    rc::Card seed_s{};
    seed_s.id = {0x22222222, 0x0B05, 0x5678};
    seed_s.num_pdos = 3;
    CHECK_EQ(int(rc::hw::put_spec(seed_s, spec_wire(41, 0, 0))), int(rc::Err::Ok));
    CHECK_EQ(rc::hw::has_spec(seed_a.card_no), true);
    CHECK_EQ(rc::hw::has_spec(seed_s.card_no), true);
    Ui &ui = open_cards(60000);
    CardsPage &p = *ui.cards_page();
    // newest first: the spec-only card (0x22, made by the section), the test-only card (0x33), the one with both (0x11)
    CHECK_EQ(p.count(), 3);
    ui.tick(60200);
    ui.on_button(Button::Ok, ButtonEvent::Short, 60400);
    ui.tick(60450);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));       // nothing to show in Detail: the section opens
    CHECK_STR(label(ui, Button::Back), "Back");
    ui.on_button(Button::Minus, ButtonEvent::Short, 60500);    // no test section above it
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    CHECK_EQ(p.row(), 0);
    for (int i = 0; i < int(specsec::kToolCells) + 5; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, 60600 + i * 10);
        ui.tick(60605 + i * 10);
        if (p.mode() != CardsPage::Mode::Spec) break;
        CHECK_EQ(p.row(), i + 1 < int(specsec::kToolCells) ? i + 1 : int(specsec::kToolCells) - 1);
    }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));     // down past the last check: Delete, never a long BACK
    CHECK_EQ(p.row(), int(specsec::kToolCells) - 1);
    ui.tick(61450);
    ui.on_button(Button::Back, ButtonEvent::Short, 61500);
    ui.tick(61550);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    ui.on_button(Button::Back, ButtonEvent::Short, 61600);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
    ui.on_button(Button::Plus, ButtonEvent::Short, 61700);     // the test-only card, then the card with both
    ui.on_button(Button::Plus, ButtonEvent::Short, 61710);
    ui.tick(61750);
    ui.on_button(Button::Ok, ButtonEvent::Short, 61800);
    ui.tick(61850);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    const int last = p.row();
    CHECK_EQ(last, 0);
    for (int i = 0; i < 20 && p.mode() == CardsPage::Mode::Detail; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, 61900 + i * 10); ui.tick(61905 + i * 10); }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));       // down past the last unit
    CHECK_EQ(p.row(), 0);
    ui.on_button(Button::Minus, ButtonEvent::Short, 62300);    // and back up into the test section's last unit
    ui.tick(62350);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    CHECK_EQ(p.row() > 0, true);
    ui.on_button(Button::Back, ButtonEvent::Short, 62400);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
    ui.on_button(Button::Minus, ButtonEvent::Short, 62500);    // the test-only card
    ui.on_button(Button::Ok, ButtonEvent::Short, 62600);       // a card without a section is as before
    ui.tick(62650);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    for (int i = 0; i < 40 && p.mode() == CardsPage::Mode::Detail; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 62700 + i * 10);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));     // no section below the last unit: Delete
    for (int i = 0; i < 5; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 63200 + i * 10);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));     // and it stops there
    ui.on_button(Button::Back, ButtonEvent::Short, 63300);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    stub_cards_reset();
}

// A card with stored steps and a section: the section reads into the steps' room, so going back to Detail reads the steps again.
static void test_spec_with_steps() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    const auto steps = stepsfx::example_100w();
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer; ev.cable_mv = 50000; ev.cable_ma = 5000;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0x6B8A1F3C, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                           {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Stepped");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    rc::Card seed = c;
    CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, 2, 5))), int(rc::Err::Ok));
    Ui &ui = open_cards(70000);
    CardsPage &p = *ui.cards_page();
    ui.tick(70200);
    ui.on_button(Button::Ok, ButtonEvent::Short, 70400);
    ui.tick(70450);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    int last = -1;
    for (int i = 0; i < 80 && p.mode() == CardsPage::Mode::Detail; i++) {
        last = p.row();
        ui.on_button(Button::Plus, ButtonEvent::Short, 70500 + i * 10);
        ui.tick(70505 + i * 10);
    }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    CHECK_EQ(last > 0, true);
    for (int i = 0; i < 5; i++) { ui.on_button(Button::Plus, ButtonEvent::Short, 71500 + i * 10); ui.tick(71505 + i * 10); }
    CHECK_EQ(p.row(), 5);
    for (int i = 0; i < 6; i++) { ui.on_button(Button::Minus, ButtonEvent::Short, 71600 + i * 10); ui.tick(71605 + i * 10); }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    CHECK_EQ(p.row(), last);                                    // the same last unit: the steps were read back
    ui.on_button(Button::Back, ButtonEvent::Short, 71800);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
    ui.tick(71850);
    ui.on_button(Button::Ok, ButtonEvent::Short, 71900);        // after the list read the section for the row tail
    ui.tick(71950);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    CHECK_EQ(p.row(), 0);
    ui.on_button(Button::Minus, ButtonEvent::Short, 72000);
    ui.tick(72050);
    stub_cards_reset();
}

// The section header on the FIRST paint after scrolling into it reads the card's tally, never the empty "0P" (stale spec_no_).
static std::string g_cap;
static void on_cap(const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { g_cap.append(s); g_cap.push_back('\n'); }
static void test_spec_header_first_paint() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    const auto steps = stepsfx::example_100w();
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer; ev.cable_mv = 50000; ev.cable_ma = 5000;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0x6B8A1F3C, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                           {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Stepped");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    rc::Card seed = c;
    CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, 2, 5))), int(rc::Err::Ok));
    for (const int round : {0, 1}) {
        Ui &ui = open_cards(80000 + round * 5000);
        CardsPage &p = *ui.cards_page();
        uint32_t t = 80200 + round * 5000;
        ui.tick(t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        ui.tick(t += 50);
        CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
        g_cap.clear();
        trunc::set_text_hook(on_cap);
        {
            // Round 0: the scroll lands while the arena is held (a screenshot streams): nothing may paint a tally of 0.
            std::optional<scratch::Lease> held;
            if (round == 0) held.emplace("test.shot");
            for (int i = 0; i < 80 && p.mode() == CardsPage::Mode::Detail; i++) {
                ui.on_button(Button::Plus, ButtonEvent::Short, t += 10);
                ui.tick(t += 5);
            }
            CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
            for (int i = 0; i < 4; i++) ui.tick(t += 50);
            if (round == 0) CHECK_EQ(g_cap.find("PD SPEC  0P") == std::string::npos, true);
        }
        for (int i = 0; i < 6; i++) ui.tick(t += 50);   // released: the section fills in without another key
        trunc::set_text_hook(nullptr);
        CHECK_EQ(g_cap.find("PD SPEC  30P") != std::string::npos, true);   // the first paint after the scroll
        CHECK_EQ(g_cap.find("PD SPEC  0P") == std::string::npos, true);
    }
    stub_cards_reset();
}

static void test_tools_hub_lists_cards() {
    CHECK_EQ(kToolCount, 15);   // Device twins, the Loop probe, PD Stress, then PD Spec (tests/test_ui_tools.cpp)
    CHECK_STR(tool_name(11), "Twins");
    CHECK_EQ(tool_menu(11) == Menu::Twin, 1);
    CHECK_EQ(int(tool_readiness(11, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(k2::strpack::cells_rt(tool_hint(11)) <= 24 && std::strlen(tool_hint(11)) > 0, 1);
    CHECK_STR(tool_name(8), "PD diagnosis");
    CHECK_EQ(tool_menu(8) == Menu::Diagnosis, 1);
    CHECK_STR(tool_name(9), "Charger results");
    CHECK_EQ(tool_menu(9) == Menu::Cards, 1);
    CHECK_EQ(tool_menu(2) == Menu::Spoof, 1);
    CHECK_EQ(tool_menu(10) == Menu::Diag, 1);
    CHECK_EQ(int(tool_readiness(8, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(int(tool_readiness(9, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(k2::strpack::cells_rt(tool_hint(9)) <= 24 && std::strlen(tool_hint(9)) > 0, 1);
}

// K2_DUMP=dir: the FH22 card (#18, from the golden fixtures) as the user sees it, 1:1 at rotation 3 (buttons at the bottom), into
// dir/k2_cards_<name>.panel: the list, the open card, and the detail screen of its PD fixed row, a legacy row and a range row.
// Not a check: the before/after renders of a layout change (tools/panel2png.py dir out --scale 2).
// The detail sheet's wrap: whole words, at most kSheetLines lines; a text that cannot wrap says so (lines = 0) instead of being cut.
static void test_sheet_wrap() {
    std::string_view ln[3];
    CHECK_EQ(cards_wrap("capped below target", 26, ln, 2), 1u);
    CHECK_EQ(cards_wrap("aaaa bbbb cccc", 9, ln, 2), 2u);
    CHECK_STR(std::string(ln[0]).c_str(), "aaaa bbbb");
    CHECK_STR(std::string(ln[1]).c_str(), "cccc");
    CHECK_EQ(cards_wrap("abcdefghijklmnopqrstuvwxyz0", 26, ln, 2), 0u);              // one word wider than the box
    CHECK_EQ(cards_wrap("aaaaaaaaaa bbbbbbbbbb cccccccccc", 10, ln, 2), 0u);         // three lines where two are allowed
}

// Every group and range sheet over every reason, verdict and engine detail code the firmware can store: each row has its lines
// (nothing was dropped as unwrappable) and the whole sheet stands above the footer (the last rows drop first, never overlap it).
static void test_sheet_never_overflows() {
    constexpr int kSheetRoom = kFooterY - 60;   // the surface bottom (no footer) minus the sheet top
    auto check = [&](const rc::Card &c, bool range, unsigned idx) {
        CardSheet s;
        cards_sheet(c, range, idx, s);
        CHECK_EQ(s.n > 0, true);
        CHECK_EQ(s.height() <= kSheetRoom, true);
        for (unsigned i = 0; i < s.n; ++i) {
            CHECK_EQ(s.row[i].lines > 0 || s.row[i].verdict, true);
            if (s.row[i].lines == 0 && !s.row[i].verdict) std::printf("sheet row %u (%s) has no lines: group/range %u %d\n", i, s.row[i].key, idx, int(range));
        }
    };
    for (unsigned g = 0; g < rc::kGroups; ++g)
        for (const rc::GV verdict : {rc::GV::Fail, rc::GV::Skip, rc::GV::Pass})
            for (unsigned why = 0; why <= unsigned(ct::Reason::Capped); ++why)
                for (const unsigned detail : {0u, 1u, 5u, 40u, 127u, 128u, 140u, 200u, 255u})
                    for (const uint16_t max_mv : {uint16_t(0), uint16_t(20000)}) {
                        rc::Card c = cardfx::fh22_full();
                        c.group[g] = {verdict, max_mv, uint8_t(detail), uint8_t(why), 9000};
                        check(c, false, g);
                    }
    for (const rc::GV verdict : {rc::GV::Fail, rc::GV::Skip, rc::GV::Pass})   // the UFCS group with all four modes behind its cause rows
        for (unsigned why = 0; why <= unsigned(ct::Reason::Capped); ++why)
            for (const unsigned detail : {0u, 5u, 127u, 140u, 255u}) {
                rc::Card c = cardfx::ufcs_modes();
                c.ufcs[3] = {255, 511, 127};
                c.group[unsigned(ct::Group::Ufcs)] = {verdict, 20000, uint8_t(detail), uint8_t(why), 9000};
                check(c, false, unsigned(ct::Group::Ufcs));
            }
    for (unsigned r = 0; r < 2; ++r)
        for (const rc::GV pd : {rc::GV::Fail, rc::GV::Pass})
            for (unsigned why = 0; why <= unsigned(ct::Reason::Capped); ++why) {
                rc::Card c = cardfx::fh22_full();
                c.group[0] = {pd, 12000, 0, uint8_t(why), 9000};
                c.range[r].fail_dv = 100;
                check(c, true, r);
            }
}

// The UFCS group's sheet of a v6 card lists the modes with their current ("Mode 1  3.3-5.5V 5A"), also for a pass; a card without
// modes (before format 6, or a run that never reached UFCS) shows the volts alone. The widest mode text stays in the value box, and a
// sheet that is already full of cause rows drops the last modes instead of overflowing the screen.
static void test_sheet_ufcs_modes() {
    constexpr unsigned kUfcs = unsigned(ct::Group::Ufcs);
#define CHECK(x) CHECK_EQ(bool(x), true)
    const rc::Card c = cardfx::ufcs_modes();
    CHECK_EQ(rc::ufcs_modes(c), 3u);
    CardSheet s;
    cards_sheet(c, false, kUfcs, s);
    std::string rows;
    char kb[24];   // keys are packed
    for (unsigned i = 0; i < s.n; ++i) rows += std::string(strpack::unpack(s.row[i].key, kb)) + "=" + std::string(s.row[i].line[0]) + ";";
    CHECK(rows.find("Mode 1=3.3-5.5V 5A;Mode 2=5-11V 3A;Mode 3=5-20V 3A;") != std::string::npos);
    CHECK(rows.find("Detail code") == std::string::npos);                         // a pass has no cause and no detail code

    rc::Card old = c;                                                              // a v5 card: the modes are unknown
    old.format = 5;
    for (auto &m : old.ufcs) m = {};
    CardSheet o;
    cards_sheet(old, false, kUfcs, o);
    for (unsigned i = 0; i < o.n; ++i) CHECK(!strpack::unpack(o.row[i].key, kb).starts_with("Mode"));

    rc::Card wide = c;                                                             // the widest text each field can hold
    wide.ufcs[0] = {255, 511, 127};
    wide.ufcs[3] = {33, 55, 100};
    CardSheet w;
    cards_sheet(wide, false, kUfcs, w);
    for (unsigned i = 0; i < w.n; ++i) CHECK(w.row[i].lines > 0 || w.row[i].verdict);
    CHECK(rc::ufcs_modes(wide) == 4u);
    CHECK_EQ(w.height() <= kFooterY - 60, true);

    // The cause rows come before the modes; with all four modes and a failed group the last mode drops rather than overflowing.
    rc::Card bad = wide;
    bad.group[kUfcs] = {rc::GV::Fail, 9000, 127, uint8_t(ct::Reason::Capped), 12000};
    CardSheet b;
    cards_sheet(bad, false, kUfcs, b);
    CHECK_EQ(b.height() <= kFooterY - 60, true);
    CHECK(b.n <= unsigned(kSheetRows));
    for (unsigned i = 0; i < b.n; ++i) CHECK(b.row[i].lines > 0 || b.row[i].verdict);
#undef CHECK
}

// A Light card's sheet says "Advertised" for what the PD source lists (its PD group, a range with nothing measured) and "Detected"
// for a legacy group that answered at 5 V; the same rows on a Medium card read Pass / No reply as before.
static void test_sheet_light_words() {
    rc::Card c = cardfx::fh22_full();
    c.level = ct::Level::Light;
    for (unsigned i = 0; i < c.n_ranges; ++i) { c.range[i].max_dv = 0; c.range[i].fail_dv = 0; }
    c.group[0] = {rc::GV::Pass, 5000, 0, 0};
    c.group[unsigned(ct::Group::Qc2)] = {rc::GV::Pass, 5000, 0, 0};
    CardSheet s;
    cards_sheet(c, false, 0, s);
    CHECK_STR(std::string(s.row[0].line[0]).c_str(), "Advertised");
    cards_sheet(c, true, 0, s);
    CHECK_STR(std::string(s.row[0].line[0]).c_str(), "Advertised");
    cards_sheet(c, false, unsigned(ct::Group::Qc2), s);
    CHECK_STR(std::string(s.row[0].line[0]).c_str(), "Detected");
    c.level = ct::Level::Medium;
    cards_sheet(c, false, 0, s);
    CHECK_STR(std::string(s.row[0].line[0]).c_str(), "Pass");
}

// Source lint for the cards page (2026-11-08: raw gfx_text calls and fit_data on firmware text let cuts through the gate):
// firmware text is drawn only through put_line / put_marked (fit_text, which the gate fails on); gfx_text may be called directly
// only by that helper and for the user's own card name; fit_data / fit_text_mid only on that name.
static void test_cards_source_draws_firmware_text_through_checked_helpers() {
    FILE *f = std::fopen("src/ui/ui_cards.cpp", "rb");
    if (!f) f = std::fopen("../src/ui/ui_cards.cpp", "rb");
    CHECK_EQ(f != nullptr, true);
    if (!f) return;
    char line[512];
    int n = 0;
    while (std::fgets(line, sizeof line, f)) {
        ++n;
        const std::string s(line);
        const bool name = s.find("title_data") != std::string::npos || s.find("sub_data") != std::string::npos ||
                          s.find("title.view()") != std::string::npos || s.find("t.view()") != std::string::npos;
        if (s.find("gfx_text(") != std::string::npos && s.find("fit_text(") == std::string::npos && !name) {
            std::printf("ui_cards.cpp:%d: raw gfx_text on firmware text\n", n);
            CHECK_EQ(0, 1);
        }
        if ((s.find("fit_data(") != std::string::npos || s.find("fit_text_mid(") != std::string::npos) && !name) {
            std::printf("ui_cards.cpp:%d: fit_data / fit_text_mid on firmware text\n", n);
            CHECK_EQ(0, 1);
        }
    }
    std::fclose(f);
}

// The Xiaomi fact line of the open card, from the Xiaomi section of the card's stored block.
static void test_mi_fact_text() {
    namespace dp = rc::deep;
    StrBuf<32> s;
    dp::MiSection m;
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "");                                   // no section: no line
    m.chain = mi_unlock::kCodeNoAnswer;
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "no answer");
    m.chain = 8;                                                      // stalled at step 5
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "failed at step 5");
    m.chain = mi_unlock::kCodeVerified;                               // b) FH22: done, nothing raised
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "done, no new modes");
    m.n = 2;                                                          // a) 55 W passed, c) 66 W skipped by the cable
    m.mode[0] = {0xC0DC323Cu, 0xC0DC3264u, 110, 100, uint8_t(ct::Verdict::Pass), 0};
    m.mode[1] = {0, 0xC8DC3278u, 110, 120, uint8_t(ct::Verdict::Skip), uint8_t(ct::Reason::CableLimit)};
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "55W\x01 66W skip");
    m.n = 4;                                                          // four modes: the skip words no longer fit, a dash
    m.mode[2] = {0, 0xC8DC3278u, 200, 100, uint8_t(ct::Verdict::Skip), 0};
    m.mode[3] = {0, 0xC8DC3278u, 200, 60, uint8_t(ct::Verdict::Fail), 0};
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "4: 1\x01 1\x02 2 skip");
    CHECK_EQ(marked_width(kLabelFont, s.view()) <= 202 - 80, 1);
    // the worst case: four tested modes at three-digit watts, every one a mark; the watts no longer fit, the counts do
    for (unsigned i = 0; i < 4; ++i) m.mode[i] = {0, 0xC9903278u, 200, 120, uint8_t(i == 3 ? ct::Verdict::Fail : ct::Verdict::Pass), 0};
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "4 modes: 3\x01 1\x02");
    CHECK_EQ(marked_width(kLabelFont, s.view()) <= 202 - 80, 1);
    m.mode[2].verdict = uint8_t(ct::Verdict::Skip);
    cards_mi_text(m, s);
    CHECK_STR(s.view().data(), "4: 2\x01 1\x02 1 skip");
    CHECK_EQ(marked_width(kLabelFont, s.view()) <= 202 - 80, 1);
}

// Rings off: the Report cards and Black Box pages say "Storage off" in every rotation (the truncation walk checks the copy);
// K2_DUMP=dir writes each rotation's panel.
extern bool k2_stub_rings_off;
static void test_storage_off() {
    g_stub = StubState();
    stub_cards_reset();
    k2_stub_rings_off = true;
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 80000;
    for (uint8_t rot = 0; rot < 4; ++rot) {
        for (Menu m : {Menu::Cards, Menu::BlackBox}) {
            Ui &ui = open_cards(t += 1000);
            ui.set_rotation(rot, t += 50);
            ui.goto_page(uint8_t(Page::Lines), t += 50);
            ui.push_menu(m, t += 50);
            ui.tick(t += 200); ui.tick(t += 200);
            for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
            CHECK_EQ(ui.painting(), false);
            CHECK_EQ(ui.menu() == m, 1);
            if (!dir) continue;
            char path[256];
            std::snprintf(path, sizeof path, "%s/k2_storage_off_%s_r%u.panel", dir, m == Menu::Cards ? "cards" : "bb", unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
    }
    k2_stub_rings_off = false;
}

// K2_DUMP=dir: the Charger results list with the T and S icons, four cards (T+S both red, T only amber, S only green, a 20-character
// name with both) in every rotation, the first and the third row focused.
static void test_dump_tails(const char *prefix) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    g_stub = StubState();
    stub_cards_reset();
    rc::Card d = make_card(0x44444444, "A very long name 20ch");
    CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put_spec(d, spec_wire(41, 0, 3))), int(rc::Err::Ok));
    rc::Card s{};
    s.id = {0x33333333, 0x0B05, 0x5678};
    s.num_pdos = 3;
    rc::set_name(s, "Spec only");
    CHECK_EQ(int(rc::hw::put_spec(s, spec_wire(41, 0, 0))), int(rc::Err::Ok));
    rc::Card c = cardfx::fh22_full();
    c.id.fp = 0x22222222;
    rc::set_name(c, "Caution T");
    CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
    rc::Card a = make_card(0x11111111, "Both fail");
    a.group[0] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put_spec(a, spec_wire(30, 2, 5))), int(rc::Err::Ok));
    uint32_t t = 60000;
    for (uint8_t rot = 0; rot < 4; ++rot) {
        for (int pick = 0; pick < 2; ++pick) {
            Ui &ui = open_cards(t += 1000);
            ui.set_rotation(rot, t += 50);
            CHECK_EQ(ui.cards_page()->count(), 4);
            for (int i = 0; i < pick * 2; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
            ui.tick(t += 200); ui.tick(t += 200);
            for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20);
            char path[256];
            std::snprintf(path, sizeof path, "%s/%s_f%d_r%u.panel", dir, prefix, pick * 2, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
    }
    stub_cards_reset();
}

// K2_DUMP=dir: a charger of three lists (65 W leading, 45 W, 20 W): its row in the Charger results list and the open card's Notes sheet with
// the Lists fact, in every rotation (k2_lists_row_r<n>, k2_lists_notes_r<n>).
static void test_dump_lists(const char *prefix) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    g_stub = StubState();
    stub_cards_reset();
    const unsigned ws[3] = {45, 65, 20};
    rc::ListTag tags[3];
    for (unsigned i = 0; i < 3; ++i) {
        pd::Pdo p[2];
        p[0].raw = 100u << 10 | 300u;
        p[1].raw = ((5000u + ws[i] * 100) / 50) << 10 | 300u;
        p[1].max_mw = ws[i] * 1000u;
        tags[i] = rc::make_list({p, 2}, 2, 0);
        rc::Card c = cardfx::fh22_full();
        c.id.fp = 0x3000 + i; c.id.sid = 0x77; c.id.list = &tags[i]; c.id.pdp_w = uint8_t(ws[i]);
        c.name[0] = 0;
        rc::set_auto_name(c, "Brick");
        CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
    }
    {
        std::array<std::uint16_t, rc::kMaxCards> nn;
        CHECK_EQ(rc::hw::numbers(nn), 1u);   // one row for the three lists
    }
    uint32_t t = 100000;
    for (uint8_t rot = 0; rot < 4; ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 150); ui.tick(t += 50); };
        const auto shot = [&](const char *name) {
            ui.tick(t += 200); ui.tick(t += 200);
            for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20);
            char path[256];
            std::snprintf(path, sizeof path, "%s/%s_%s_r%u.panel", dir, prefix, name, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        };
        shot("row");
        press(Button::Ok);
        for (int i = 0; i < 12; ++i) press(Button::Plus);
        shot("card_end");
        press(Button::Ok);
        shot("notes");
    }
    stub_cards_reset();
}

// K2_DUMP=dir: the Delete page past a card's last row, idle and armed, in the four rotations.
static void test_dump_delete() {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    for (int rot = 0; rot < 4; ++rot) {
        g_stub = StubState();
        stub_cards_reset();
        rc::Card fh = cardfx::fh22_full();
        CHECK_EQ(int(rc::hw::put(fh)), int(rc::Err::Ok));
        Ui &ui = open_cards(90000);
        ui.set_rotation(uint8_t(rot), 90100);
        uint32_t t = 90200;
        const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 150); ui.tick(t += 50); };
        const auto shot = [&](const char *name) {
            ui.tick(t += 200);
            char path[256];
            std::snprintf(path, sizeof path, "%s/k2_cards_%s_r%d.panel", dir, name, rot);
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        };
        press(Button::Ok);
        CardsPage &p = *ui.cards_page();
        for (int i = 0; i < 40 && p.mode() != CardsPage::Mode::Delete; ++i) press(Button::Plus);
        CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));
        shot("delete");
        press(Button::Ok);
        ui.tick(t += 1500);
        shot("delete_armed");
    }
}

// Rotation 3: OK on the list while its rotation repaint is still spread over ticks opens the card with no list row left over it
// (the frame equals the one reached from a settled list).
static void test_card_from_a_list_mid_paint() {
    for (uint8_t rot : {uint8_t(0), uint8_t(3)}) {
        std::vector<uint16_t> want;
        for (int settled = 1; settled >= 0; --settled) {
            g_stub = StubState();
            stub_cards_reset();
            rc::Card fh = cardfx::fh22_full();
            CHECK_EQ(int(rc::hw::put(fh)), int(rc::Err::Ok));
            uint32_t t = 60000;
            Ui &ui = open_cards(t);
            ui.set_rotation(rot, t += 100);
            if (ui.menu() != Menu::Cards) ui.push_menu(Menu::Cards, t += 100);
            for (int i = 0; i < 8; i++) ui.tick(t += 100);   // the rotation repaint spans several ticks
            ui.tick(t += 200); ui.tick(t += 200);
            if (settled) for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
            ui.on_button(Button::Ok, ButtonEvent::Short, t += 150); ui.tick(t += 50);
            for (int i = 0; i < 64 && (i < 4 || ui.painting()); ++i) ui.tick(t += 100);
            CHECK_EQ(ui.painting(), false);
            std::vector<uint16_t> got(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
            if (settled) want = got;
            else CHECK_EQ(got == want, true);
        }
    }
}

static void test_dump_renders() {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    g_stub = StubState();
    stub_cards_reset();
    rc::Card fh = cardfx::fh22_full();
    CHECK_EQ(int(rc::hw::put(fh)), int(rc::Err::Ok));
    Ui &ui = open_cards(60000);
    ui.set_rotation(3, 60100);
    uint32_t t = 60200;
    const auto shot = [&](const char *name) {
        ui.tick(t += 200); ui.tick(t += 200);
        for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
        char path[256];
        std::snprintf(path, sizeof path, "%s/k2_cards_%s.panel", dir, name);
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    };
    const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 150); ui.tick(t += 50); };
    if (ui.menu() != Menu::Cards) ui.push_menu(Menu::Cards, t);   // a rotation change drops the menu
    for (int i = 0; i < 8; i++) ui.tick(t += 100);   // the rotation repaint spans several ticks
    shot("list");
    press(Button::Ok);
    for (int i = 0; i < 8; i++) ui.tick(t += 100);
    shot("card");
    press(Button::Ok);
    shot("pd_detail");
    press(Button::Back);
    press(Button::Plus);   // the AVS range
    press(Button::Plus);   // the PPS range, capped
    press(Button::Ok);
    shot("range_detail");
    press(Button::Back);
    for (int i = 0; i < 2; ++i) press(Button::Plus);   // QC2 (a real skip), then AFC (never answered)
    shot("legacy_row");
    press(Button::Ok);
    shot("legacy_detail");
    // A QC / OEM label too long for one fact line (a 6.25 A, 3.3-21 V PPS): the name, then why, under the handover row.
    stub_cards_reset();
    rc::Card q = cardfx::fh22_full();
    q.id.fp = 0x77777777; q.id.vid = 0; q.name[0] = 0;
    q.n_ranges = 1;
    q.range[0] = rc::Range{uint8_t(ct::Algorithm::Pps), 1, 33, 210, 210, 0, 6250};
    q.cable.max_ma = 5000;
    q.src_flags = uint8_t(rc::kSrcOppoSvid | (127 << 1));
    CHECK_EQ(int(rc::hw::put(q)), int(rc::Err::Ok));
    Ui &ui2 = open_cards(70000);
    ui2.set_rotation(3, 70100);
    ui2.push_menu(Menu::Cards, 70200);
    ui2.on_button(Button::Ok, ButtonEvent::Short, 70400); ui2.tick(70450);
    ui2.tick(70700); ui2.tick(70900);
    if (FILE *f = std::fopen((std::string(dir) + "/k2_cards_qc_fact.panel").c_str(), "wb")) {
        std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f);
        std::fclose(f);
    }
    // A sweep fold on a range that failed nothing: the row reads amber with the fold's words, the sheet says Caution and the note.
    stub_cards_reset();
    rc::Card fc = cardfx::fh22_full();
    fc.sweep[0].fold_dv = 194;
    fc.sweep[0].fold_from_dv = 200;
    CHECK_EQ(int(rc::hw::put(fc)), int(rc::Err::Ok));
    Ui &ui3 = open_cards(80000);
    ui3.set_rotation(3, 80100);
    uint32_t t3 = 80200;
    const auto press3 = [&](Button b) { ui3.on_button(b, ButtonEvent::Short, t3 += 150); ui3.tick(t3 += 50); };
    const auto shot3 = [&](const char *name) {
        ui3.tick(t3 += 200); ui3.tick(t3 += 200);
        char path[256];
        std::snprintf(path, sizeof path, "%s/k2_cards_%s.panel", dir, name);
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    };
    ui3.push_menu(Menu::Cards, t3);
    press3(Button::Ok);
    press3(Button::Plus);   // the first range (the fold sits on it)
    shot3("fold_row");
    press3(Button::Ok);
    shot3("fold_detail");
    // The 20K bank's card (a Medium run): the Xiaomi fact line from the block stored with it, 55 W unlocked and passed.
    stub_cards_reset();
    {
        rc::Card mc = cardfx::fh22_full();
        mc.id.fp = 0x20202020; mc.name[0] = 0;
        std::vector<ct::Step> steps(2);
        steps[0].group = ct::Group::Pd; steps[0].hunt = true; steps[0].verdict = ct::Verdict::Pass; steps[0].detail = mi_unlock::kCodeVerified;
        steps[1].group = ct::Group::Pd; steps[1].algorithm = ct::Algorithm::Pps; steps[1].hunt = true; steps[1].pos = 6;
        steps[1].pdo = 0xC0DC3264u; steps[1].mv = 11000; steps[1].ma = 5000; steps[1].verdict = ct::Verdict::Pass;
        ct::Evidence ev{};
        ev.mi_n = 1; ev.mi[0] = {0xC0DC323Cu, 0xC0DC3264u, 6};
        std::array<uint8_t, rc::deep::kMaxBlob> blk{};
        const std::size_t n = rc::deep::build(mc, steps, ev, {}, blk);
        rc::Card prev;
        bool had = false;
        CHECK_EQ(int(rc::hw::put(mc, prev, had, std::span<const uint8_t>(blk.data(), n))), int(rc::Err::Ok));
    }
    Ui &ui4 = open_cards(90000);
    ui4.set_rotation(3, 90100);
    ui4.push_menu(Menu::Cards, 90200);
    ui4.on_button(Button::Ok, ButtonEvent::Short, 90400); ui4.tick(90450);
    ui4.tick(90700); ui4.tick(90900);
    if (FILE *f = std::fopen((std::string(dir) + "/k2_cards_xiaomi.panel").c_str(), "wb")) {
        std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f);
        std::fclose(f);
    }
    // A card with steps and a PD SPEC section, and one made by the tool alone: the list tails, the section, in portrait and landscape.
    for (uint8_t rot : {uint8_t(0), uint8_t(3)}) {
        stub_cards_reset();
        const auto steps = stepsfx::example_100w();
        ct::Evidence ev;
        ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer; ev.cable_mv = 50000; ev.cable_ma = 5000;
        rc::Card c = rc::build(steps, ev, {}, {.fp = 0x6B8A1F3C, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                               {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905}, ct::State::Done, ct::Reason::None);
        std::strcpy(c.name, "Stepped");
        rc::Card prev;
        bool had = false;
        CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
        rc::Card seed = c;
        CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, 2, 5))), int(rc::Err::Ok));
        rc::Card only{};
        only.id = {0x22222222, 0x0B05, 0x5678};
        only.num_pdos = 3;
        CHECK_EQ(int(rc::hw::put_spec(only, spec_wire(41, 0, 0))), int(rc::Err::Ok));
        Ui &uis = open_cards(100000 + rot * 1000);
        uint32_t ts = 100100 + rot * 1000;
        uis.set_rotation(rot, ts);
        const auto shots = [&](const char *name) {
            uis.tick(ts += 200); uis.tick(ts += 200);
            for (int more = 0; more < 40 && uis.painting(); ++more) uis.tick(ts += 20);
            char path[256];
            std::snprintf(path, sizeof path, "%s/k2_cards_%s_r%u.panel", dir, name, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        };
        const auto presss = [&](Button b) { uis.on_button(b, ButtonEvent::Short, ts += 150); uis.tick(ts += 50); };
        shots("spec_list");
        presss(Button::Ok);                                  // the spec-only card (newest) opens on its section
        shots("spec_only");
        for (int i = 0; i < 12; i++) presss(Button::Plus);
        shots("spec_only_scrolled");
        presss(Button::Back);
        presss(Button::Plus);                                // the card with both
        presss(Button::Ok);
        for (int i = 0; i < 80 && uis.cards_page()->mode() == CardsPage::Mode::Detail; i++) presss(Button::Plus);
        shots("spec_after_test");
        presss(Button::Plus);
        shots("spec_second_row");
    }
    stub_cards_reset();
}

// The cells of unit u, in order, as "label/verdict[/current]" joined by spaces (verdict: P pass, F fail, ~ partial, S skip, - none).
static std::string grid_unit(const rc::Card &card, const CardGrid &g, int u) {
    std::string s;
    UnitCells cells;
    cards_unit_cells(card, false, u, 208, cells);
    for (int l = 0; l < g.lines; ++l) {
        if (g.line[l].unit != u) continue;
        for (int k = g.line[l].first; k < g.line[l].first + g.line[l].n; ++k) {
            const GridCell &c = cells[k];
            const char v = c.verdict == kit::Verdict::Pass ? 'P' : c.verdict == kit::Verdict::Fail ? 'F' : c.verdict == kit::Verdict::Partial ? '~'
                         : c.verdict == kit::Verdict::Skip ? 'S' : '-';
            if (!s.empty()) s += ' ';
            s += std::string(c.label) + '/' + v;
            if (c.cur[0]) s += std::string("/") + c.cur;
        }
    }
    return s;
}

// The open card's grid: every cell a stored field, the CT's tones, never a pass the card does not hold.
static void test_grid_cells() {
    CardGrid g;
    const rc::Card mix = cardfx::grid_mix();
    cards_grid(mix, false, 208, g);
    CHECK_EQ(int(g.units), 8);   // PD, PPS, QC2, QC3, AFC, FCP, SCP, Notes
    const char *labels[8] = {"PD", "PPS", "QC2", "QC3", "AFC", "FCP", "SCP", "Notes"};
    for (int u = 0; u < 8; ++u) {
        char d[16];
        CHECK_STR(std::string(strpack::unpack(cards_unit_label(mix, u), d)).c_str(), labels[u]);
    }
    // The failed fixed target and the EPR levels; the highest level that passed is 28 V (EPR), so no SPR top is stored.
    CHECK_STR(grid_unit(mix, g, 0).c_str(), "20V/F 28V/P 36V/S");
    CHECK_STR(grid_unit(mix, g, 1).c_str(), "3.3-11V/P/3A");
    CHECK_STR(grid_unit(mix, g, 2).c_str(), "12V/P");
    CHECK_STR(grid_unit(mix, g, 4).c_str(), "no reply/-");                  // AFC never answered: grey, its reason
    CHECK_STR(grid_unit(mix, g, 6).c_str(), "5V/P 9V/F");                   // SCP answered at 5 V, then failed 9 V
    // Sections: PD opens, the legacy protocols open their own, Notes its own.
    CHECK_EQ(int(g.line[0].section), 1);
    CHECK_EQ(int(g.line[g.first_line(2)].section), 1);
    CHECK_EQ(int(g.line[g.first_line(3)].section), 0);
    CHECK_EQ(int(g.line[g.first_line(7)].section), 1);

    // FH22: the capped PPS range says where it stopped; the AVS range passes; nothing red.
    const rc::Card fh = cardfx::fh22_full();
    cards_grid(fh, false, 208, g);
    std::string all;
    for (int u = 0; u < g.units; ++u) all += grid_unit(fh, g, u) + "|";
    CHECK_EQ(all.find("/F") == std::string::npos, true);
    // Every line's cells fit their boxes (the grid's S16 cell label, 2 px each side, the sweep mark's room).
    for (const rc::Card *c : {&mix, &fh}) {
        cards_grid(*c, true, 208, g);
        for (int l = 0; l < g.lines; ++l) {
            const GridLine &ln = g.line[l];
            UnitCells cells;
            const int n = cards_unit_cells(*c, true, ln.unit, 208, cells);
            CHECK_EQ(ln.n >= 1 && ln.first + ln.n <= n, true);
            for (int k = 0; k < ln.n; ++k) {
                const Surface s{0, 0, 208, 200};
                const kit::CellRect r = kit::result_cell_rect(s, 0, 24, ln.n, k);
                const GridCell &cell = cells[ln.first + k];
                const int need = text_width(kSmall, cell.label) + 4 + (cell.sweep ? kit::kSweepMarkW : 0);
                if (need > r.w) std::printf("grid cell '%s' %d px > %d px\n", cell.label, need, r.w);
                CHECK_EQ(need <= r.w, true);
            }
        }
    }
}

// Notes: every fact keeps its own text (the OPPO note decodes into a slot the SCP note must not reuse), one row per counted note.
static void test_notes_sheet() {
    rc::Card c = cardfx::grid_mix();
    c.src_flags = uint8_t(rc::kSrcOppoSvid | (45u << 1));   // OPPO SVID listed, SCP cap 2.25 A
    c.handover = ct::HandoverOutcome::FellBack; c.handover_ds = 32;
    CardSheet sh;
    cards_notes_sheet(c, "55W\x01", sh);
    CardGrid g;
    cards_grid(c, true, 208, g);
    UnitCells cells;
    cards_unit_cells(c, true, g.units - 1, 208, cells);
    char want[16];
    std::snprintf(want, sizeof want, "%u notes", sh.n);
    CHECK_STR(cells[0].label, want);
    CHECK_EQ(int(sh.n), 4);   // Handover, OPPO, SCP, Xiaomi
    std::string all;
    for (unsigned i = 0; i < sh.n; ++i) {
        CHECK_EQ(sh.row[i].lines > 0, true);
        for (unsigned k = 0; k < sh.row[i].lines; ++k) all += std::string(sh.row[i].line[k]) + "|";
    }
    CHECK_EQ(all.find("OPPO SVID") != std::string::npos, true);
    CHECK_EQ(all.find("SCP cap") != std::string::npos, true);
    CHECK_EQ(all.find("fell back") != std::string::npos, true);
}

// A charger with several lists: the Notes sheet names each list's power, the most first; one list has nothing to say.
static void test_lists_fact() {
    StrBuf<32> t;
    const uint16_t one[] = {65};
    cards_lists_text(one, t);
    CHECK_EQ(t.view().empty(), true);
    const uint16_t three[] = {45, 100, 65};
    cards_lists_text(three, t);
    CHECK_STR(std::string(t.view()).c_str(), "100W 65W 45W");
    rc::Card c = cardfx::grid_mix();
    CardSheet sh;
    cards_notes_sheet(c, "", sh, t.view());
    bool seen = false;
    for (unsigned i = 0; i < sh.n; ++i)
        if (sh.row[i].line[0] == "100W 65W 45W") { seen = true; CHECK_EQ(sh.row[i].lines, 1); }   // the key is a packed string
    CHECK_EQ(seen, true);
    CardGrid g;
    cards_grid(c, false, 208, g, true);
    UnitCells cells;
    cards_unit_cells(c, false, g.units - 1, 208, cells, true);
    CardSheet plain;
    cards_notes_sheet(c, "", plain);
    char want[16];
    std::snprintf(want, sizeof want, "%u notes", plain.n + 1);
    CHECK_STR(cells[0].label, want);
}

// Delete on the device takes the shown list (the lead) only; the charger stays with its other list, and goes with its last.
static void test_delete_one_list() {
    g_stub = StubState();
    stub_cards_reset();
    rc::ListTag tags[3];
    const unsigned ws[3] = {45, 65, 20};
    for (unsigned i = 0; i < 3; ++i) {
        pd::Pdo p[2];
        p[0].raw = 100u << 10 | 300u;
        p[1].raw = ((5000u + ws[i] * 100) / 50) << 10 | 300u;
        p[1].max_mw = ws[i] * 1000u;
        tags[i] = rc::make_list({p, 2}, 2, 0);
        rc::Card c = cardfx::fh22_full();
        c.id.fp = 0x3100 + i; c.id.sid = 0x78; c.id.list = &tags[i]; c.id.pdp_w = uint8_t(ws[i]);
        c.name[0] = 0;
        rc::set_auto_name(c, "Brick");
        CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
    }
    std::array<std::uint16_t, rc::kMaxCards> nn;
    CHECK_EQ(rc::hw::numbers(nn), 1u);
    CHECK_EQ(rc::hw::all_numbers(nn), 3u);
    uint32_t t = 200000;
    for (int round = 0; round < 3; ++round) {
        Ui &ui = open_cards(t += 1000);
        const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 150); ui.tick(t += 50); };
        press(Button::Ok);   // open the card, walk past its last row to Delete, arm, confirm
        CardsPage &p = *ui.cards_page();
        for (int i = 0; i < 40 && p.mode() != CardsPage::Mode::Delete; ++i) press(Button::Plus);
        CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));
        press(Button::Ok);
        press(Button::Ok);
        CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
        CHECK_EQ(rc::hw::all_numbers(nn), unsigned(2 - round));
        CHECK_EQ(rc::hw::numbers(nn), round < 2 ? 1u : 0u);
    }
    stub_cards_reset();
}

int main() {
    test_delete_one_list();
    test_grid_cells();
    test_notes_sheet();
    test_lists_fact();
    test_text();
    test_spec_text();
    test_page();
    test_spec_true_count();
    test_spec_section_page();
    test_spec_with_steps();
    test_spec_header_first_paint();
    test_tools_hub_lists_cards();
    test_sheet_wrap();
    test_sheet_never_overflows();
    test_sheet_ufcs_modes();
    test_sheet_light_words();
    test_cards_source_draws_firmware_text_through_checked_helpers();
    test_mi_fact_text();
    test_dump_renders();
    test_dump_delete();
    test_dump_tails("k2_tails");
    test_dump_lists("k2_lists");
    test_storage_off();
    test_card_from_a_list_mid_paint();
    return test_report("test_ui_cards");
}
