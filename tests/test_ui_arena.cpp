// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The page arena in the real Ui (ui.hpp): only the pages on screen exist, a page is built when it is entered and gone when it
// is left, and what must outlive a page (the remembered cursors, the trigger draft, the share record, the charger test) lives
// outside it. The arena class itself is tested in test_page_arena.cpp; the charger test's own cases are in
// test_ui_charger_test.cpp.
#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>

#include "fake_lcd.h"
#include "k2/ui/ui.hpp"
#include "test_util.h"
#include "ui_nav.h"
#include "ui_stubs.h"

using namespace k2;
namespace qs = k2::qrshare;

#define CHECK(c) CHECK_EQ(int(!!(c)), 1)

// A new Ui every time, parked on Home.
static Ui &fresh() {
    static std::unique_ptr<Ui> ui;
    ui = std::make_unique<Ui>();
    g_stub = StubState();
    ui->init(1000);
    ui->set_rotation(0, 1000);
    ui->tick(1100);
    return *ui;
}

static void press(Ui &ui, Button b, uint32_t now, ButtonEvent ev = ButtonEvent::Short) { ui.on_button(b, ev, now); }

static void test_only_the_visible_pages_exist() {
    Ui &ui = fresh();
    CHECK_EQ(int(ui.live_pages()), 1);                 // Home, nothing else
    CHECK_EQ(int(ui.page_bytes()), int(sizeof(HomePage)));
    ui.goto_page(static_cast<uint8_t>(Page::Detail), 1200);
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK_EQ(int(ui.page_bytes()), int(sizeof(DetailPage)));   // Home is gone, Detail took its place
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1300);
    CHECK_EQ(int(ui.page_bytes()), int(sizeof(LinesPage)));
    CHECK(!ui.push_menu(Menu::BlackBox, 1400));            // the Black Box page is gone (2026-12-12): its id refuses
    CHECK(ui.push_menu(Menu::Cards, 1400));
    CHECK_EQ(int(ui.live_pages()), 2);                 // the base stays under its menu
    const std::size_t two = ui.page_bytes();
    CHECK(two > sizeof(LinesPage) + sizeof(CardsPage) - 1);
    CHECK(ui.pop_menu(1500));
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK_EQ(int(ui.page_bytes()), int(sizeof(LinesPage)));   // the menu is destroyed, the arena is given back
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1600);
    CHECK_EQ(int(ui.page_bytes()), int(sizeof(HomePage)));
}

// The deepest chain of the UI fits: Tools > Connection > Saved cables > Share.
static void test_the_deepest_chain_fits() {
    Ui &ui = fresh();
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1200);
    CHECK(ui.push_menu(Menu::Connection, 1300));
    CHECK(ui.push_menu(Menu::Emarker, 1400));
    CHECK(ui.push_menu(Menu::Share, 1500));
    CHECK_EQ(int(ui.live_pages()), 4);
    CHECK(!ui.push_menu(Menu::Cards, 1600));           // the stack is full
    CHECK_EQ(int(ui.live_pages()), 4);
    // A page change drops the whole chain.
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1700);
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK_EQ(int(ui.menu_depth()), 0);
    // The deepest base with the largest menu on it.
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1800);
    CHECK(ui.push_menu(Menu::Cards, 1900));
    CHECK_EQ(int(ui.live_pages()), 2);
}

static void fill_record(Ui &ui, std::size_t n) {
    for (std::size_t i = 0; i < n; i++) ui.share_buffer()[i] = static_cast<std::uint8_t>(i * 7 + 3);
}

// Every rotation page under every menu chain the UI can open (goto_page / open_connection / the Connection place tools push
// them over whatever page is current). A refused push is never silent, so each step must succeed here.
static void test_every_base_fits_every_reachable_chain() {
    const Page bases[] = {Page::Home, Page::Detail, Page::ChargerTest, Page::Lines, Page::Settings};
    std::uint32_t t = 2000;
    for (const Page base : bases) {
        const Menu tools[] = {Menu::Twin, Menu::LoopProbe, Menu::Emarker, Menu::Cards, Menu::PdStress, Menu::PdSpec, Menu::Spoof};
        for (const Menu tool : tools) {
            for (const bool share : {false, true}) {
                if (share && tool != Menu::LoopProbe && tool != Menu::Emarker && tool != Menu::Cards) continue;
                Ui &ui = fresh();
                ui.goto_page(static_cast<uint8_t>(base), t += 100);
                CHECK(ui.push_menu(Menu::Connection, t += 100));
                CHECK(ui.push_menu(tool, t += 100));
                if (share) {
                    fill_record(ui, 120);
                    CHECK(ui.open_share(qs::Type::Card, 1, "Deep", 120, t += 100));
                    CHECK(ui.menu() == Menu::Share);
                    CHECK_EQ(int(ui.menu_depth()), 3);
                }
                CHECK(ui.notice() == nullptr);   // nothing was refused
            }
        }
        Ui &ui = fresh();   // Trigger > Emarker > Connection
        ui.goto_page(static_cast<uint8_t>(base), t += 100);
        CHECK(ui.push_menu(Menu::Trigger, t += 100));
        CHECK(ui.push_menu(Menu::Emarker, t += 100));
        CHECK(ui.push_menu(Menu::Connection, t += 100));
        CHECK(ui.notice() == nullptr);
    }
}

