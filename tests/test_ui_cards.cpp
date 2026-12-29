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
#include "k2/core/mcu_heat.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "test_tier.hpp"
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
    // The title: the user's name; else the vendor (or VID:PID), the PDP and the card number; an old "VID xxxx" auto name is rebuilt.
    StrBuf<32> s;
    rc::Card c = make_card(0x1A2B3C4D, "Anker 735");
    cards_title_text(c, s);
    CHECK_STR(s.view().data(), "Anker 735");
    c = make_card(0x1A2B3C4D, nullptr, 0x0B05, 0x1234);
    c.card_no = 3; c.id.pdp_w = 100;
    const pd::VendorName vn = pd::vendor_find(0x0B05);
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), ((vn.empty() ? std::string("0B05:1234") : std::string(vn.view())) + " 100W N3").c_str());
    for (const auto &[vid, want] : {std::pair{uint16_t(0x291A), "ANKER 100W N3"}, std::pair{uint16_t(0x2B01), "ZIMI 100W N3"}}) {
        c.id.vid = vid;   // the same words as report_card.title() (test_report_card_py.py test_title_matches_the_k2)
        s.clear(); cards_title_text(c, s);
        CHECK_STR(s.view().data(), want);
    }
    c.id.vid = 0x1D6B ^ 0x7FFF; c.id.pid = 0x0001;   // a VID with no vendor name: the ids
    if (pd::vendor_find(c.id.vid).empty()) {
        s.clear(); cards_title_text(c, s);
        char want[32]; std::snprintf(want, sizeof want, "%04X:0001 100W N3", unsigned(c.id.vid));
        CHECK_STR(s.view().data(), want);
    }
    c.id.vid = 0; c.id.pdp_w = 0;
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), "Charger N3");
    rc::set_name(c, "Baseus 65W"); c.name_auto = true; c.card_no = 12;   // an auto name keeps its words and gains the number
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), "Baseus 65W N12");
    rc::set_name(c, "VID 0B05 65W"); c.id.vid = 0x0B05; c.id.pid = 0x1234; c.id.pdp_w = 65;   // the old auto name: rebuilt
    s.clear(); cards_title_text(c, s);
    CHECK_STR(s.view().data(), ((vn.empty() ? std::string("0B05:1234") : std::string(vn.view())) + " 65W N12").c_str());
    c = make_card(0x1A2B3C4D, "A very long name 20ch");   // stored 20 characters long: the list row's name box holds it uncut
    s.clear(); cards_title_text(c, s);
    CHECK_EQ(int(s.view().size()), 20);
    CHECK_EQ(int(s.view().size() * kSmall.adv <= size_t(kit::kTailIconX0 - 4 - kit::kMarkX)), 1);
    c.name_auto = true; c.card_no = 65535;   // the longest title: a 20-character auto name and a five-digit number
    s.clear(); cards_title_text(c, s);
    CHECK_EQ(int(s.view().size()), 27);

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
    cards_tail_icons(fh, nullptr, 0, ic);
    CHECK_EQ(int(ic[0]), int(V::Partial)); CHECK_EQ(int(ic[1]), int(V::None));   // never red: the unanswered protocols are not failures
    cards_tail_icons(rc::Card{}, nullptr, 0, ic);
    CHECK_EQ(int(ic[0]), int(V::None)); CHECK_EQ(int(ic[1]), int(V::None));
    cards_tail_icons(c, nullptr, 0, ic);                           // make_card: PPS fails at 13 V (a capped, amber row), QC3 never answered
    CHECK_EQ(int(ic[0]), int(V::Partial));
    rc::Card bad = c;
    bad.group[0] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    cards_tail_icons(bad, nullptr, 0, ic);
    CHECK_EQ(int(ic[0]), int(V::Fail));
    // The list note: what passed of what ran, the test then the spec section.
    StrBuf<32> tn;
    cards_tally_note_text(fh, nullptr, tn);
    CHECK_STR(tn.view().data(), "Scan 3/3 pass");                 // a caution counts as a pass; the unanswered protocols did not run
    const unsigned sn[3] = {30, 7, 4};
    tn.clear(); cards_tally_note_text(fh, &sn, tn);
    CHECK_STR(tn.view().data(), "Scan 3/3 pass, spec 30/37");
    tn.clear(); cards_tally_note_text(rc::Card{}, &sn, tn);
    CHECK_STR(tn.view().data(), "Spec 30/37 pass");
    tn.clear(); cards_tally_note_text(rc::Card{}, nullptr, tn);
    CHECK_EQ(int(tn.view().size()), 0);

    // A voltage fold on a range that failed nothing is a caution: the row says what it fell to, the toast the whole note.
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
    cards_tail_icons(fold, nullptr, 0, ic);
    CHECK_EQ(int(ic[0]), int(V::Partial));
    StrBuf<48> ts;
    CHECK_EQ(int(cards_range_toast(fold, 0, ts)), int(FooterTone::Caution));
    CHECK_STR(ts.view().data(), "Folds to 19.4V above 19.9V");
    cards_range_toast(fh, 1, ts);
    CHECK_STR(ts.view().data(), "Caps at 19.4V of 5-21V 5A");
    cards_range_toast(c, 0, ts);
    CHECK_STR(ts.view().data(), "Failed at 13V of 3.3-21V");
    cards_range_toast(c, 1, ts);
    CHECK_STR(ts.view().data(), "28V max of 15-28V");
    cards_group_toast(c, 0, ts);
    CHECK_STR(ts.view().data(), "Max 20V");
    cards_group_toast(c, 2, ts);                                // QC3 never answered: the reason
    CHECK_EQ(ts.view().empty(), false);
    CHECK_EQ(ts.view()[0] >= 'A' && ts.view()[0] <= 'Z', true);

    StrBuf<8> am;
    cards_amps_text(3000, am); CHECK_STR(am.view().data(), "3A");
    am.clear(); cards_amps_text(1500, am); CHECK_STR(am.view().data(), "1.5A");
    am.clear(); cards_amps_text(4550, am); CHECK_STR(am.view().data(), "4.55A");
    am.clear(); cards_amps_text(0, am); CHECK_EQ(int(am.view().size()), 0);

    // The head line: the rated power and the vendor (or the ids); no fingerprint.
    t.clear(); c.id.pdp_w = 0; cards_id_text(c, t);
    CHECK_STR(t.view().data(), vn.empty() ? "0B05:1234" : std::string(vn.view()).c_str());
    c.id.pdp_w = 100;
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), (std::string("100W  ") + (vn.empty() ? "0B05:1234" : std::string(vn.view()))).c_str());
    c.id.vid = c.id.pid = 0;
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), "100W");
    c.id.pdp_w = 0;
    t.clear(); cards_id_text(c, t);
    CHECK_STR(t.view().data(), "No PD identity");

    // The notes (user, 2026-12-10): only the Xiaomi section of a card without steps and the provenance; no handover, QC, OPPO, SCP
    // or lists row. A handover fault or reboot is the head's warning instead.
    CardNotes notes;
    cards_notes(false, notes);
    CHECK_EQ(int(notes.n), 0);
    cards_notes(true, notes);
    CHECK_EQ(int(notes.n), 1);
    char d[32];
    CHECK_STR(std::string(strpack::unpack(cards_note_label(notes.kind[0]), d)).c_str(), "Xiaomi");
    CHECK_STR(ct::handover_warning(ct::HandoverOutcome::Fault), "Handover fault");
    CHECK_STR(ct::handover_warning(ct::HandoverOutcome::Reboot), "Rebooted in the handover");
    CHECK_STR(ct::handover_warning(ct::HandoverOutcome::Dark), "Charger dark: unplug 3min");   // 25 chars: the Results best line's width
    for (const auto o : {ct::HandoverOutcome::NotTried, ct::HandoverOutcome::FellBack, ct::HandoverOutcome::StayedPd, ct::HandoverOutcome::InContract})
        CHECK_EQ(ct::handover_warning(o) == nullptr, true);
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
    CHECK_STR(label(ui, Button::Ok), "View");                   // OK on a row raises its toast; long OK shares
    ui.on_button(Button::Plus, ButtonEvent::Short, 40760);      // focus the first range
    ui.on_button(Button::Ok, ButtonEvent::Short, 40770);        // its toast, over the card head
    {
        StrBuf<48> want;
        cards_range_toast(a, 0, want);
        CHECK_STR(std::string(ui.context().toast.view()).c_str(), want.c_str());
        CHECK_EQ(ui.context().toast.top, true);
    }
    ui.tick(40775);
    CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));   // the card stays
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
    ui.on_button(Button::Plus, ButtonEvent::Short, 41140 + Ui::kConfirmWindowMs);   // the focus was kept on the last unit -> Compat
    CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Compat));
    ui.on_button(Button::Plus, ButtonEvent::Short, 41145 + Ui::kConfirmWindowMs);   // Compat -> Delete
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
    const std::size_t n0 = specsec::to_wire(r, w);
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
    return {w.begin(), w.begin() + std::ptrdiff_t(n0)};
}

// The same run as a version 7 section (what the K2 stores now): cells by id, no matrix.
static std::vector<uint8_t> spec_wire_v7(unsigned p, unsigned f, unsigned s, unsigned fail_count = 1) {
    const std::vector<uint8_t> v6 = spec_wire(p, f, s, fail_count);
    struct Ctx { const std::vector<uint8_t> *w; } ctx{&v6};
    const auto cell = [](const void *c, std::size_t id) {
        const std::vector<uint8_t> &w = *static_cast<const Ctx *>(c)->w;
        const std::size_t i = specsec::tool_index(sc::Check(id));
        return i < specsec::kToolCells ? specsec::get_cell(w.data(), w.size(), i) : specsec::Cell{};
    };
    const auto fails = [](const void *c, std::size_t id) {
        const std::vector<uint8_t> &w = *static_cast<const Ctx *>(c)->w;
        const std::size_t i = specsec::tool_index(sc::Check(id));
        return i < specsec::kToolCells ? std::uint16_t(specsec::get_fails(w.data(), w.size(), i)) : std::uint16_t(0);
    };
    specsec::rec::Head h;
    h.end = specsec::End::Done; h.families = sc::kFamAll;
    specsec::ToolWire w{};
    const std::size_t n = specsec::rec::write(h, cell, fails, &ctx, nullptr, {}, w);
    return {w.begin(), w.begin() + std::ptrdiff_t(n)};
}

