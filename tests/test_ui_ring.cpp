// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The page ring (include/k2/ui/ui_ring.hpp): seven stops in a loop (Numbers and Graph carry two views each), view-only keys in the ring, one total owner function.
#include "k2/ui/ui_ring.hpp"
#include <cstdio>
#include <cstring>
#include <string_view>
#include "k2/ui/ui_labels.hpp"
using namespace k2;
using namespace k2::ring;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static Event ev(Button b, Press p) { return Event{b, p}; }

int main() {
    // The loop: next / prev wrap over all seven, in the user's order.
    static_assert(kCount == 7);
    CHECK(next(Pos::Home) == Pos::Link && next(Pos::Link) == Pos::Numbers);
    CHECK(next(Pos::Numbers) == Pos::Graph && next(Pos::Graph) == Pos::K2);
    CHECK(next(Pos::K2) == Pos::Log && next(Pos::Log) == Pos::Tools && next(Pos::Tools) == Pos::Home);
    CHECK(prev(Pos::Home) == Pos::Tools);
    // The numbers are stored and on the wire: the order table never changes them.
    static_assert(int(Pos::Home) == 0 && int(Pos::Numbers) == 1 && int(Pos::Graph) == 2 && int(Pos::Link) == 3 && int(Pos::Tools) == 4 && int(Pos::Log) == 5 && int(Pos::K2) == 6);
    for (int i = 0; i < kCount; ++i) CHECK(place_of(kOrder[i]) == i);
    {
        Pos p = Pos::Home;
        for (int i = 0; i < kCount; ++i) { CHECK(prev(next(p)) == p); p = next(p); }
        CHECK(p == Pos::Home);
    }

    // Ring view keys: + and - aim at the next and the previous page, OK enters, Back short = Home, Back long = the target.
    {
        const auto key = [](Pos cur, Event e, Pos lb = Pos::Home) { return view_key(cur, false, cur, e, lb); };
        Step s = key(Pos::Numbers, ev(Button::Plus, Press::Short));
        CHECK(s.what == Do::Aim && s.to == Pos::Graph);
        s = key(Pos::Home, ev(Button::Minus, Press::Short));
        CHECK(s.what == Do::Aim && s.to == Pos::Tools);
        s = key(Pos::Graph, ev(Button::Ok, Press::Short));
        CHECK(s.what == Do::Enter);
        s = key(Pos::Tools, ev(Button::Back, Press::Short));
        CHECK(s.what == Do::Show && s.to == Pos::Home);
        s = key(Pos::Home, ev(Button::Back, Press::Short));
        CHECK(s.what == Do::None);
        s = key(Pos::Tools, ev(Button::Back, Press::Long), Pos::Link);
        CHECK(s.what == Do::Show && s.to == Pos::Link);
        s = key(Pos::Link, ev(Button::Back, Press::Long), Pos::Link);   // already there
        CHECK(s.what == Do::None);
    }
    // The overlay up over Numbers: + and - move the aim, not the page; OK opens the aimed page entered, or enters the page that is
    // open when the aim came back to it; Back drops the aim; long Back still jumps.
    {
        const auto key = [](Pos aim, Event e, Pos lb = Pos::Home) { return view_key(Pos::Numbers, true, aim, e, lb); };
        Step s = key(Pos::Graph, ev(Button::Plus, Press::Short));
        CHECK(s.what == Do::Aim && s.to == Pos::K2);
        s = key(Pos::Graph, ev(Button::Minus, Press::Short));
        CHECK(s.what == Do::Aim && s.to == Pos::Numbers);
        s = key(Pos::Tools, ev(Button::Ok, Press::Short));
        CHECK(s.what == Do::Open && s.to == Pos::Tools);
        s = key(Pos::Numbers, ev(Button::Ok, Press::Short));
        CHECK(s.what == Do::Enter);
        for (const Pos aim : {Pos::Graph, Pos::Numbers}) CHECK(key(aim, ev(Button::Back, Press::Short)).what == Do::Drop);
        s = key(Pos::Graph, ev(Button::Back, Press::Long), Pos::Tools);
        CHECK(s.what == Do::Show && s.to == Pos::Tools);
        CHECK(key(Pos::Graph, ev(Button::Back, Press::Long), Pos::Numbers).what == Do::Drop);   // the jump lands where we are
    }
    // Long OK / long +/- / holds are consumed: no long Plus in the ring, no page action leaks out of the view.
    for (const bool up : {false, true}) {
        const auto key = [up](Event e) { return view_key(Pos::Graph, up, up ? Pos::Log : Pos::Graph, e, Pos::Home); };
        for (Button b : {Button::Minus, Button::Ok, Button::Plus}) {
            CHECK(key(ev(b, Press::Long)).what == Do::None);
            CHECK(key(ev(b, Press::Hold)).what == Do::None);
        }
        CHECK(key(ev(Button::Back, Press::Hold)).what == Do::None);
    }
    // Every page can be entered, Lines and Numbers too.
    for (int i = 0; i < kCount; ++i) {
        const Pos p = static_cast<Pos>(i);
        CHECK(can_enter(p));
    }

    // Entered: a Back the page does not take leaves to the ring; a pop above the top level is an ordinary pop.
    CHECK(entered_back(Press::Short, true) == Do::Leave);
    CHECK(entered_back(Press::Long, true) == Do::Leave);
    CHECK(entered_back(Press::Long, false) == Do::Leave);
    CHECK(entered_back(Press::Short, false) == Do::None);

    // The owner is total: every base page, first menu and tab maps into the ring.
    for (int pg = 0; pg < static_cast<int>(Page::Count); ++pg)
        for (int m = 0; m <= static_cast<int>(Menu::Count); ++m)
            for (int t = 0; t < 3; ++t) {
                const Pos o = owner(static_cast<Page>(pg), static_cast<Menu>(m), static_cast<uint8_t>(t));
                CHECK(static_cast<int>(o) < kCount);
            }
    CHECK(owner(Page::Home, Menu::Count, 0) == Pos::Home);
    CHECK(owner(Page::Detail, Menu::Count, 0) == Pos::Numbers);
    CHECK(owner(Page::Lines, Menu::Count, 0) == Pos::Numbers);    // the Lines view of Numbers
    CHECK(owner(Page::Graphs, Menu::Count, 0) == Pos::Graph);
    CHECK(owner(Page::Ripple, Menu::Count, 0) == Pos::Graph);     // the Ripple view of Graphs
    CHECK(owner(Page::Settings, Menu::Count, 0) == Pos::K2);
    CHECK(owner(Page::ChargerTest, Menu::Count, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Connection, 0) == Pos::Link);
    CHECK(owner(Page::Lines, Menu::Connection, 1) == Pos::Link);
    CHECK(owner(Page::Lines, Menu::Connection, 2) == Pos::Link);
    // Tool pages belong to the place that opens them; Share and the QR test follow the page they sit on.
    CHECK(owner(Page::Lines, Menu::Trigger, 0) == Pos::Tools && owner(Page::Lines, Menu::PdTrigger, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Tools, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Cards, 0) == Pos::Tools && owner(Page::Lines, Menu::PdStress, 0) == Pos::Tools && owner(Page::Lines, Menu::PdSpec, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Emarker, 0) == Pos::Tools && owner(Page::Lines, Menu::CableR, 0) == Pos::Numbers);   // retired: no owner of its own
    CHECK(owner(Page::Lines, Menu::Spoof, 0) == Pos::Tools && owner(Page::Lines, Menu::LoopProbe, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Twin, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::Battery, 0) == Pos::Tools);
    CHECK(owner(Page::Lines, Menu::BlackBox, 0) == Pos::Log && owner(Page::Lines, Menu::Diagnosis, 0) == Pos::Log);
    for (Menu m : {Menu::Diag, Menu::UsbLink, Menu::Autorotate, Menu::Memory, Menu::Display}) CHECK(owner(Page::Home, m, 0) == Pos::K2);
    CHECK(owner(Page::Graphs, Menu::Share, 0) == Pos::Graph && owner(Page::Home, Menu::QrTest, 0) == Pos::Home);

    // Every ring position has a target in either kept view, and showing it lands on that position (owner round trip).
    for (uint8_t v = 0; v < 4; ++v)
        for (int i = 0; i < kCount; ++i) {
            const Pos p = static_cast<Pos>(i);
            const Target t = target(p, v);
            const Page base = t.menu == Menu::Count ? t.page : Page::Lines;   // a menu target sits over any host page
            CHECK(owner(base, t.menu, t.tab) == p);
        }
    // The two-view stops show the view last used; the other stops ignore the bits.
    CHECK(target(Pos::Numbers, 0).page == Page::Detail && target(Pos::Numbers, kViewLines).page == Page::Lines);
    CHECK(target(Pos::Graph, 0).page == Page::Graphs && target(Pos::Graph, kViewRipple).page == Page::Ripple);
    CHECK(target(Pos::Numbers, kViewRipple).page == Page::Detail && target(Pos::Graph, kViewLines).page == Page::Graphs);
    CHECK(target(Pos::K2, 3).page == Page::Settings);
    // A shown view is remembered; any other page leaves the bits alone.
    CHECK(note_view(0, Page::Lines) == kViewLines && note_view(kViewLines, Page::Detail) == 0);
    CHECK(note_view(kViewLines, Page::Ripple) == (kViewLines | kViewRipple) && note_view(3, Page::Graphs) == kViewLines);
    CHECK(note_view(3, Page::Home) == 3 && note_view(1, Page::Settings) == 1);

    // Entered, a declined short + / - flips the view: + to the second view, - back to the first; nothing else flips.
    CHECK(view_flip(Page::Detail, ev(Button::Plus, Press::Short)) == Page::Lines);
    CHECK(view_flip(Page::Lines, ev(Button::Minus, Press::Short)) == Page::Detail);
    CHECK(view_flip(Page::Graphs, ev(Button::Plus, Press::Short)) == Page::Ripple);
    CHECK(view_flip(Page::Ripple, ev(Button::Minus, Press::Short)) == Page::Graphs);
    CHECK(view_flip(Page::Detail, ev(Button::Minus, Press::Short)) == Page::Count);
    CHECK(view_flip(Page::Lines, ev(Button::Plus, Press::Short)) == Page::Count);
    CHECK(view_flip(Page::Graphs, ev(Button::Minus, Press::Short)) == Page::Count);
    CHECK(view_flip(Page::Ripple, ev(Button::Plus, Press::Short)) == Page::Count);
    CHECK(view_flip(Page::Detail, ev(Button::Plus, Press::Long)) == Page::Count);
    CHECK(view_flip(Page::Graphs, ev(Button::Ok, Press::Short)) == Page::Count);
    CHECK(view_flip(Page::Home, ev(Button::Plus, Press::Short)) == Page::Count);
    CHECK(target(Pos::Link).menu == Menu::Connection && target(Pos::Link).tab == 0);
    CHECK(target(Pos::Tools).menu == Menu::Tools && target(Pos::Tools).tab == 0);
    CHECK(target(Pos::Log).menu == Menu::Diagnosis);
    CHECK(target(Pos::K2).menu == Menu::Count && target(Pos::K2).page == Page::Settings);

    // The masthead is the page's own rail name: non-empty, at most 8 characters, one per position.
    for (int i = 0; i < kCount; ++i) {
        const std::string_view m = mast_name(static_cast<Pos>(i), Page::Home);
        CHECK(!m.empty() && m.size() <= 8);
        for (int j = i + 1; j < kCount; ++j) CHECK(m != std::string_view(mast_name(static_cast<Pos>(j), Page::Home)));
    }
    CHECK(std::string_view(mast_name(Pos::Graph, Page::Graphs)) == "TRENDS");
    // A two-view stop names the view in it.
    CHECK(std::string_view(mast_name(Pos::Graph, Page::Ripple)) == "RIPPLE");
    CHECK(std::string_view(mast_name(Pos::Numbers, Page::Detail)) == "NUMBERS");
    CHECK(std::string_view(mast_name(Pos::Numbers, Page::Lines)) == "LINES");
    CHECK(std::string_view(mast_name(Pos::Link, Page::Lines)) == "LINK");
    CHECK(std::string_view(mast_name(Pos::Tools, Page::Lines)) == "TOOLS");

    // The persisted long-back target: out of range falls back to Home.
    CHECK(sanitize_target(0) == Pos::Home && sanitize_target(6) == Pos::K2);
    CHECK(sanitize_target(7) == Pos::Home && sanitize_target(255) == Pos::Home);

    // The ring strip: Prev / Next move, Enter dims where there is nothing to enter, Back goes Home (Jump names the long press).
    {
        const Strip s = view_strip(Pos::Graph, Pos::Home);
        CHECK(s[Button::Back] == sl::Home && s[Button::Minus] == sl::Prev && s[Button::Ok] == sl::Enter && s[Button::Plus] == sl::Next);
        CHECK(view_strip(Pos::Graph, Pos::Link)[Button::Back] == sl::HomeJump);
        CHECK(view_strip(Pos::Link, Pos::Link)[Button::Back] == sl::Home);   // already the jump target: nothing to name
        CHECK(view_strip(Pos::Home, Pos::Home)[Button::Back] == sl::None);          // nowhere to go
        CHECK(view_strip(Pos::Home, Pos::Link)[Button::Back] == sl::Jump);
        CHECK(view_strip(Pos::Numbers, Pos::Home)[Button::Ok] == sl::Enter);
        CHECK(view_strip(Pos::Home, Pos::Home, true)[Button::Back] == sl::Cancel && view_strip(Pos::Graph, Pos::Link, true)[Button::Back] == sl::Cancel);
        for (int i = 0; i < kCount; ++i)
            for (int j = 0; j < kCount; ++j) {
                const PanelLabels pl = resolve(view_strip(static_cast<Pos>(i), static_cast<Pos>(j)));
                CHECK(label_violation(pl) == nullptr);
            }
    }

    // The view words: + names the second view, - the first; each stands alone and passes the strip rules.
    {
        const Strip a{{sl::Back, sl::None, sl::Zoom, sl::ViewRipple}}, b{{sl::Back, sl::ViewTrends, sl::SetHold, sl::None}};
        const Strip c{{sl::Back, sl::None, sl::None, sl::ViewLines}}, d{{sl::Back, sl::ViewNumbers, sl::None, sl::None}};
        for (const Strip &s : {a, b, c, d}) CHECK(label_violation(resolve(s)) == nullptr);
        CHECK(std::string_view(slot_label(sl::ViewRipple).shrt) == "Ripple" && std::string_view(slot_label(sl::ViewTrends).shrt) == "Trends");
        CHECK(std::string_view(slot_label(sl::ViewLines).shrt) == "Lines" && std::string_view(slot_label(sl::ViewNumbers).shrt) == "Numbers");
        for (sl::Id w : {sl::ViewRipple, sl::ViewLines})   // a second-view word on - is wrong, and so is a pair of view words
            CHECK(label_violation(resolve(Strip{{sl::Back, w, sl::None, sl::None}})) != nullptr);
        for (sl::Id w : {sl::ViewTrends, sl::ViewNumbers})
            CHECK(label_violation(resolve(Strip{{sl::Back, sl::None, sl::None, w}})) != nullptr);
        CHECK(label_violation(resolve(Strip{{sl::Back, sl::ViewTrends, sl::None, sl::ViewRipple}})) != nullptr);
        CHECK(label_violation(resolve(Strip{{sl::Back, sl::Up, sl::None, sl::ViewLines}})) != nullptr);
        // Rotate buttons can paint a - word in the + slot and back: each word fits the narrowest of the two (a label never goes blank).
        const unsigned narrow = label_max_chars(Button::Minus) < label_max_chars(Button::Plus) ? label_max_chars(Button::Minus) : label_max_chars(Button::Plus);
        for (sl::Id w : {sl::ViewRipple, sl::ViewTrends, sl::ViewLines, sl::ViewNumbers}) CHECK(std::string_view(slot_label(w).shrt).size() <= narrow);
    }

    std::printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad != 0;
}