// A menu that cannot open says so: the log line is in the stub log, the page that stays shows a notice, and the notice ends.
static void test_a_refused_menu_is_not_silent() {
    Ui &ui = fresh();
    std::uint32_t t = 3000;
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
    CHECK(ui.push_menu(Menu::Connection, t += 100));
    CHECK(ui.push_menu(Menu::Emarker, t += 100));
    fill_record(ui, 64);
    CHECK(ui.open_share(qs::Type::Card, 1, "Full", 64, t += 100));
    CHECK(ui.notice() == nullptr);
    CHECK(!ui.push_menu(Menu::Cards, t += 100));   // the stack is full: depth
    CHECK(ui.notice() != nullptr);
    CHECK(ui.menu() == Menu::Share);               // nothing moved
    for (int i = 0; i < 200 && ui.notice(); i++) ui.tick(t += 20);
    CHECK(ui.notice() == nullptr);                 // the notice timed out
}

static void settle(Ui &ui, std::uint32_t &t) {
    while (ui.painting()) ui.tick(t += 20);
}

// The arena lends its last bytes (the Share view's two-part record): a push that would reach into them is refused until they
// come back; a lend the pages already reach into is refused.
static void test_the_arena_lends_its_tail() {
    struct B { int x; };
    struct Big : B { std::uint8_t pad[200]; };
    StackArena<B, 512, 4> a;
    CHECK(a.push<Big>() != nullptr);
    const auto lent = a.lend(256);
    CHECK_EQ(lent.size(), 256u);
    CHECK(a.lend(8).empty());                 // one borrower at a time
    CHECK(a.push<Big>() == nullptr);          // 208 + 208 > 512 - 256
    CHECK_EQ(a.depth(), 1u);
    a.unlend();
    CHECK(a.push<Big>() != nullptr);
    CHECK(a.lend(256).empty());               // the pages reach into the tail now
    CHECK(a.lend(96).size() == 96u);
    a.unlend();
}

// While the PD Spec share record is lent, the deepest chain under it opens its Share view, and a page over the Share view that
// would reach into the record is refused (Cards over charger test + PD Spec + Share) instead of overwriting it. Back gives the
// bytes back.
static void test_a_page_over_a_lent_share_is_refused() {
    std::uint32_t t = 5000;
    for (const Page base : {Page::Home, Page::ChargerTest, Page::Lines}) {
        Ui &ui = fresh();
        ui.goto_page(static_cast<uint8_t>(base), t += 100);
        if (base != Page::ChargerTest) CHECK(ui.push_menu(Menu::Connection, t += 100));
        CHECK(ui.push_menu(Menu::PdSpec, t += 100));
        const auto lent = ui.share_lend();
        CHECK_EQ(lent.size(), ShareRecord::kLend);
        for (std::size_t i = 0; i < lent.size(); i++) lent[i] = static_cast<std::uint8_t>(i * 13 + 5);
        CHECK(ui.open_share(qs::Type::PdSpec, qs::kSchemaPdSpec, "PD Spec", 900, t += 100));
        CHECK(ui.menu() == Menu::Share);
        if (base == Page::ChargerTest) {
            CHECK(ui.menu_room());
            CHECK(!ui.push_menu(Menu::Cards, t += 100));   // it would reach into the lent bytes: refused, said on the notice strip
            CHECK(ui.menu() == Menu::Share);
        }
        CHECK(ui.share_rec().lent());
        ui.on_button(Button::Back, ButtonEvent::Short, t += 100);
        CHECK(ui.menu() == Menu::PdSpec);
        CHECK(!ui.share_rec().lent());
        if (base == Page::ChargerTest) CHECK(ui.push_menu(Menu::Cards, t += 100));   // the bytes are back
    }
}

// Leave and enter again builds the page afresh (its counters restart), and the record it shows is not in the page.
static void test_a_page_is_built_fresh_and_the_share_record_survives() {
    Ui &ui = fresh();
    fill_record(ui, 184);
    std::uint32_t t = 2000;
    CHECK(ui.open_share(qs::Type::Card, 1, "Kept", 184, t));
    CHECK(ui.menu() == Menu::Share);
    ui.tick(t += 100);
    settle(ui, t);
    const unsigned first_paints = ui.share().paints();
    CHECK(first_paints > 0);
    press(ui, Button::Back, t += 100);
    CHECK(ui.menu() == Menu::Count);
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK(ui.push_menu(Menu::Share, t += 100));            // no opener, no new record: the page shows the one kept
    CHECK(ui.share().title() == "Kept");
    CHECK_EQ(int(ui.share().parts()), 1);
    ui.tick(t += 100);
    settle(ui, t);
    CHECK_EQ(int(ui.share().paints()), int(first_paints));   // a new page: counted from zero, not on top of the old
    CHECK_EQ(int(ui.share().index()), 0);
}