// The PD SPEC section's seen line: the saved run's repeat count and the age of the last repeat (no clock: this boot's uptime, else boots).
static void test_seen_text() {
    StrBuf<32> s;
    auto text = [&](const rc::RunSeen *r, uint16_t boots, uint32_t up) { s.clear(); cards_seen_text(r, boots, up, s); return s.view(); };
    CHECK_STR(std::string(text(nullptr, 5, 100)).c_str(), "Full run not kept");
    rc::RunSeen r;
    CHECK_STR(std::string(text(&r, 5, 100)).c_str(), "Seen once");
    r = {3, 5, 40};
    CHECK_STR(std::string(text(&r, 5, 70)).c_str(), "Seen 3x, last <1m ago");
    CHECK_STR(std::string(text(&r, 5, 40 + 5 * 60 + 59)).c_str(), "Seen 3x, last 5m ago");
    CHECK_STR(std::string(text(&r, 5, 40 + 7200)).c_str(), "Seen 3x, last 2h ago");
    CHECK_STR(std::string(text(&r, 5, 10)).c_str(), "Seen 3x, last <1m ago");   // a stamp ahead of now: no negative age
    CHECK_STR(std::string(text(&r, 6, 10)).c_str(), "Seen 3x, last 1 boot ago");
    CHECK_STR(std::string(text(&r, 104, 10)).c_str(), "Seen 3x, last 99 boots ago");
    CHECK_STR(std::string(text(&r, 105, 10)).c_str(), "Seen 3x, last >99 boots ago");
    CHECK_STR(std::string(text(&r, 4, 10)).c_str(), "Seen 3x, last >99 boots ago");   // the counter wrapped or was reset
    r = {65535, 1, 0};
    CHECK_STR(std::string(text(&r, 1, 0xFFFFFFFFu)).c_str(), "Seen 65535x, last 1193046h ago");
    CHECK_EQ(fits_px(kLabelFont.adv, text(&r, 1, 0xFFFFFFFFu), 240 - 16 - 32), true);
    CHECK_EQ(fits_px(kLabelFont.adv, text(&r, 0, 0), 240 - 16 - 32), true);
}

static void test_spec_text() {
    const auto w = spec_wire(30, 2, 5);
    unsigned n[3];
    cards_spec_counts(w.data(), w.size(), n);
    CHECK_EQ(n[0], 30u); CHECK_EQ(n[1], 2u); CHECK_EQ(n[2], 5u);
    rc::Card c = make_card(0x1A2B3C4D, "Anker 735");
    CHECK_EQ(cards_has_test(c), true);
    using V = kit::Verdict;
    StrBuf<32> s;
    cards_tally_note_text(c, &n, s);
    CHECK_STR(s.view().data(), "Scan 4/4 pass, spec 30/32");   // make_card: PD, QC2, a range and a capped range passed; QC3 and AFC did not run
    const unsigned only[3] = {41, 0, 0};
    c = rc::Card{};
    CHECK_EQ(cards_has_test(c), false);
    s.clear(); cards_tally_note_text(c, &only, s);
    CHECK_STR(s.view().data(), "Spec 41/41 pass");           // a missing side is left out
    const unsigned worst[3] = {999, 999, 999};
    c = make_card(1, "x");
    s.clear(); cards_tally_note_text(c, &worst, s);
    CHECK_EQ(s.view().size() <= 32, true);
    CHECK_EQ(int(s.view().size() * kLabelFont.adv <= size_t(kit::note_max_px(kit::kMarkX))), 1);
    // S icon: red any fail; amber any unverified (skips alone stay green); green.
    std::uint8_t ic[2];
    const auto w_fail = spec_wire(30, 2, 5), w_skip = spec_wire(30, 0, 5);
    cards_tail_icons(c, w_fail.data(), w_fail.size(), ic);
    CHECK_EQ(int(ic[1]), int(V::Fail)); CHECK_EQ(int(ic[0]), int(V::Partial));
    cards_tail_icons(rc::Card{}, w_skip.data(), w_skip.size(), ic);
    CHECK_EQ(int(ic[1]), int(V::Pass)); CHECK_EQ(int(ic[0]), int(V::None));
    specsec::ToolResult ur;
    ur.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        ur.cells[i] = specsec::make_cell(i == 3 ? sc::Verdict::Unverified : sc::Verdict::Pass, sc::Skip::None, 0);
    specsec::ToolWire uw{};
    const std::size_t un = specsec::to_wire(ur, uw);
    CHECK_EQ(cards_spec_unverified(uw.data(), un), 1u);
    cards_tail_icons(rc::Card{}, uw.data(), un, ic);
    CHECK_EQ(int(ic[1]), int(V::Partial));
}

// A version 7 section reads on the Cards page as the same run stored as version 6: counts, icons, claim, every Results row's text and
// the walk through the section.
static void test_spec_v7_section() {
    for (const auto &pfs : {std::array<unsigned, 4>{30, 2, 5, 1}, {41, 0, 0, 1}, {10, 1, 0, 1234}, {0, 0, 0, 1}}) {
        const auto a = spec_wire(pfs[0], pfs[1], pfs[2], pfs[3]), b = spec_wire_v7(pfs[0], pfs[1], pfs[2], pfs[3]);
        CHECK_EQ(specsec::wire_version(b.data(), b.size()), unsigned(specsec::rec::kVer));
        CHECK_COND(specsec::wire_valid(b.data(), b.size()));
        unsigned na[3], nb[3];
        cards_spec_counts(a.data(), a.size(), na);
        cards_spec_counts(b.data(), b.size(), nb);
        for (int k = 0; k < 3; ++k) CHECK_EQ(na[k], nb[k]);
        CHECK_EQ(cards_spec_unverified(a.data(), a.size()), cards_spec_unverified(b.data(), b.size()));
        std::uint8_t ia[2], ib[2];
        cards_tail_icons(rc::Card{}, a.data(), a.size(), ia);
        cards_tail_icons(rc::Card{}, b.data(), b.size(), ib);
        CHECK_EQ(int(ia[1]), int(ib[1]));
        const sc::Claim ca = specsec::claim_of(a.data(), a.size()), cb = specsec::claim_of(b.data(), b.size());
        CHECK_EQ(int(ca.code), int(cb.code));
        CHECK_EQ(int(ca.from), int(cb.from));
        specsec::ToolResult ra, rb;
        CHECK_COND(specsec::from_wire(a.data(), a.size(), ra) && specsec::from_wire(b.data(), b.size(), rb));
        CHECK_EQ(int(ra.end), int(rb.end));
        for (int row = 0; row < int(specsec::kToolCells); ++row) {
            const int t = k2::spectext::view_tool(row);
            StrBuf<32> ta, tb;
            kit::ResultRowSpec oa, ob;
            k2::spectext::tool_unit(row, specsec::get_cell(a.data(), a.size(), std::size_t(t)), false, ta, oa, 0, specsec::get_fails(a.data(), a.size(), std::size_t(t)));
            k2::spectext::tool_unit(row, specsec::get_cell(b.data(), b.size(), std::size_t(t)), false, tb, ob, 0, specsec::get_fails(b.data(), b.size(), std::size_t(t)));
            for (std::size_t k = 0; k < std::size(oa.cells); ++k) CHECK_STR(std::string(oa.cells[k].label).c_str(), std::string(ob.cells[k].label).c_str());
        }
    }
    // the page: a card whose only section is a version 7 one opens on it and walks every row to Compat
    g_stub = StubState();
    stub_cards_reset();
    rc::Card seed{};
    seed.id = {0x44444444, 0x0B05, 0x9ABC};
    seed.num_pdos = 3;
    CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire_v7(30, 2, 5))), int(rc::Err::Ok));
    Ui &ui = open_cards(60000);
    CardsPage &p = *ui.cards_page();
    CHECK_EQ(p.count(), 1);
    ui.tick(60200);
    ui.on_button(Button::Ok, ButtonEvent::Short, 60400);
    ui.tick(60450);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    for (int i = 0; i < int(specsec::kToolCells) + 5; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, 60600 + i * 10);
        ui.tick(60605 + i * 10);
        if (p.mode() != CardsPage::Mode::Spec) break;
        CHECK_EQ(p.row(), i + 1 < int(specsec::kToolCells) ? i + 1 : int(specsec::kToolCells) - 1);
    }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Compat));
    stub_cards_reset();
}

// A section from a check that failed over 255 times shows the true count; a v2 section shows the byte it has.
static void test_spec_true_count() {
    const auto w = spec_wire(10, 1, 0, 1234);
    CHECK_COND(w.size() > specsec::kToolWireV5);
    int fi = -1;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        if (specsec::get_cell(w.data(), w.size(), i).verdict() == sc::Verdict::Fail) { fi = int(i); break; }
    CHECK_EQ(fi >= 0, true);
    StrBuf<48> text;
    int fv = 0;   // its Results row (the rows are grouped)
    while (k2::spectext::view_tool(fv) != fi) ++fv;
    k2::spectext::check_toast(int(k2::spectext::view_check(std::size_t(fv))), specsec::get_cell(w.data(), w.size(), std::size_t(fi)), text,
                              specsec::get_fails(w.data(), w.size(), std::size_t(fi)));
    CHECK_COND(text.view().find("1234 fail") != std::string_view::npos);
    unsigned n[3];
    cards_spec_counts(w.data(), w.size(), n);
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
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Compat));     // down past the last check: Compat (then Delete)
    ui.on_button(Button::Plus, ButtonEvent::Short, 61400);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));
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
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Compat));     // no section below the last unit: Compat (then Delete)
    ui.on_button(Button::Plus, ButtonEvent::Short, 63150);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));
    for (int i = 0; i < 5; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 63200 + i * 10);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));     // and it stops there
    ui.on_button(Button::Back, ButtonEvent::Short, 63300);
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    stub_cards_reset();
}

