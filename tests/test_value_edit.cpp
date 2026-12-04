// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the kit value editor's pure part (include/k2/ui/value_edit.hpp): which key opens, steps, closes or leaves an
// open value row, the clamped step over an index range (an off-list value starts at an end), and the editor's strip.
#include "test_util.h"
#include "k2/ui/value_edit.hpp"

using namespace k2;
using namespace k2::kit;

namespace {
constexpr Event ev(Button b, Press p = Press::Short) { return {b, p}; }

void test_keys() {
    // closed: only a short OK on an editable row opens; everything else is the page's
    CHECK_EQ(int(edit_key(false, true, ev(Button::Ok)).act), int(EditAct::Open));
    CHECK_EQ(int(edit_key(false, false, ev(Button::Ok)).act), int(EditAct::None));
    CHECK_EQ(int(edit_key(false, true, ev(Button::Plus)).act), int(EditAct::None));
    CHECK_EQ(int(edit_key(false, true, ev(Button::Back)).act), int(EditAct::None));
    CHECK_EQ(int(edit_key(false, true, ev(Button::Ok, Press::Long)).act), int(EditAct::None));
    // open: + steps up, - steps down, OK or Back closes (the shown value stays), long Back closes and lets the page go
    EditKey k = edit_key(true, true, ev(Button::Plus));
    CHECK_EQ(int(k.act), int(EditAct::Step));
    CHECK_EQ(k.dir, 1);
    k = edit_key(true, true, ev(Button::Minus));
    CHECK_EQ(int(k.act), int(EditAct::Step));
    CHECK_EQ(k.dir, -1);
    CHECK_EQ(int(edit_key(true, true, ev(Button::Ok)).act), int(EditAct::Close));
    CHECK_EQ(int(edit_key(true, true, ev(Button::Back)).act), int(EditAct::Close));
    CHECK_EQ(int(edit_key(true, true, ev(Button::Back, Press::Long)).act), int(EditAct::Leave));
    // open: long OK and long or held -/+ do nothing, and nothing else sees them (no page switch under an open value)
    CHECK_EQ(int(edit_key(true, true, ev(Button::Ok, Press::Long)).act), int(EditAct::Swallow));
    CHECK_EQ(int(edit_key(true, true, ev(Button::Plus, Press::Long)).act), int(EditAct::Swallow));
    CHECK_EQ(int(edit_key(true, true, ev(Button::Minus, Press::Hold)).act), int(EditAct::Swallow));
}

void test_step() {
    CHECK_EQ(edit_step(0, 4, 1), 1);
    CHECK_EQ(edit_step(2, 4, -1), 1);
    CHECK_EQ(edit_step(3, 4, 1), 3);    // stops at the ends
    CHECK_EQ(edit_step(0, 4, -1), 0);
    CHECK_EQ(edit_step(-1, 5, 1), 0);   // an off-list value (the remote wrote one): + starts on the first, - on the last
    CHECK_EQ(edit_step(-1, 5, -1), 4);
    CHECK_EQ(edit_step(0, 1, 1), 0);
    CHECK_EQ(edit_can_step(3, 4, 1), false);
    CHECK_EQ(edit_can_step(3, 4, -1), true);
    CHECK_EQ(edit_can_step(0, 4, -1), false);
    CHECK_EQ(edit_can_step(-1, 4, -1), true);
}

void test_strip() {
    const Strip base{{sl::Back, sl::Up, sl::Open, sl::Dn}};
    Strip s = edit_strip(base, true, true);
    CHECK_EQ(int(s[Button::Ok]), int(sl::Done));
    CHECK_EQ(int(s[Button::Plus]), int(sl::Inc));
    CHECK_EQ(int(s[Button::Minus]), int(sl::Dec));
    CHECK_EQ(int(s[Button::Back]), int(sl::Back));
    s = edit_strip(base, false, true);   // at the bottom: - is dim
    CHECK_EQ(int(s[Button::Minus]), int(sl::DecDim));
    s = edit_strip(base, true, false);
    CHECK_EQ(int(s[Button::Plus]), int(sl::IncDim));
}
}  // namespace

int main() {
    test_keys();
    test_step();
    test_strip();
    return test_report("test_value_edit");
}