// Home's trend window, the Bench and Settings cursors and the FC trigger draft are not in the pages.
static void test_remembered_state_survives_leaving_the_page() {
    Ui &ui = fresh();
    CHECK(ui.context().keep.home_window == trend::Window::S10);
    press(ui, Button::Ok, 1190);                       // the ring: OK enters Home
    press(ui, Button::Ok, 1200);                       // entered Home: OK steps the trend span
    const trend::Window w = ui.context().keep.home_window;
    CHECK(w != trend::Window::S10);
    ui.goto_page(static_cast<uint8_t>(Page::Detail), 1300);
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1400);
    CHECK(ui.context().keep.home_window == w);

    ui.open_place(bench::Place::Cable, 1500);          // the Cable ring page, entered
    { std::uint32_t tt = 1500; settle(ui, tt); }
    press(ui, Button::Ok, 1825);                       // Info -> Actions (linear OK -> Actions)
    press(ui, Button::Plus, 1830);
    CHECK_EQ(int(ui.context().keep.place_sel[static_cast<int>(bench::Place::Cable)]), 1);   // a place remembers its own action
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1840);
    ui.open_place(bench::Place::Cable, 1850);
    { std::uint32_t tt = 1850; settle(ui, tt); }
    CHECK_EQ(int(ui.context().keep.place_sel[static_cast<int>(bench::Place::Cable)]), 1);

    ui.goto_page(static_cast<uint8_t>(Page::Settings), 1900);
    press(ui, Button::Plus, 2000);
    CHECK_EQ(ui.context().keep.settings_sel, 1);
    ui.goto_page(static_cast<uint8_t>(Page::Home), 2100);
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 2200);
    CHECK_EQ(ui.context().keep.settings_sel, 1);

    CHECK(ui.push_menu(Menu::Trigger, 2300));
    const int sel = ui.context().keep.trigger.sel();
    press(ui, Button::Plus, 2400);                     // Pick: the protocol cursor moves
    CHECK(ui.context().keep.trigger.sel() != sel);
    const int moved = ui.context().keep.trigger.sel();
    CHECK(ui.pop_menu(2500));
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK(ui.push_menu(Menu::Trigger, 2600));
    CHECK_EQ(ui.context().keep.trigger.sel(), moved);
}

// Connection is built on its default tab each time, whatever tab the last visit left.
static void test_a_menu_reenters_on_its_default() {
    Ui &ui = fresh();
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1200);
    CHECK(ui.push_menu(Menu::Connection, 1300));
    const conn::Tab dflt = ui.connection_page().tab();
    CHECK(ui.pop_menu(1350));
    const conn::Tab other = dflt == conn::Tab::Cable ? conn::Tab::Source : conn::Tab::Cable;
    CHECK(ui.open_connection(other, false, 1400));
    CHECK(ui.connection_page().tab() == other);
    CHECK(ui.pop_menu(1500));
    CHECK(ui.push_menu(Menu::Connection, 1600));
    CHECK(ui.connection_page().tab() == dflt);
}

// Members a page declares with K2_BSS_OBJ get no constructor on the K2: the arena's zeroing is their initial value, so each
// type's default has to be all zero bytes.
template <class T>
static bool default_is_zero() {
    static_assert(std::is_trivially_destructible_v<T>);
    alignas(T) static unsigned char mem[sizeof(T)];
    std::memset(mem, 0, sizeof mem);
    const T *const t = new (mem) T;
    const unsigned char *const b = reinterpret_cast<const unsigned char *>(t);
    return std::all_of(b, b + sizeof(T), [](unsigned char c) { return c == 0; });
}

static void test_members_without_a_constructor_default_to_zero() {
    CHECK(default_is_zero<twin::Twin>());
    CHECK(default_is_zero<CardGrid>());
    CHECK(default_is_zero<CardNotes>());
    CHECK(default_is_zero<GridRowBuf>());
    CHECK(default_is_zero<report_card::Context>());
    CHECK(default_is_zero<report_card::deep::MiSection>());
    CHECK(default_is_zero<charger_test::DeepChecks>());
    CHECK(default_is_zero<result_layout::CompactGrid>());
    CHECK(default_is_zero<result_layout::CompactLine>());
    CHECK(default_is_zero<battery::view::Rows>());
    CHECK(default_is_zero<ripple::ColSpan>());
    CHECK(default_is_zero<qrview::Plan>());
    CHECK(default_is_zero<qrview::Look>());
}

int main() {
    test_members_without_a_constructor_default_to_zero();
    test_only_the_visible_pages_exist();
    test_the_deepest_chain_fits();
    test_every_base_fits_every_reachable_chain();
    test_a_refused_menu_is_not_silent();
    test_the_arena_lends_its_tail();
    test_a_page_over_a_lent_share_is_refused();
    test_a_page_is_built_fresh_and_the_share_record_survives();
    test_remembered_state_survives_leaving_the_page();
    test_a_menu_reenters_on_its_default();
    return test_report("test_ui_arena");
}