// PD Spec > Last result opens the card as the third menu: Compat would be a fourth, so its stop is left out (down goes to Delete).
static void test_no_compat_stop_at_full_depth() {
    g_stub = StubState();
    stub_cards_reset();
    rc::Card seed{};
    seed.id = {0x22222222, 0x0B05, 0x5678};
    seed.num_pdos = 3;
    CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(41, 0, 0))), int(rc::Err::Ok));
    static Ui ui;
    uint32_t t = 70000;
    ui.init(t); ui.tick(t);
    ui.goto_page(uint8_t(Page::Lines), t += 50);
    CHECK_EQ(ui.push_menu(Menu::Tools, t += 50), true);
    CHECK_EQ(ui.push_menu(Menu::PdSpec, t += 50), true);
    ui.context().keep.pdspec.open_card = seed.card_no;
    CHECK_EQ(ui.push_menu(Menu::Cards, t += 50), true);
    ui.tick(t += 50);
    CHECK_EQ(ui.menu_depth(), unsigned(kMaxMenuDepth));
    CardsPage &p = *ui.cards_page();
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    for (int i = 0; i < int(specsec::kToolCells) + 5 && p.mode() == CardsPage::Mode::Spec; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 10);
        ui.tick(t += 5);
    }
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Delete));
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 10);   // and up from Delete is the section again
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
    while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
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
    CHECK_STR(tool_name(11), "Sink library");
    CHECK_EQ(tool_menu(11) == Menu::Twin, 1);
    CHECK_EQ(int(tool_readiness(11, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(k2::strpack::cells_rt(tool_hint(11)) <= 24, 1);   // "" where the name says it (explainer notes went)
    CHECK_STR(tool_name(8), "PD diagnosis");
    CHECK_EQ(tool_menu(8) == Menu::Diagnosis, 1);
    CHECK_STR(tool_name(9), "Charger library");
    CHECK_EQ(tool_menu(9) == Menu::Cards, 1);
    CHECK_EQ(tool_menu(2) == Menu::Spoof, 1);
    CHECK_EQ(tool_menu(10) == Menu::Diag, 1);
    CHECK_EQ(int(tool_readiness(8, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(int(tool_readiness(9, SetupState{}, false).level), int(ToolLevel::Ready));
    CHECK_EQ(k2::strpack::cells_rt(tool_hint(9)) <= 24, 1);
}

// K2_DUMP=dir: the FH22 card (#18, from the golden fixtures) as the user sees it, 1:1 at rotation 3 (buttons at the bottom), into
// dir/k2_cards_<name>.panel: the list, the open card, and the detail screen of its PD fixed row, a legacy row and a range row.
// Not a check: the before/after renders of a layout change (tools/panel2png.py dir out --scale 2).
// OK on a card row raises a toast: every group and range over every reason, verdict and engine detail code the firmware can store,
// every handover outcome, Xiaomi chain and list count, reads whole in the toast (at most kToastCells, never empty).
static void test_toasts_never_overflow() {
    StrBuf<48> s;
    auto fits = [&](const char *what, unsigned i) {
        const bool ok = !s.view().empty() && s.size() <= unsigned(kToastCells);
        if (!ok) std::printf("toast %s %u: '%s' (%u cells)\n", what, i, s.c_str(), unsigned(s.size()));
        CHECK_EQ(ok, true);
    };
    for (unsigned g = 0; g < rc::kGroups; ++g)
        for (const rc::GV verdict : {rc::GV::Fail, rc::GV::Skip, rc::GV::Pass})
            for (unsigned why = 0; why < rc::kReasonCount; ++why)
                for (unsigned detail = 0; detail < 256; ++detail)
                    for (const uint16_t max_mv : {uint16_t(0), uint16_t(20000)})
                        for (const uint16_t fail_mv : {uint16_t(0), uint16_t(9000), uint16_t(48000)}) {
                            // The quick gate takes every detail code at the widest levels, and every level at two codes.
                            if (!full_gate() && detail > 1 && !(max_mv && fail_mv == 48000)) continue;
                            rc::Card c = cardfx::fh22_full();
                            c.group[g] = {verdict, max_mv, uint8_t(detail), uint8_t(why), fail_mv};
                            cards_group_toast(c, g, s);
                            fits("group", g);
                        }
    for (const rc::GV verdict : {rc::GV::Fail, rc::GV::Skip, rc::GV::Pass}) {   // the UFCS modes: as many as fit
        rc::Card c = cardfx::ufcs_modes();
        c.ufcs[3] = {255, 511, 127};
        c.group[unsigned(ct::Group::Ufcs)] = {verdict, 20000, 0, 0, 0};
        cards_group_toast(c, unsigned(ct::Group::Ufcs), s);
        fits("ufcs", 0);
    }
    for (unsigned r = 0; r < 2; ++r)
        for (const unsigned fail : {0u, 33u, 255u})
            for (const unsigned mx : {0u, 194u, 255u})
                for (const unsigned fold : {0u, 255u}) {
                    rc::Card c = cardfx::fh22_full();
                    c.range[r].fail_dv = uint16_t(fail);
                    c.range[r].max_dv = uint16_t(mx);
                    c.range[r].lo_dv = 33; c.range[r].hi_dv = 255; c.range[r].ma = 6250;
                    c.sweep[r].fold_dv = uint16_t(fold); c.sweep[r].fold_from_dv = uint16_t(fold);
                    cards_range_toast(c, r, s);
                    fits("range", r);
                }
    rc::deep::MiSection m;
    for (unsigned code = 1; code < 256; ++code) {
        m.chain = uint8_t(code); m.n = 0;
        cards_note_toast(NoteKind::Mi, m, s);
        fits("mi chain", code);
    }
    m.chain = mi_unlock::kCodeVerified;
    for (unsigned n = 0; n <= unsigned(mi_unlock::kMaxModes); ++n) {
        m.n = uint8_t(n);
        for (unsigned i = 0; i < n; ++i) m.mode[i] = {0, 0xC9903278u, 200, 120, uint8_t(i % 2 ? ct::Verdict::Fail : ct::Verdict::Pass), 0};
        cards_note_toast(NoteKind::Mi, m, s);
        fits("mi modes", n);
    }
}

// The UFCS toast lists the modes the charger advertises, as many as fit; a Light card's rows say "Advertised" / "Detected".
static void test_toast_words() {
    StrBuf<48> s;
    const rc::Card u = cardfx::ufcs_modes();
    cards_group_toast(u, unsigned(ct::Group::Ufcs), s);
    CHECK_STR(s.view().data(), "3.3-5.5V 5A, 5-11V 3A");
    rc::Card c = cardfx::fh22_full();
    c.level = ct::Level::Light;
    for (unsigned i = 0; i < c.n_ranges; ++i) { c.range[i].max_dv = 0; c.range[i].fail_dv = 0; }
    c.group[0] = {rc::GV::Pass, 0, 0, 0};
    c.group[unsigned(ct::Group::Qc2)] = {rc::GV::Pass, 0, uint8_t(k2::fc::Fail::Detected), 0};
    cards_group_toast(c, 0, s);
    CHECK_STR(s.view().data(), "Advertised");
    cards_range_toast(c, 0, s);
    CHECK_STR(s.view().data(), "Advertised 9-20V 1A");
    cards_group_toast(c, unsigned(ct::Group::Qc2), s);
    CHECK_STR(s.view().data(), "Detected at 5V");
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

// Rings off: the Report cards and Black Box pages say "Storage off" in every rotation (the truncation walk checks the copy);
// Baseus FH22 (2026-12-08): a Class A charger's QC units as the open card shows them: QC3B is one dim "Class A" word, never amber
// partial chips. K2_DUMP=dir writes dir/k2_cards_qc3b_class_a_r<rot>.panel (the before/after renders).
static void test_qc3b_class_a_card() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    using A = ct::Algorithm;
    using V = ct::Verdict;
    const auto st = [](A a, unsigned mv, V v, unsigned meas, ct::Reason r = ct::Reason::None) {
        ct::Step s; s.algorithm = a; s.group = ct::group(a); s.mv = uint16_t(mv); s.verdict = v; s.measured_mv = uint16_t(meas); s.reason = r;
        s.continuous = a == A::Qc3 || a == A::Qc3ClassB;
        return s;
    };
    const ct::Reason ca = ct::Reason::ClassAOnly;
    const std::vector<ct::Step> steps{
        st(A::Qc2, 5000, V::Pass, 5004), st(A::Qc2, 9000, V::Pass, 8996), st(A::Qc2, 12000, V::Pass, 11995),
        st(A::Qc2ClassB, 20000, V::Skip, 11990, ca),
        st(A::Qc3, 5000, V::Pass, 5005), st(A::Qc3, 9000, V::Pass, 8798), st(A::Qc3, 12000, V::Pass, 11794),
        st(A::Qc3, 9000, V::Pass, 8998), st(A::Qc3, 5000, V::Pass, 5004),
        st(A::Qc3ClassB, 5000, V::Pass, 5004), st(A::Qc3ClassB, 12000, V::Pass, 11795), st(A::Qc3ClassB, 20000, V::Skip, 11991, ca),
        st(A::Qc3ClassB, 12000, V::Skip, 0, ca), st(A::Qc3ClassB, 5000, V::Skip, 0, ca)};
    ct::Evidence ev;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0xF9B73CB9, .vid = 0x2717, .pid = 0, .pdp_w = 140},
                           {.fw = 0x0FCB3128, .boots = 16, .uptime_s = 341}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Baseus 140W");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 90000;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        ui.tick(t += 200);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        for (int i = 0; i < 64; ++i) ui.tick(t += 100);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        if (dir) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cards_qc3b_class_a_r%u.panel", dir, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    stub_cards_reset();
}

// QC3 reads the maximum the run's 20 V climb reached (2026-12-28): Class A 11.9 V and 13.6 V tops, a 20 V charger, a failed 9 V level
// (chips stay) and a card without per-step records (as before). K2_DUMP=dir writes dir/k2_cards_qc3max_<case>_r<rot>.panel.
static void test_qc3_max_cards() {
    namespace ct = charger_test;
    using A = ct::Algorithm;
    using V = ct::Verdict;
    const auto st = [](A a, unsigned mv, V v, unsigned meas, ct::Reason r = ct::Reason::None) {
        ct::Step s; s.algorithm = a; s.group = ct::group(a); s.mv = uint16_t(mv); s.verdict = v; s.measured_mv = uint16_t(meas); s.reason = r;
        s.continuous = a == A::Qc3 || a == A::Qc3ClassB;
        return s;
    };
    const ct::Reason ca = ct::Reason::ClassAOnly, to = ct::Reason::Timeout;
    struct Case { const char *name; unsigned top; V v9; bool steps; };
    const Case cases[] = {{"a119", 11944, V::Pass, true}, {"a136", 13561, V::Pass, true}, {"b20", 19944, V::Pass, true},
                          {"9fail", 11944, V::Fail, true}, {"old", 11944, V::Pass, false}};
    const char *dir = std::getenv("K2_DUMP");
    for (const Case &k : cases) {
        g_stub = StubState();
        stub_cards_reset();
        const bool b = k.top > 19000;
        const std::vector<ct::Step> steps{
            st(A::Qc2, 5000, V::Pass, 5004), st(A::Qc2, 9000, V::Pass, 8996), st(A::Qc2, 12000, V::Pass, 11995),
            st(A::Qc2ClassB, 20000, b ? V::Pass : V::Skip, b ? 19990u : 11990u, b ? ct::Reason::None : ca),
            st(A::Qc3, 5000, V::Pass, 5005), st(A::Qc3, 9000, k.v9, k.v9 == V::Pass ? 8798u : 6100u, k.v9 == V::Pass ? ct::Reason::None : to),
            st(A::Qc3, 12000, V::Pass, 11794), st(A::Qc3, 9000, V::Pass, 8998), st(A::Qc3, 5000, V::Pass, 5004),
            st(A::Qc3ClassB, 20000, b ? V::Pass : V::Skip, k.top, b ? ct::Reason::None : ca),
            st(A::Qc3ClassB, 12000, b ? V::Pass : V::Skip, b ? 11990u : 0u, b ? ct::Reason::None : ca),
            st(A::Qc3ClassB, 5000, b ? V::Pass : V::Skip, b ? 5004u : 0u, b ? ct::Reason::None : ca)};
        ct::Evidence ev;
        rc::Card c = rc::build(steps, ev, {}, {.fp = 0xF9B73CB9, .vid = 0x2717, .pid = 0, .pdp_w = 65},
                               {.fw = 0x0FCB3128, .boots = 16, .uptime_s = 341}, ct::State::Done, ct::Reason::None);
        std::strcpy(c.name, "QOOVI 10K");
        rc::Card prev;
        bool had = false;
        CHECK_EQ(int(rc::hw::put(c, prev, had, {}, k.steps ? std::span<const ct::Step>(steps) : std::span<const ct::Step>())), int(rc::Err::Ok));
        uint32_t t = 90000;
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            Ui &ui = open_cards(t += 1000);
            ui.set_rotation(rot, t += 50);
            ui.tick(t += 200);
            ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
            for (int i = 0; i < 64; ++i) ui.tick(t += 100);
            CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
            if (dir) {
                char path[4096];
                std::snprintf(path, sizeof path, "%s/k2_cards_qc3max_%s_r%u.panel", dir, k.name, unsigned(rot));
                if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
            }
            while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
        }
    }
    stub_cards_reset();
}

// A full Deep card (stepsfx::ugreen_deep, styled after the UGREEN 65W card 13 of 2026-12-10: FCP, SCP, AFC, VOOC, VIVO, PD, PPS, AVS,
// Xiaomi, QC2, QC2B, QC3, QC3B, QC3+, UFCS in run order) reads PD first (user, 2026-12-10): PD, QC2, QC2B, QC3, QC3B, QC3+, UFCS, FCP, SCP, AFC, Xiaomi, the folded rows
// last. K2_DUMP=dir: dir/k2_cards_full_deep_r<rot>_k<n>.panel (the grid scrolled n lines).
// A card whose handover faulted or rebooted the K2 (user, 2026-12-10): the head's id line reads the warning in kError, as the charger
// test's Results put it in place of the best line, also over a PD SPEC card's "CHARGER TEST" header; any other outcome keeps the line.
static void test_card_head_warns_of_a_bad_handover() {
    namespace ct = charger_test;
    const std::vector<ct::Step> steps = stepsfx::ugreen_deep(mi_unlock::kCodeFinished);
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 195000;
    unsigned red[5] = {};
    const ct::HandoverOutcome outs[5] = {ct::HandoverOutcome::FellBack, ct::HandoverOutcome::Fault, ct::HandoverOutcome::Reboot,
                                         ct::HandoverOutcome::Reboot, ct::HandoverOutcome::Dark};
    for (unsigned k = 0; k < 5; ++k) {
        g_stub = StubState();
        stub_cards_reset();
        rc::Card c = rc::build(steps, ct::Evidence{}, {}, {.fp = 0x5A3C9E01, .vid = 0x2B89, .pid = 0, .pdp_w = 65},
                               {.fw = 0x0FCB3128, .boots = 16, .uptime_s = 341}, ct::State::Done, ct::Reason::None);
        std::strcpy(c.name, "UGREEN 65W");
        c.handover = outs[k];
        rc::Card prev;
        bool had = false;
        CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
        if (k == 3) { rc::Card seed = c; CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, 2, 5))), int(rc::Err::Ok)); }   // a PD SPEC card
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(0, t += 50);
        ui.tick(t += 200);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        for (int i = 0; i < 64; ++i) ui.tick(t += 100);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        for (int y = 40; y < 58; ++y)
            for (int x = 0; x < LCD_WIDTH; ++x) red[k] += g_panel[y * LCD_WIDTH + x] == kError;
        if (dir && (k == 2 || k == 4)) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cards_handover_%s.panel", dir, k == 2 ? "reboot" : "dark");
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    CHECK_EQ(red[0], 0u);
    CHECK_EQ(red[1] > 20u, true);
    CHECK_EQ(red[2] > red[1], true);   // "Rebooted in the handover" is the longer line
    CHECK_EQ(red[3], red[2]);          // the same line over the PD SPEC card's header
    CHECK_EQ(red[4] > 20u, true);      // the dark charger's line
    stub_cards_reset();
}
static void test_full_deep_card_reads_pd_first() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    using A = ct::Algorithm;
    using V = ct::Verdict;
    const std::vector<ct::Step> steps = stepsfx::ugreen_deep(mi_unlock::kCodeFinished);
    {   // the grid's row order, as the open card builds it
        result_layout::CompactGrid g;
        std::array<result_layout::CompactLine, result_layout::kMaxLines> lines;
        const size_t n = result_layout::build_compact(g, result_layout::kGridMetrics, lines, steps, {.headers = false});
        std::string order;
        for (size_t i = 0; i < n; ++i) {
            if (!lines[i].head()) continue;
            char d[16];
            if (!order.empty()) order += ',';
            order += strpack::unpack(result_layout::row_label(g, lines[i].row()), d);
        }
        CHECK_STR(order.c_str(), "PD,QC2,QC2B,QC3,QC3B,QC3+,UFCS,FCP,SCP,AFC,Xiaomi,Skipped,None");
    }
    ct::Evidence ev;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0x5A3C9E01, .vid = 0x2B89, .pid = 0, .pdp_w = 65},
                           {.fw = 0x0FCB3128, .boots = 16, .uptime_s = 341}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "UGREEN 65W");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 95000;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        ui.tick(t += 200);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        for (int i = 0; i < 64; ++i) ui.tick(t += 100);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        for (unsigned k = 0; dir && k < 15; k += 3) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cards_full_deep_r%u_k%u.panel", dir, unsigned(rot), k);
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
            for (int j = 0; j < 3; ++j) { ui.on_button(Button::Plus, ButtonEvent::Short, t += 200); for (int i = 0; i < 8; ++i) ui.tick(t += 50); }
        }
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    stub_cards_reset();
}

