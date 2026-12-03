// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Saved cables page's view flow, pure: no hardware, host-tested. The page is pushed from Connection's Cable tab and
// opens on the list; OK opens a cable's detail (+/- step the cables there too), OK there its actions (Compat, Delete cable),
// Delete asks first and OK on the question deletes. BACK steps one level out and leaves the page from the list (the Ui pops
// it). Spoofing is its own tool.
#pragma once
#include <algorithm>
#include <cstdint>

#include "k2/ui/ui_events.hpp"

namespace k2 {

enum class EmView : uint8_t { List, Detail, Confirm, Actions };
enum class EmCmd : uint8_t { None, Delete, Compat };

struct EmMenu {
    EmView view = EmView::List;
    int idx = 0;                      // highlighted saved cable (every view)
    int count = 0;                    // saved cables, kept current by the page
    int act = 0;                      // Actions cursor: 0 = Compat, 1 = Delete cable
    int act_lo = 0;                   // the first action there is (1 in a build without Compat)

    // The library changed under the page: keep idx inside it, fall back to the list when the shown cable is gone.
    void set_count(int n) {
        count = n;
        if (idx >= n) idx = n > 0 ? n - 1 : 0;
        if (n == 0) view = EmView::List;
    }

    // Returns true when the event was consumed; *cmd is what the page must now do. BACK in the list is not consumed.
    bool on_event(Event e, EmCmd &cmd) {
        cmd = EmCmd::None;
        if (e.press != Press::Short) return false;
        const int d = e.button == Button::Plus ? 1 : -1;
        switch (e.button) {
        case Button::Back:
            if (view == EmView::List) return false;
            view = view == EmView::Detail ? EmView::List : view == EmView::Actions ? EmView::Detail : EmView::Actions;
            return true;
        case Button::Plus:
        case Button::Minus:
            if (view == EmView::Actions) act = std::clamp(act + d, act_lo, 1);
            else if (view != EmView::Confirm && count > 0) idx = std::clamp(idx + d, 0, count - 1);   // stops at its ends
            return true;
        case Button::Ok:
            if (view == EmView::List) {
                if (count > 0) view = EmView::Detail;
            } else if (view == EmView::Detail) {
                view = EmView::Actions;
                act = act_lo;
            } else if (view == EmView::Actions) {
                if (act == 0) cmd = EmCmd::Compat;
                else view = EmView::Confirm;
            } else {   // Confirm
                cmd = EmCmd::Delete;
                view = EmView::List;
            }
            return true;
        }
        return true;
    }
};

}  // namespace k2
