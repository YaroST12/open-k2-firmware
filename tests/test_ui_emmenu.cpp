// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_emmenu.hpp"
#include "test_util.h"

using namespace k2;

static Event S(Button b) { return {b, Press::Short}; }

static void test_flow() {
    EmMenu m; EmCmd c;
    CHECK_EQ(int(m.view), int(EmView::List));         // the page opens on the list
    m.set_count(3);
    CHECK_EQ(m.on_event(S(Button::Back), c) ? 1 : 0, 0);   // BACK in the list leaves the page
    m.on_event(S(Button::Plus), c); CHECK_EQ(m.idx, 1);
    m.on_event(S(Button::Minus), c); m.on_event(S(Button::Minus), c); CHECK_EQ(m.idx, 0);   // stops at the first
    m.on_event(S(Button::Plus), c); m.on_event(S(Button::Plus), c); m.on_event(S(Button::Plus), c);
    CHECK_EQ(m.idx, 2);                                                  // stops at the last
    m.on_event(S(Button::Minus), c); CHECK_EQ(m.idx, 1);
    m.on_event(S(Button::Ok), c);                                        // the cable's page, on Compat
    CHECK_EQ(int(m.view), int(EmView::Cable)); CHECK_EQ(int(c), int(EmCmd::None)); CHECK_EQ(m.act, 0);
    m.on_event(S(Button::Minus), c); CHECK_EQ(m.act, 0); CHECK_EQ(m.idx, 1);   // the two rows stop at their ends, the cable stays
    m.on_event(S(Button::Ok), c);
    CHECK_EQ(int(c), int(EmCmd::Compat)); CHECK_EQ(int(m.view), int(EmView::Cable));
    m.on_event(S(Button::Plus), c); m.on_event(S(Button::Plus), c); CHECK_EQ(m.act, 1);
    m.on_event(S(Button::Back), c); CHECK_EQ(int(m.view), int(EmView::List)); CHECK_EQ(m.idx, 1);
    m.on_event(S(Button::Ok), c); CHECK_EQ(m.act, 0);                    // the page opens on its first row again
    CHECK_EQ(m.on_event({Button::Ok, Press::Long}, c) ? 1 : 0, 0);       // long OK is the page's (Share)
}

// Delete takes two OK presses in its row; every other key between them only disarms.
static void test_delete_arms() {
    EmMenu m; EmCmd c;
    m.set_count(2);
    m.on_event(S(Button::Ok), c);
    m.on_event(S(Button::Plus), c);
    const Event others[] = {S(Button::Minus), S(Button::Plus), S(Button::Back), {Button::Ok, Press::Long}, {Button::Back, Press::Long}};
    for (const Event &e : others) {
        m.on_event(S(Button::Ok), c);
        CHECK_EQ(m.armed ? 1 : 0, 1); CHECK_EQ(int(c), int(EmCmd::None));
        CHECK_EQ(m.on_event(e, c) ? 1 : 0, 1);
        CHECK_EQ(m.armed ? 1 : 0, 0); CHECK_EQ(int(c), int(EmCmd::None));
        CHECK_EQ(int(m.view), int(EmView::Cable)); CHECK_EQ(m.act, 1);
    }
    m.on_event(S(Button::Ok), c);
    m.on_event(S(Button::Ok), c);
    CHECK_EQ(int(c), int(EmCmd::Delete)); CHECK_EQ(int(m.view), int(EmView::List)); CHECK_EQ(m.armed ? 1 : 0, 0);
    // A build without Compat, or no menu level for it: Delete is the only row
    EmMenu d; d.act_lo = 1; d.set_count(1);
    d.on_event(S(Button::Ok), c); CHECK_EQ(d.act, 1);
    d.on_event(S(Button::Minus), c); CHECK_EQ(d.act, 1);
    d.on_event(S(Button::Ok), c); CHECK_EQ(d.armed ? 1 : 0, 1);
}

static void test_count_changes() {
    EmMenu m; EmCmd c;
    m.set_count(2);
    m.on_event(S(Button::Plus), c);                   // idx 1 (last)
    m.on_event(S(Button::Ok), c);                     // its page
    m.set_count(1);                                   // the shown cable was deleted elsewhere
    CHECK_EQ(m.idx, 0); CHECK_EQ(int(m.view), int(EmView::Cable));
    m.set_count(0);
    CHECK_EQ(int(m.view), int(EmView::List));
    m.on_event(S(Button::Ok), c);                     // empty list: OK does nothing
    CHECK_EQ(int(m.view), int(EmView::List));
    m.on_event(S(Button::Plus), c); CHECK_EQ(m.idx, 0);
}

int main() {
    test_flow();
    test_delete_arms();
    test_count_changes();
    return test_report("test_ui_emmenu");
}