// A Light run's saved card (user 2026-12-23): no framed cell; what ran or was detected is green, the levels nobody asked stand
// struck on their family's "Skipped" line. K2_DUMP=dir: dir/k2_cards_light_r<rot>.panel.
static void test_light_run_card() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    using A = ct::Algorithm;
    using V = ct::Verdict;
    const auto st = [](A a, unsigned mv, V v, ct::Reason r = ct::Reason::None, unsigned ma = 0) {
        ct::Step s; s.algorithm = a; s.group = ct::group(a); s.mv = uint16_t(mv); s.verdict = v; s.reason = r; s.ma = uint16_t(ma);
        s.measured_mv = uint16_t(v == V::Pass ? mv + 8 : 0);
        return s;
    };
    const ct::Reason light = ct::Reason::LightLevel, listed = ct::Reason::Advertised;
    std::vector<ct::Step> steps{
        st(A::Qc3, 5000, V::Pass), st(A::Qc3, 9000, V::Skip, light), st(A::Qc3, 12000, V::Skip, light),
        st(A::Scp, 5000, V::Pass), st(A::Scp, 10000, V::Skip, listed, 2250), st(A::Scp, 12000, V::Skip, listed, 2250),
        st(A::Scp, 4500, V::Skip, listed, 2250), st(A::Vivo, 5000, V::Pass), st(A::Vivo, 9000, V::Skip, light),
        st(A::Vivo, 11000, V::Skip, light)};
    steps[7].detail = uint8_t(fc::Fail::Detected);   // the VIVO row only answers: "detected"
    ct::Evidence ev;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0x0BADCAFE, .vid = 0, .pid = 0, .pdp_w = 65},
                           {.fw = 0x0FCB3128, .boots = 3, .uptime_s = 60}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "UGREEN 65W");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 97000;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        ui.tick(t += 200);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        for (int i = 0; i < 64; ++i) ui.tick(t += 100);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        CHECK_EQ(std::count(g_panel, g_panel + size_t(LCD_WIDTH) * LCD_HEIGHT, kOk) > 0, true);   // what ran is green
        if (dir) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cards_light_r%u.panel", dir, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    stub_cards_reset();
}

