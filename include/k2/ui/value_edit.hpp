// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The kit value editor (user 2026-12-05): one row kind for every setting with more than two values. OK opens the row's value
// (the tail boxed, kit::RowSpec::tail_edit), - / + step it and each step applies at once, OK or Back closes and keeps the
// value shown. Pure code over values, host-tested (tests/test_value_edit.cpp); the page owns the values and their saving.
#pragma once

#include <cstdint>

#include "k2/ui/ui_events.hpp"
#include "k2/ui/ui_labels.hpp"

namespace k2::kit {

// Swallow: the key does nothing while a value is open, and nothing else sees it. Leave: close, then the page lets the key go
// on (long Back leaves the page).
enum class EditAct : std::uint8_t { None, Open, Step, Close, Leave, Swallow };
struct EditKey { EditAct act; std::int8_t dir; };

// `open`: a value is open; `editable`: the focused row is a value row. None = the page handles the key as a list key.
constexpr EditKey edit_key(bool open, bool editable, Event e) {
    if (!open) return {e.press == Press::Short && e.button == Button::Ok && editable ? EditAct::Open : EditAct::None, 0};
    if (e.button == Button::Back) return {e.press == Press::Short ? EditAct::Close : EditAct::Leave, 0};
    if (e.press != Press::Short) return {EditAct::Swallow, 0};
    if (e.button == Button::Ok) return {EditAct::Close, 0};
    return {EditAct::Step, static_cast<std::int8_t>(e.button == Button::Plus ? 1 : -1)};
}

// One step over the indices 0..count-1, stopping at the ends. An off-list value (idx < 0, a remote write outside the list)
// starts at the end the key points away from: + gives the first, - the last.
constexpr int edit_step(int idx, int count, int dir) {
    if (idx < 0 || idx >= count) return dir > 0 ? 0 : count - 1;
    const int n = idx + dir;
    return n < 0 ? 0 : n >= count ? count - 1 : n;
}
constexpr bool edit_can_step(int idx, int count, int dir) { return idx < 0 || idx >= count || edit_step(idx, count, dir) != idx; }

// The strip while a value is open: - / + (dim at an end), OK Done, Back as the page has it.
[[gnu::noinline]] constexpr Strip edit_strip(Strip base, bool can_dec, bool can_inc) {
    base[Button::Ok] = sl::Done;
    base[Button::Minus] = can_dec ? sl::Dec : sl::DecDim;
    base[Button::Plus] = can_inc ? sl::Inc : sl::IncDim;
    return base;
}

}  // namespace k2::kit
