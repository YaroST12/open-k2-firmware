// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The page ring: seven stops in one loop (Home, Link, Numbers, Graph, K2, Log, Tools). Numbers and Graph each carry two views
// (Readings / Lines, Trends / Ripple), each its own page; entered, a short + shows the second view and - the first.
// Pure (host-tested in tests/test_ui_ring.cpp); the Ui owns the one flag "ring view" and acts on what these return.
//
// In the ring view the keys only move: + and - move an aim, shown by name in a small overlay over the page that stays; the
// aimed page opens after kPauseMs without a key, or entered on OK, and Back drops the aim. Without an overlay OK enters the
// page, Back goes Home; long Back jumps to the page chosen in Settings. An entered page owns the keys (the page's own scroll and actions); the Back it does not take leaves to
// the ring on the same page. The stop keeps the view last shown.
#pragma once
#include <cstdint>
#include "k2/core/strpack.hpp"
#include "k2/ui/rail_title.hpp"
#include "k2/ui/ui_events.hpp"
#include "k2/ui/ui_labels.hpp"
#include "k2/ui/ui_types.hpp"

namespace k2::ring {

// The numbers are stored (uiprefs) and on the wire (settings, GET_STATE): the order round the ring is kOrder's.
enum class Pos : uint8_t { Home, Numbers, Graph, Link, Tools, Log, K2 };
inline constexpr int kCount = 7;
inline constexpr Pos kOrder[kCount] = {Pos::Home, Pos::Link, Pos::Numbers, Pos::Graph, Pos::K2, Pos::Log, Pos::Tools};
constexpr int place_of(Pos p) {   // where p sits in kOrder
    int i = 0;
    while (i < kCount - 1 && kOrder[i] != p) i++;
    return i;
}

inline constexpr uint32_t kPauseMs = 700;   // the overlay up and no key for this long: the aimed page opens

// The kept view of each two-view stop (Ui keeps the bits; RAM only): set = the second view.
inline constexpr uint8_t kViewLines = 1, kViewRipple = 2;

// The bits after page p was shown as its stop's view; any other page leaves them.
constexpr uint8_t note_view(uint8_t views, Page p) {
    if (p == Page::Detail) return static_cast<uint8_t>(views & ~kViewLines);
    if (p == Page::Lines) return static_cast<uint8_t>(views | kViewLines);
    if (p == Page::Graphs) return static_cast<uint8_t>(views & ~kViewRipple);
    if (p == Page::Ripple) return static_cast<uint8_t>(views | kViewRipple);
    return views;
}

// Entered at the top level: the view a declined short + / - shows (+ the second view, - the first), else Page::Count.
constexpr Page view_flip(Page p, Event e) {
    if (e.press != Press::Short) return Page::Count;
    if (e.button == Button::Plus) return p == Page::Detail ? Page::Lines : p == Page::Graphs ? Page::Ripple : Page::Count;
    if (e.button == Button::Minus) return p == Page::Lines ? Page::Detail : p == Page::Ripple ? Page::Graphs : Page::Count;
    return Page::Count;
}

constexpr Pos next(Pos p) { return kOrder[(place_of(p) + 1) % kCount]; }
constexpr Pos prev(Pos p) { return kOrder[(place_of(p) + kCount - 1) % kCount]; }

// Every ring page can be entered (Numbers too: entered, + / - switch its views).
constexpr bool can_enter(Pos) { return true; }

// The masthead text in the ring view: the page's own rail name, so an entered page keeps its place; a two-view stop names the
// view on its base page.
constexpr const rail::Title &mast_name(Pos p, Page base) {
    if (p == Pos::Numbers && base == Page::Lines) return rail::kLine;
    if (p == Pos::Graph && base == Page::Ripple) return rail::kRipple;
    static constexpr const rail::Title *kNames[kCount] = {&rail::kHome, &rail::kNum, &rail::kGraph, &rail::kLink, &rail::kTools, &rail::kLog, &rail::kK2};
    return *kNames[static_cast<int>(p) < kCount ? static_cast<int>(p) : 0];
}

// The plain name for the Settings row's tail (at most 7 characters: the row's tail room).
constexpr const char *name(Pos p) {
    constexpr auto kNames = strpack::texts<"Home", "Numbers", "Graphs", "Link", "Tools", "Log", "K2">;
    return kNames[static_cast<int>(p) < kCount ? static_cast<int>(p) : 0];
}

// The persisted long-Back target (uiprefs): anything out of range is Home.
constexpr Pos sanitize_target(unsigned v) { return v < static_cast<unsigned>(kCount) ? static_cast<Pos>(v) : Pos::Home; }

// Where the page sits in the ring: the base page, the first open menu (Menu::Count = none) and the Connection tab.
// Total: every combination lands in the ring, so any opener (remote, charger test, rescan) leaves a defined position.
constexpr Pos owner(Page base, Menu first, uint8_t /*tab*/) {
    Pos own = Pos::Home;
    if (base == Page::Detail || base == Page::Lines) own = Pos::Numbers;
    else if (base == Page::Graphs || base == Page::Ripple) own = Pos::Graph;
    else if (base == Page::Settings) own = Pos::K2;
    else if (base == Page::ChargerTest) own = Pos::Tools;
    switch (first) {
    case Menu::Trigger: case Menu::PdTrigger: case Menu::Tools: case Menu::Battery:
    case Menu::Supply: case Menu::Fuse: case Menu::ChargeLimit:
    case Menu::Cards: case Menu::PdStress: case Menu::PdSpec: case Menu::Spoof: case Menu::LoopProbe:
    case Menu::Twin: case Menu::Emarker: case Menu::Compat: return Pos::Tools;
    case Menu::Connection: return Pos::Link;
    case Menu::BlackBox: case Menu::Diagnosis: return Pos::Log;
    case Menu::Diag: case Menu::UsbLink: case Menu::Autorotate: case Menu::Memory: case Menu::Display: case Menu::HomeBoxes: return Pos::K2;
    case Menu::Share: case Menu::QrTest: case Menu::CableR: case Menu::Count: break;
    case Menu::CtSettings: break;   // the page that opened it: the K2 page or the charger test
    }
    return own;
}

// What showing a ring position builds: a base page (a two-view stop: its kept view), or a menu over any base page (Connection
// Overview for Link).
struct alignas(4) Target { Page page; Menu menu; uint8_t tab; };
constexpr Target target(Pos p, uint8_t views = 0) {
    switch (p) {
    case Pos::Home: return {Page::Home, Menu::Count, 0};
    case Pos::Numbers: return {views & kViewLines ? Page::Lines : Page::Detail, Menu::Count, 0};
    case Pos::Graph: return {views & kViewRipple ? Page::Ripple : Page::Graphs, Menu::Count, 0};
    case Pos::Link: return {Page::Lines, Menu::Connection, 0};
    case Pos::Tools: return {Page::Lines, Menu::Tools, 0};
    case Pos::Log: return {Page::Lines, Menu::Diagnosis, 0};
    case Pos::K2: return {Page::Settings, Menu::Count, 0};
    }
    return {Page::Home, Menu::Count, 0};
}

enum class Do : uint8_t { None, Show, Enter, Leave, Aim, Open, Drop };   // Aim: move the overlay; Open: show and enter; Drop: close the overlay
struct Step { Do what; Pos to; };

// A key in the ring view, on page cur; `up`: the overlay is up and names `aim` (else aim = cur). Every other press (long OK,
// long +/-, holds) is consumed with no effect.
constexpr Step view_key(Pos cur, bool up, Pos aim, Event e, Pos long_back) {
    if (e.press == Press::Short) {
        if (e.button == Button::Plus) return {Do::Aim, next(aim)};
        if (e.button == Button::Minus) return {Do::Aim, prev(aim)};
        if (e.button == Button::Ok) return {aim == cur ? Do::Enter : Do::Open, aim};
        if (e.button == Button::Back) return up ? Step{Do::Drop, cur} : Step{cur == Pos::Home ? Do::None : Do::Show, Pos::Home};
    } else if (e.press == Press::Long && e.button == Button::Back) {
        return {long_back != cur ? Do::Show : up ? Do::Drop : Do::None, long_back};
    }
    return {Do::None, cur};
}

// The strip in the ring view: Prev / Next move, Enter enters, Back goes Home and its long press
// (named Jump) goes to the chosen page; nothing is named when the long press would land where the short one does or on the
// page already in view. With the overlay up Back cancels it.
constexpr Strip view_strip(Pos cur, Pos long_back, bool up = false) {
    const bool jump = long_back != cur && long_back != Pos::Home;
    sl::Id back = jump ? sl::HomeJump : sl::Home;
    if (cur == Pos::Home) back = jump ? sl::Jump : sl::None;
    if (up) back = sl::Cancel;
    return {{back, sl::Prev, sl::Enter, sl::Next}};
}

// A Back the entered page did not take: a short one at the page's top level, or a long one anywhere, leaves to the ring.
// A short one one level down is an ordinary pop of that level.
constexpr Do entered_back(Press p, bool top_level) {
    if (p == Press::Long) return Do::Leave;
    return top_level ? Do::Leave : Do::None;
}

}  // namespace k2::ring