// The SCP deep sweep on a card (user 2026-12-08, Q5' b): the stored steps keep the sweep row (step format 2), so the open card's SCP
// label wears the "S" in the sweep's tone, the level chips stay the fixed rows. K2_DUMP=dir: dir/k2_cards_scp_sweep_r<rot>.panel.
static void test_scp_sweep_card() {
    g_stub = StubState();
    stub_cards_reset();
    namespace ct = charger_test;
    using A = ct::Algorithm;
    using V = ct::Verdict;
    const auto st = [](unsigned mv, V v, unsigned ma, uint32_t pdo = 0) {
        ct::Step s; s.algorithm = A::Scp; s.group = ct::Group::Scp; s.mv = uint16_t(mv); s.verdict = v; s.measured_mv = uint16_t(mv + 10);
        s.ma = uint16_t(ma); s.pdo = pdo;
        if (pdo) s.detail = ct::kDetailSweep;
        return s;
    };
    const std::vector<ct::Step> steps{st(5000, V::Pass, 0), st(10000, V::Pass, 2250), st(11000, V::Pass, 2250), st(4500, V::Skip, 4000),
                                      st(11000, V::Pass, 3000, 11000u << 16 | 4500u), st(5000, V::Pass, 4000)};
    ct::Evidence ev;
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0xF9B73CB9, .vid = 0x2717, .pid = 0, .pdp_w = 140},
                           {.fw = 0x0FCB3128, .boots = 16, .uptime_s = 341}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Baseus 140W");
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 95000;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        ui.tick(t += 200);
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 200);
        for (int i = 0; i < 64; ++i) ui.tick(t += 100);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        unsigned ok_ink = 0;
        for (size_t i = 0; i < size_t(LCD_WIDTH) * LCD_HEIGHT; ++i) ok_ink += g_panel[i] == kOk;
        CHECK_EQ(ok_ink > 0, true);
        if (dir) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_cards_scp_sweep_r%u.panel", dir, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    stub_cards_reset();
}

// K2_DUMP=dir writes each rotation's panel.
// The PD SPEC section's seen line: a spec-only card whose kept run was seen 3 times this boot, then one that keeps no run. The line is
// drawn (pixels in its band) and the grid starts under it. K2_DUMP=dir: dir/k2_cards_spec_seen_<run|norun>_r<rot>.panel.
static void test_spec_seen_line() {
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 120000;
    for (int kept = 1; kept >= 0; --kept) {
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            g_stub = StubState();
            stub_cards_reset();
            rc::Card a = make_card(0x11111111, "Both");   // a run file is kept only for a card with a charger test
            CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
            rc::Card seed = make_card(0x11111111, "Both");
            CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, 2, 5))), int(rc::Err::Ok));
            if (kept) {
                CHECK_EQ(int(rc::hw::put_run(seed.card_no, 64, [](void *, std::size_t, std::span<std::uint8_t> o) { std::fill(o.begin(), o.end(), 7); },
                                             nullptr)), int(rc::Err::Ok));
                rc::RunSeen s;
                CHECK_EQ(int(rc::hw::bump_run(seed.card_no, s)), int(rc::Err::Ok));
                CHECK_EQ(int(rc::hw::bump_run(seed.card_no, s)), int(rc::Err::Ok));
                CHECK_EQ(s.times, 3);
            }
            static Ui ui;   // opened as PD Spec > Last result does: on the card's section
            ui.init(t += 1000); ui.tick(t);
            ui.set_rotation(rot, t += 50);
            ui.goto_page(uint8_t(Page::Lines), t += 50);
            CHECK_EQ(ui.push_menu(Menu::PdSpec, t += 50), true);
            ui.context().keep.pdspec.open_card = seed.card_no;
            CHECK_EQ(ui.push_menu(Menu::Cards, t += 50), true);
            for (int i = 0; i < 64 && (i < 4 || ui.painting()); ++i) ui.tick(t += 100);
            CardsPage &p = *ui.cards_page();
            CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
            if (dir) {
                char path[4096];
                std::snprintf(path, sizeof path, "%s/k2_cards_spec_seen_%s_r%u.panel", dir, kept ? "run" : "norun", unsigned(rot));
                if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
            }
            while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
        }
    }
    stub_cards_reset();
}

static void test_storage_off() {
    g_stub = StubState();
    stub_cards_reset();
    k2_stub_rings_off = true;
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 80000;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        for (Menu m : {Menu::Cards}) {
            Ui &ui = open_cards(t += 1000);
            ui.set_rotation(rot, t += 50);
            ui.goto_page(uint8_t(Page::Lines), t += 50);
            ui.push_menu(m, t += 50);
            ui.tick(t += 200); ui.tick(t += 200);
            for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
            CHECK_EQ(ui.painting(), false);
            CHECK_EQ(ui.menu() == m, 1);
            if (!dir) continue;
            char path[4096];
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
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        for (int pick = 0; pick < 2; ++pick) {
            Ui &ui = open_cards(t += 1000);
            ui.set_rotation(rot, t += 50);
            CHECK_EQ(ui.cards_page()->count(), 4);
            for (int i = 0; i < pick * 2; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
            ui.tick(t += 200); ui.tick(t += 200);
            for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20);
            char path[4096];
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
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui &ui = open_cards(t += 1000);
        ui.set_rotation(rot, t += 50);
        const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 150); ui.tick(t += 50); };
        const auto shot = [&](const char *name) {
            ui.tick(t += 200); ui.tick(t += 200);
            for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20);
            char path[4096];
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
    for (int rot = 0; rot < rotations(); ++rot) {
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
            char path[4096];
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

// The open card (no steps stored): OK on any row raises its toast over the card head, the last row is a NOTES row, and the frame after
// the toast runs out is the frame before it, in rotation 0 and 3. OK on a PD SPEC row raises the check's toast.
static void test_card_toasts_page() {
    for (uint8_t rot : {uint8_t(0), uint8_t(3)}) {
        g_stub = StubState();
        stub_cards_reset();
        rc::Card fh = cardfx::fh22_full();   // handover tried: a NOTES row
        fh.handover = ct::HandoverOutcome::FellBack; fh.handover_ds = 32;
        CHECK_EQ(int(rc::hw::put(fh)), int(rc::Err::Ok));
        CHECK_EQ(int(rc::hw::put_spec(fh, spec_wire(30, 2, 5))), int(rc::Err::Ok));
        uint32_t t = 90000;
        Ui &ui = open_cards(t);
        ui.set_rotation(rot, t += 100);
        if (ui.menu() != Menu::Cards) ui.push_menu(Menu::Cards, t += 100);
        const auto calm = [&] { for (int i = 0; i < 64 && (i < 2 || ui.painting()); ++i) ui.tick(t += 100); };
        calm();
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100); calm();
        CardsPage &cp = *ui.cards_page();
        CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Detail));
        int rows = 0;
        std::string last;
        for (; rows < 40 && cp.mode() == CardsPage::Mode::Detail; ++rows) {
            const std::vector<uint16_t> before(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
            ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
            last = std::string(ui.context().toast.view());
            CHECK_EQ(last.empty(), false);
            CHECK_EQ(ui.context().toast.top, true);
            ui.tick(t += 50);
            for (int i = 0; i < 40; ++i) ui.tick(t += 100);   // the toast runs out
            calm();
            CHECK_EQ(ui.context().toast.active(t), false);
            const std::vector<uint16_t> after(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
            CHECK_EQ(after == before, true);
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); calm();
        }
        CHECK_STR(last.c_str(), "AVS after PPS: may be unused");     // the last row of the card: the Order note (PPS at 6, AVS at 7)
        CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Spec));        // then the PD SPEC section
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(ui.context().toast.len > 0, true);
        CHECK_STR(label(ui, Button::Ok), "View");
        calm();
    }
    stub_cards_reset();
}

// A card saved with its provenance: the Firmware and Cable rows close the card in every rotation, OK names the full build.
static void test_provenance_page() {
    namespace pv = k2::provenance;
    const char *dir = std::getenv("K2_DUMP");
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        g_stub = StubState();
        stub_cards_reset();
        rc::Card fh = cardfx::fh22_full();
        rc::Card prev;
        bool had = false;
        pv::Prov p;
        p.fw = k2::parse_fw("1.4.2-1234-abcd1234-dirty");
        p.seen = pv::Seen::Spoof; p.builtin = 1; p.max_a = 5; p.max_v = 20;   // the generic cable: the longest built-in label
        std::array<uint8_t, pv::kBytes> rec{};
        pv::encode(p, rec);
        CHECK_EQ(int(rc::hw::put(fh, prev, had, {}, {}, rec)), int(rc::Err::Ok));
        uint32_t t = 95000;
        Ui &ui = open_cards(t);
        ui.set_rotation(rot, t += 100);
        if (ui.menu() != Menu::Cards) ui.push_menu(Menu::Cards, t += 100);
        const auto calm = [&] { for (int i = 0; i < 64 && (i < 2 || ui.painting()); ++i) ui.tick(t += 100); };
        calm();
        ui.on_button(Button::Ok, ButtonEvent::Short, t += 100); calm();
        CardsPage &cp = *ui.cards_page();
        CHECK_EQ(int(cp.mode()), int(CardsPage::Mode::Detail));
        std::string fw, cable;
        for (int rows = 0; rows < 40 && cp.mode() == CardsPage::Mode::Detail; ++rows) {
            ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
            const std::string s(ui.context().toast.view());
            if (s.starts_with("1.4.2") || s.starts_with("Made with")) fw = s;
            if (s.starts_with("Cable") || s.starts_with("Spoof")) cable = s;
            for (int i = 0; i < 40; ++i) ui.tick(t += 100);
            calm();
            if (fw.size() && cable.empty() && dir) {   // the Cable row focused next: the render, each rotation
                ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); calm();
                char path[4096];
                std::snprintf(path, sizeof path, "%s/k2_cards_prov_r%d.panel", dir, int(rot));
                if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
                continue;
            }
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 100); calm();
        }
        CHECK_STR(fw.c_str(), "1.4.2-1234-abcd1234-dirty");
        CHECK_STR(cable.c_str(), "Cable Spoof generic 20V 5A");
    }
    stub_cards_reset();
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
        char path[4096];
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
    ui2.tick(70700); ui2.tick(70900); for (uint32_t k = 71000; k < 74000; k += 100) ui2.tick(k);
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
        char path[4096];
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
    ui4.tick(90700); ui4.tick(90900); for (uint32_t k = 91000; k < 94000; k += 100) ui4.tick(k);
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
            char path[4096];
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
static std::string grid_unit(const rc::Card &card, const CardGrid &g, int u, const CardNotes &notes = {}, const rc::deep::MiSection &mi = {}) {
    std::string s;
    UnitCells cells;
    cards_unit_cells(card, notes, mi, u, 208, cells);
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
    rc::Card mix = cardfx::grid_mix();
    mix.handover = ct::HandoverOutcome::NotTried;
    CardNotes none;
    cards_grid(mix, none, {}, 208, g);
    CHECK_EQ(int(g.units), 7);   // PD, PPS, QC2, QC3, FCP, SCP, AFC (display order): no notes
    const char *labels[7] = {"PD", "PPS", "QC2", "QC3", "FCP", "SCP", "AFC"};
    for (int u = 0; u < 7; ++u) {
        char d[16];
        CHECK_STR(std::string(strpack::unpack(cards_unit_label(mix, none, u), d)).c_str(), labels[u]);
    }
    // The failed fixed target and the EPR levels; the highest level that passed is 28 V (EPR), so no SPR top is stored.
    CHECK_STR(grid_unit(mix, g, 0).c_str(), "20V/F 28V/P 36V/S");
    CHECK_STR(grid_unit(mix, g, 1).c_str(), "3.3-11V/P/3A");
    CHECK_STR(grid_unit(mix, g, 2).c_str(), "12V/P");
    CHECK_STR(grid_unit(mix, g, 6).c_str(), "no reply/-");                  // AFC never answered: grey, its reason
    CHECK_STR(grid_unit(mix, g, 5).c_str(), "5V/P 9V/F");                   // SCP answered at 5 V, then failed 9 V
    // Sections: PD opens, the legacy protocols open their own.
    CHECK_EQ(int(g.line[0].section), 1);
    CHECK_EQ(int(g.line[g.first_line(2)].section), 1);
    CHECK_EQ(int(g.line[g.first_line(3)].section), 0);

    // FH22: the capped PPS range says where it stopped; the AVS range passes; nothing red.
    const rc::Card fh = cardfx::fh22_full();
    cards_grid(fh, none, {}, 208, g);
    std::string all;
    for (int u = 0; u < g.units; ++u) all += grid_unit(fh, g, u) + "|";
    CHECK_EQ(all.find("/F") == std::string::npos, true);
    // The sweep mark of a card without steps ("AVS+S" on the range's label): a fold is amber, a clean sweep green, a failed range
    // lends its own tone, no stored sweep no mark (user 2026-12-08: one rule with the charger-test grid).
    const auto marks = [&](const rc::Card &c) {
        std::string s;
        CardNotes nn;
        cards_grid(c, nn, {}, 208, g);
        for (int u = 0; u < g.units; ++u) {
            UnitCells uc;
            const int n = cards_unit_cells(c, nn, {}, u, 208, uc);
            for (int k = 0; k < n; ++k)
                if (uc[k].sweep != kit::Verdict::None) s += std::to_string(int(uc[k].sweep)) + " ";
        }
        return s;
    };
    rc::Card sw = cardfx::fh22_full();
    sw.sweep = {};
    CHECK_STR(marks(sw).c_str(), "");
    sw.sweep[0].peak_dv = 200;   // a clean sweep stored on range 0
    CHECK_STR(marks(sw).c_str(), (std::to_string(int(kit::Verdict::Pass)) + " ").c_str());
    sw.sweep[0].fold_dv = 194; sw.sweep[0].fold_from_dv = 200;
    CHECK_STR(marks(sw).c_str(), (std::to_string(int(kit::Verdict::Partial)) + " ").c_str());
    sw.range[0].fail_dv = 150;   // the range failed (no max reached): the mark takes the range's red, never green
    sw.range[0].max_dv = 0;
    CHECK_STR(marks(sw).c_str(), (std::to_string(int(kit::Verdict::Fail)) + " ").c_str());
    // Every line's cells fit their boxes (the grid's S16 cell label, 2 px each side), notes included.
    rc::deep::MiSection mi;
    mi.chain = mi_unlock::kCodeVerified; mi.n = 4;
    for (unsigned i = 0; i < 4; ++i) mi.mode[i] = {0, 0xC9903278u, 200, 120, uint8_t(ct::Verdict::Pass), 0};
    rc::Card noted = mix;
    noted.handover = ct::HandoverOutcome::InContract;
    noted.src_flags = uint8_t(rc::kSrcOppoSvid | (127u << 1));
    for (const rc::Card *c : std::initializer_list<const rc::Card *>{&mix, &fh, &noted}) {
        CardNotes notes;
        cards_notes(true, notes);
        cards_grid(*c, notes, mi, 208, g);
        for (int l = 0; l < g.lines; ++l) {
            const GridLine &ln = g.line[l];
            UnitCells cells;
            const int n = cards_unit_cells(*c, notes, mi, ln.unit, 208, cells);
            CHECK_EQ(ln.n >= 1 && ln.first + ln.n <= n, true);
            for (int k = 0; k < ln.n; ++k) {
                const Surface s{0, 0, 208, 200};
                const kit::CellRect r = kit::result_cell_rect(s, 0, 24, ln.n, k);
                const GridCell &cell = cells[ln.first + k];
                const int need = text_width(kSmall, cell.label) + 4;
                if (need > r.w) std::printf("grid cell '%s' %d px > %d px\n", cell.label, need, r.w);
                CHECK_EQ(need <= r.w, true);
            }
        }
    }
}

// Notes: one row each under the NOTES heading, a word per row (the Xiaomi modes a cell each); the first note's line carries the heading.
// A card's handover, OPPO SVID, SCP readout and lists are no rows (user, 2026-12-10).
static void test_notes_rows() {
    rc::Card c = cardfx::grid_mix();
    c.src_flags = uint8_t(rc::kSrcOppoSvid | (45u << 1));   // OPPO SVID listed, SCP cap 2.25 A: no rows
    c.handover = ct::HandoverOutcome::FellBack; c.handover_ds = 32;
    rc::deep::MiSection mi;
    mi.chain = mi_unlock::kCodeVerified; mi.n = 2;
    mi.mode[0] = {0xC0DC323Cu, 0xC0DC3264u, 110, 100, uint8_t(ct::Verdict::Pass), 0};
    mi.mode[1] = {0, 0xC8DC3278u, 110, 120, uint8_t(ct::Verdict::Skip), uint8_t(ct::Reason::CableLimit)};
    CardNotes notes;
    cards_notes(true, notes);
    CHECK_EQ(int(notes.n), 1);   // Xiaomi
    CardGrid g;
    cards_grid(c, notes, mi, 208, g);
    const int base = g.units - notes.n;
    CHECK_EQ(int(g.line[g.first_line(base)].heading), 1);
    CHECK_EQ(int(g.line[g.first_line(base)].section), 1);
    CHECK_STR(grid_unit(c, g, base, notes, mi).c_str(), "55W/P 66W/S");
    StrBuf<48> s;
    cards_note_toast(NoteKind::Mi, mi, s);
    CHECK_STR(s.view().data(), "Xiaomi 55W pass, 66W skip");
}

// The build and the cable a test was made with: two NOTES rows after the others, only when the card stores a record.
static void test_provenance_rows() {
    namespace pv = k2::provenance;
    rc::Card c = cardfx::grid_mix();
    c.handover = ct::HandoverOutcome::NotTried;
    pv::Prov p;
    p.fw = k2::parse_fw("1.4.2-3-abcd1234");
    p.seen = pv::Seen::Emarker; p.epr = true; p.max_a = 5; p.max_v = 50; p.vid = 0x2B01; p.pid = 0x4051;
    std::array<uint8_t, pv::kBytes> rec{};
    pv::encode(p, rec);
    CardNotes notes;
    cards_notes(false, notes);
    const int plain = notes.n;
    cards_notes(false, notes, rec);
    CHECK_EQ(int(notes.n), plain + 2);
    CHECK_EQ(int(notes.kind[plain]), int(NoteKind::Firmware));
    CHECK_EQ(int(notes.kind[plain + 1]), int(NoteKind::Cable));
    char d[16];
    CHECK_STR(std::string(strpack::unpack(cards_note_label(notes.kind[plain]), d)).c_str(), "Firmware");
    CHECK_STR(std::string(strpack::unpack(cards_note_label(notes.kind[plain + 1]), d)).c_str(), "Cable");
    CardGrid g;
    cards_grid(c, notes, {}, 208, g);
    const int base = g.units - notes.n;
    CHECK_STR(grid_unit(c, g, base + plain, notes).c_str(), "1.4.2-3/-");
    CHECK_STR(grid_unit(c, g, base + plain + 1, notes).c_str(), "5A 50V EPR/-");
    StrBuf<48> s;
    { pv::Prov q; cards_note_prov(notes, q); cards_note_toast(NoteKind::Firmware, {}, s, &q); }
    CHECK_STR(s.view().data(), "Made with 1.4.2-3-abcd1234");
    { pv::Prov q; cards_note_prov(notes, q); cards_note_toast(NoteKind::Cable, {}, s, &q); }
    CHECK_STR(s.view().data(), "Cable 5A 50V EPR");
    p.fw = k2::parse_fw("1.4.2-99999-abcd1234-dirty");   // too long with its words: the build alone
    pv::encode(p, rec);
    cards_notes(false, notes, rec);
    { pv::Prov q; cards_note_prov(notes, q); cards_note_toast(NoteKind::Firmware, {}, s, &q); }
    CHECK_STR(s.view().data(), "1.4.2-99999-abcd1234-dirty");
    // Every built-in spoof, "No e-marker" and "Not read" fit their cell (the truncation log fails the run on a cut).
    for (unsigned id = 0; id < 5; ++id) {
        p.seen = pv::Seen::Spoof; p.builtin = uint8_t(id + 1); p.max_a = 5; p.max_v = 20;
        pv::encode(p, rec);
        cards_notes(false, notes, rec);
        cards_grid(c, notes, {}, 208, g);
        const std::string cell = grid_unit(c, g, base + plain + 1, notes);
        CHECK_EQ(cell.starts_with("Spoof "), true);
        UnitCells uc;
        cards_unit_cells(c, notes, {}, base + plain + 1, 208, uc);
        CHECK_EQ(text_width(kSmall, uc[0].label) + 4 <= kit::result_cell_rect(Surface{0, 0, 208, 0}, 0, 24, 1, 0).w, true);
        if (id == 0) CHECK_STR(cell.c_str(), "Spoof 5A 20V/-");
        { pv::Prov q; cards_note_prov(notes, q); cards_note_toast(NoteKind::Cable, {}, s, &q); }
        CHECK_EQ(s.size() <= std::size_t(kToastCells), true);
    }
    for (pv::Seen k : {pv::Seen::NoEmarker, pv::Seen::NotRead}) {
        p.seen = k; p.builtin = 0;
        pv::encode(p, rec);
        cards_notes(false, notes, rec);
        cards_grid(c, notes, {}, 208, g);
        CHECK_STR(grid_unit(c, g, base + plain + 1, notes).c_str(), k == pv::Seen::NotRead ? "Not read/-" : "No e-marker/-");
    }
    rec[0] = 9;   // an unknown layout: no rows
    cards_notes(false, notes, rec);
    CHECK_EQ(int(notes.n), plain);
}

// The Order row: an SPR AVS range at a position after the first PPS range (the card keeps positions, pdspec::avs_follows_pps).
static void test_order_row() {
    rc::Card c = cardfx::fh22_full();   // PPS at 6, SPR AVS at 7: the list the finding was made for
    CHECK_EQ(cards_avs_late(c), true);
    CHECK_EQ(cards_avs_late(cardfx::grid_mix()), false);   // no AVS range at all
    for (unsigned i = 0; i < c.n_ranges; ++i) c.range[i].pos = 0;
    CHECK_EQ(cards_avs_late(c), false);   // positions 0: an older card, no claim
    const auto at = [&](unsigned pps, unsigned avs) {   // the ranges' order on the card is the run's, not the list's
        for (unsigned i = 0; i < c.n_ranges; ++i)
            c.range[i].pos = uint8_t(c.range[i].alg == uint8_t(ct::Algorithm::Pps) ? pps : c.range[i].alg == uint8_t(ct::Algorithm::SprAvs) ? avs : 0);
        return cards_avs_late(c);
    };
    CHECK_EQ(at(2, 3), true);
    CHECK_EQ(at(3, 2), false);   // AVS first: the order the spec asks for
    CHECK_EQ(at(4, 3), false);
    CHECK_EQ(at(0, 3), false);
    CHECK_EQ(at(2, 3), true);
    CardNotes notes;
    cards_notes(false, notes, {}, false);
    const int none = notes.n;
    cards_notes(true, notes, {}, true);
    CHECK_EQ(int(notes.n), none + 2);
    CHECK_EQ(int(notes.kind[0]), int(NoteKind::Mi));
    CHECK_EQ(int(notes.kind[1]), int(NoteKind::Order));
    cards_notes(false, notes, {}, true);
    CHECK_EQ(int(notes.n), none + 1);
    char d[16];
    CHECK_STR(std::string(strpack::unpack(cards_note_label(notes.kind[none]), d)).c_str(), "Order");
    CardGrid g;
    cards_grid(c, notes, {}, 208, g);
    const int base = g.units - notes.n;
    CHECK_STR(grid_unit(c, g, base + none, notes).c_str(), "AVS after PPS/~");
    StrBuf<48> s;
    CHECK_EQ(int(cards_note_toast(NoteKind::Order, {}, s)), int(FooterTone::Caution));
    CHECK_STR(s.view().data(), "AVS after PPS: may be unused");
    CHECK_EQ(s.size() <= std::size_t(kToastCells), true);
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

// The Library has a row for every list of a charger, the lists of one charger together (the lead, then the others newest first); a user-named
// list adds its card number so the rows differ. PD Spec's open_card lands on any of them at its section. K2_DUMP=dir: the list and the landing
// page in four rotations (k2_libl_list_r<n>, k2_libl_land_r<n>).
static void test_library_row_per_list() {
    g_stub = StubState();
    stub_cards_reset();
    rc::ListTag tags[3];
    const unsigned ws[3] = {45, 65, 20};
    std::uint16_t nos[4] = {};
    for (unsigned i = 0; i < 3; ++i) {
        pd::Pdo p[2];
        p[0].raw = 100u << 10 | 300u;
        p[1].raw = ((5000u + ws[i] * 100) / 50) << 10 | 300u;
        p[1].max_mw = ws[i] * 1000u;
        tags[i] = rc::make_list({p, 2}, 2, 0);
        rc::Card c = cardfx::fh22_full();
        c.id.fp = 0x3200 + i; c.id.sid = 0x79; c.id.list = &tags[i]; c.id.pdp_w = uint8_t(ws[i]);
        std::strcpy(c.name, "Desk brick");   // user-named: the three lists share it
        c.name_auto = false;
        CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
        nos[i] = c.card_no;
    }
    rc::Card other = cardfx::fh22_full();   // another charger, one list, an auto name
    other.id.fp = 0x3300; other.id.sid = 0x7A; other.id.pdp_w = 30;
    other.name[0] = 0;
    rc::set_auto_name(other, "Brick");
    CHECK_EQ(int(rc::hw::put(other)), int(rc::Err::Ok));
    nos[3] = other.card_no;
    for (unsigned i = 0; i < 3; ++i) {   // each list has its own PD SPEC section
        rc::Card seed;
        CHECK_EQ(int(rc::hw::get(nos[i], seed)), 1);
        seed.id.sid = 0x79; seed.id.list = &tags[i]; seed.id.own_list = true;
        CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(20 + i, i, 3))), int(rc::Err::Ok));
    }
    std::array<std::uint16_t, rc::kMaxCards> nn;
    std::uint64_t multi = 0;
    CHECK_EQ(rc::hw::numbers(nn), 2u);
    CHECK_EQ(rc::hw::numbers_with_lists(nn, multi), 4u);
    {
        rc::Card a, b;
        StrBuf<32> t;
        CHECK_EQ(int(rc::hw::get(nos[0], a)), 1);
        cards_list_title_text(a, true, t);
        CHECK_STR(std::string(t.view()).c_str(), (std::string("Desk brick N") + std::to_string(nos[0])).c_str());
        t.clear();
        cards_list_title_text(a, false, t);
        CHECK_STR(std::string(t.view()).c_str(), "Desk brick");
        CHECK_EQ(int(rc::hw::get(nos[3], b)), 1);
        t.clear();
        cards_list_title_text(b, true, t);   // an auto name carries its number already
        StrBuf<32> plain;
        cards_title_text(b, plain);
        CHECK_STR(std::string(t.view()).c_str(), std::string(plain.view()).c_str());
    }
    const char *dir = std::getenv("K2_DUMP");
    uint32_t t = 400000;
    for (unsigned land = 0; land < 4; ++land) {   // 0..2: PD Spec opens that list's card; 3: the plain Library
        Ui &ui = open_cards(t += 1000);
        if (land < 3) {
            ui.pop_menu(t += 50);
            ui.context().keep.pdspec.open_card = nos[land];
            CHECK_EQ(ui.push_menu(Menu::Cards, t += 50), true);
            ui.tick(t += 50);
        }
        CardsPage &p = *ui.cards_page();
        CHECK_EQ(p.count(), 4);
        if (land < 3) {
            CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Spec));
            CHECK_EQ(int(p.card_no()), int(nos[land]));   // each of the three lists, the lead or not
        } else {
            CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
            CHECK_EQ(int(p.card_no()), int(nn[0]));
        }
        if (!dir) { while (ui.menu_depth() > 0) ui.pop_menu(t += 50); continue; }
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            ui.set_rotation(rot, t += 50);
            ui.tick(t += 200); ui.tick(t += 200);
            for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20);
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_libl_%s%u_r%u.panel", dir, land < 3 ? "land" : "list", land, unsigned(rot));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
        ui.set_rotation(0, t += 50);
        while (ui.menu_depth() > 0) ui.pop_menu(t += 50);
    }
    stub_cards_reset();
}

// Scrolling the list touches no flash: a cursor move reads no card (22 cards, steps and spec sections, HW 2026-11-30).
static void test_scroll_reads() {
    g_stub = StubState();
    stub_cards_reset();
    const auto steps = stepsfx::example_100w();
    for (unsigned i = 0; i < 22; ++i) {
        rc::Card c = cardfx::fh22_full();
        c.id.fp = 0x5000 + i; c.id.pdp_w = uint8_t(30 + i);
        c.name[0] = 0;
        rc::set_auto_name(c, "Brick");
        rc::Card prev;
        bool had = false;
        CHECK_EQ(int(rc::hw::put(c, prev, had, {}, steps)), int(rc::Err::Ok));
        if (i % 2) {
            rc::Card seed = c;
            CHECK_EQ(int(rc::hw::put_spec(seed, spec_wire(30, i % 3, 2))), int(rc::Err::Ok));
        }
    }
    uint32_t t = 300000;
    const unsigned long long e0 = stub_card_read_bytes();
    Ui &ui = open_cards(t);
    CardsPage &p = *ui.cards_page();
    CHECK_EQ(p.count(), 22);
    const auto settle = [&] { ui.tick(t += 50); for (int more = 0; more < 40 && ui.painting(); ++more) ui.tick(t += 20); };
    settle();
    const unsigned long long enter = stub_card_read_bytes() - e0;
    unsigned long long worst = 0, total = 0;
    for (int i = 0; i < 25; ++i) {
        const unsigned long long r0 = stub_card_read_bytes();
        ui.on_button(i < 21 ? Button::Plus : Button::Minus, ButtonEvent::Short, t += 150);
        settle();
        const unsigned long long d = stub_card_read_bytes() - r0;
        worst = std::max(worst, d);
        total += d;
    }
    // The card-open path and its grid: what OK, a unit move and BACK to the list read (reported, not bounded: the open card is read once).
    unsigned long long r0 = stub_card_read_bytes();
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 150);
    settle();
    const unsigned long long open = stub_card_read_bytes() - r0;
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::Detail));
    unsigned long long unit_worst = 0;
    for (int i = 0; i < 6; ++i) {
        r0 = stub_card_read_bytes();
        ui.on_button(Button::Plus, ButtonEvent::Short, t += 150);
        settle();
        unit_worst = std::max(unit_worst, stub_card_read_bytes() - r0);
    }
    CHECK_EQ(unit_worst, 0ull);   // the open card's units move without a read
    r0 = stub_card_read_bytes();
    ui.on_button(Button::Back, ButtonEvent::Short, t += 150);
    settle();
    const unsigned long long back = stub_card_read_bytes() - r0;
    CHECK_EQ(int(p.mode()), int(CardsPage::Mode::List));
    r0 = stub_card_read_bytes();
    ui.on_button(Button::Minus, ButtonEvent::Short, t += 150);
    settle();
    CHECK_EQ(stub_card_read_bytes() - r0, 0ull);   // the list after BACK moves without a read again
    std::printf("cards scroll: enter %llu B, move worst %llu B (%llu B over 25), open %llu B, unit move worst %llu B, back %llu B\n", enter, worst,
                total, open, unit_worst, back);
    CHECK_EQ(worst, 0ull);
    stub_cards_reset();
}

// The VOOC family asks no voltage (detection only): a stored plain pass or a fail reads the unit word, never "5V" (user 2026-12-08).
static void test_card_vooc_cell_names_the_unit() {
    rc::Card c = make_card(0xBEEF0001u, "OPPO 65W");
    c.group[unsigned(ct::Group::Vooc)] = {rc::GV::Pass, 5000, 0, 0};
    CardNotes notes;
    CardGrid g;
    cards_grid(c, notes, {}, 208, g);
    int u = -1;
    for (int i = 0; i < g.units; ++i) if (cards_unit_label(c, notes, i) == "VOOC") u = i;
    CHECK_EQ(u >= 0, true);
    if (u < 0) return;
    CHECK_STR(grid_unit(c, g, u, notes).c_str(), "VOOC/P");
    c.group[unsigned(ct::Group::Vooc)] = {rc::GV::Fail, 5000, 0, uint8_t(ct::Reason::Request)};
    c.group[unsigned(ct::Group::Vooc)].fail_mv = 5000;
    cards_grid(c, notes, {}, 208, g);
    CHECK_STR(grid_unit(c, g, u, notes).c_str(), "VOOC/F");
}

// Long OK on a Deep card with steps: the Deep block (read into the scratch arena at kExtOff) and the steps blob (the arena start) go
// into the v2 record under one lease, byte for byte as packed straight from the store; a Deep block read needs that lease.
static void test_share_deep_card_with_steps() {
    stub_cards_reset();
    auto steps = stepsfx::example_100w();   // plus a Xiaomi unlock (its Deep section, as the 20K bank's card)
    ct::Step m0{}, m1{};
    m0.group = ct::Group::Pd; m0.hunt = true; m0.verdict = ct::Verdict::Pass; m0.detail = mi_unlock::kCodeVerified;
    m1.group = ct::Group::Pd; m1.algorithm = ct::Algorithm::Pps; m1.hunt = true; m1.pos = 6;
    m1.pdo = 0xC0DC3264u; m1.mv = 11000; m1.ma = 5000; m1.verdict = ct::Verdict::Pass;
    steps.push_back(m0);
    steps.push_back(m1);
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer; ev.cable_mv = 50000; ev.cable_ma = 5000;
    ev.mi_n = 1; ev.mi[0] = {0xC0DC323Cu, 0xC0DC3264u, 6};
    rc::Card c = rc::build(steps, ev, {}, {.fp = 0x6B8A1F3C, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                           {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Deep");
    std::array<uint8_t, rc::deep::kMaxBlob> blk{};
    const std::size_t bn = rc::deep::build(c, steps, ev, {}, blk);
    CHECK_EQ(bn > 2, true);
    rc::Card prev;
    bool had = false;
    CHECK_EQ(int(rc::hw::put(c, prev, had, std::span<const uint8_t>(blk.data(), bn), steps)), int(rc::Err::Ok));

    CHECK_EQ(rc::hw::ext(c.card_no).empty(), true);   // no lease: refused
    rc::Card got;
    CHECK_EQ(rc::hw::get(c.card_no, got), true);
    std::array<uint8_t, ShareRecord::kBuffer> v1{};
    const std::size_t n1 = qrshare::records::card(got, v1);
    std::array<ct::Step, ct::kMaxSteps> st{};
    const std::size_t sn = rc::hw::steps(c.card_no, st);
    std::array<uint8_t, rc::steps::kMaxBlob> sb{};
    const std::size_t sbn = rc::steps::encode(std::span<const ct::Step>(st.data(), sn), sb);
    std::array<uint8_t, ShareRecord::kBuffer> want{}, bare{};
    const std::size_t wn = qrshare::records::pack_v2(qrshare::Type::Card, {v1.data(), n1}, want, {blk.data(), bn}, {sb.data(), sbn});
    const std::size_t bare_n = qrshare::records::pack_v2(qrshare::Type::Card, {v1.data(), n1}, bare, {}, {sb.data(), sbn});
    CHECK_EQ(wn > 0 && bare_n > 0, true);

    Ui &ui = open_cards(200000);
    ui.on_button(Button::Ok, ButtonEvent::Short, 200200); ui.tick(200250);   // Mode::Detail
    ui.on_button(Button::Ok, ButtonEvent::Long, 200400);                     // Share
    CHECK_EQ(ui.menu() == Menu::Share, true);
    CHECK_EQ(ui.share_rec().v2(), true);
    CHECK_EQ(scratch::held(), false);
    const auto rec = ui.share_rec().record();
    CHECK_EQ(rec.size(), wn);
    CHECK_EQ(rec.size() == wn && std::memcmp(rec.data(), want.data(), wn) == 0, true);
    CHECK_EQ(rec.size() == bare_n && std::memcmp(rec.data(), bare.data(), bare_n) == 0, false);   // the block rode along
    for (uint32_t t = 200500; t < 203000; t += 100) ui.tick(t);   // the share view paints (its own lease)
    ui.on_button(Button::Back, ButtonEvent::Short, 203100);
    for (uint32_t t = 203200; t < 204000; t += 100) ui.tick(t);

    // The arena held (a stream between two loop passes): the plain card is shared, and a line says what was left out and why.
    g_stub.log_text.clear();
    {
        const scratch::Lease held("test.hold");
        ui.on_button(Button::Ok, ButtonEvent::Long, 204100);
    }
    CHECK_EQ(ui.menu() == Menu::Share, true);
    CHECK_EQ(g_stub.log_text.find("[SHARE] card without its Deep block and steps: scratch held by test.hold") != std::string::npos, true);
    stub_cards_reset();
}

// An open card is a results grid: the "K2 is hot" line stays on the list and off the card.
static void test_heat_line_off_a_card() {
    g_stub = StubState();
    stub_cards_reset();
    rc::Card a = make_card(0x11111111, "First");
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    mcuheat::monitor = {};
    Ui &ui = open_cards(900000);
    mcuheat::monitor.inject(800);
    uint32_t t = 900200;
    auto run = [&](int ticks, uint32_t step) {
        for (int i = 0; i < ticks; i++) { g_stub.ms = t += step; ui.tick(t); }
    };
    run(100, 100);   // the page paints in slices, then 5 readings 1 s apart
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning), true);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    run(40, 100);
    CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning), false);
    ui.on_button(Button::Back, ButtonEvent::Short, t += 100);
    run(40, 100);
    CHECK_EQ(lcd::pill_hold.held(false, lcd::Pill::Warning), true);
    mcuheat::monitor = {};
}

int main() {
    test_share_deep_card_with_steps();
    test_card_vooc_cell_names_the_unit();
    test_delete_one_list();
    test_library_row_per_list();
    test_grid_cells();
    test_notes_rows();
    test_provenance_rows();
    test_order_row();
    test_text();
    test_seen_text();
    test_spec_text();
    test_page();
    test_spec_true_count();
    test_spec_v7_section();
    test_spec_section_page();
    test_no_compat_stop_at_full_depth();
    test_spec_with_steps();
    test_qc3b_class_a_card();
    test_qc3_max_cards();
    test_full_deep_card_reads_pd_first();
    test_card_head_warns_of_a_bad_handover();
    test_scp_sweep_card();
    test_light_run_card();
    test_spec_header_first_paint();
    test_tools_hub_lists_cards();
    test_toasts_never_overflow();
    test_toast_words();
    test_cards_source_draws_firmware_text_through_checked_helpers();
    test_dump_renders();
    test_dump_delete();
    test_dump_tails("k2_tails");
    test_dump_lists("k2_lists");
    test_storage_off();
    test_spec_seen_line();
    test_card_from_a_list_mid_paint();
    test_card_toasts_page();
    test_provenance_page();
    test_scroll_reads();
    test_heat_line_off_a_card();
    return test_report("test_ui_cards");
}
