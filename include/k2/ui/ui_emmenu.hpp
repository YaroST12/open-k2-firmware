// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Cable library's view flow, pure: no hardware, host-tested. The page opens on the list; OK opens a cable's page: its facts
// and two rows, Compat and Delete cable. Delete arms in its row and a second OK deletes; any other key only disarms. BACK goes
// to the list and leaves the page from there (the Ui pops it). Spoofing is its own tool.
#pragma once
#include <algorithm>
#include <cstdint>

#include "k2/ui/ui_events.hpp"

namespace k2 {

enum class EmView : uint8_t { List, Cable };
enum class EmCmd : uint8_t { None, Delete, Compat };

struct EmMenu {
    EmView view = EmView::List;
    bool armed = false;               // Delete took its first OK (the page ends it with the confirm window)
    int idx = 0;                      // highlighted saved cable (both views)
    int count = 0;                    // saved cables, kept current by the page
    int act = 0;                      // the cable page's cursor: 0 = Compat, 1 = Delete cable
    int act_lo = 0;                   // the first row there is (1 where Compat cannot open)

    // The library changed under the page: keep idx inside it, fall back to the list when the shown cable is gone.
    void set_count(int n) {
        count = n;
        if (idx >= n) idx = n > 0 ? n - 1 : 0;
        if (n == 0) view = EmView::List;
    }

    // Returns true when the event was consumed; *cmd is what the page must now do. BACK in the list is not consumed.
    bool on_event(Event e, EmCmd &cmd) {
        cmd = EmCmd::None;
        const bool ok = e.button == Button::Ok && e.press == Press::Short;
        if (armed && !ok) {
            armed = false;
            return true;
        }
        if (e.press != Press::Short) return false;
        const int d = e.button == Button::Plus ? 1 : -1;
        if (e.button == Button::Back) {
            if (view == EmView::List) return false;
            view = EmView::List;
        } else if (!ok) {
            if (view == EmView::Cable) act = std::clamp(act + d, act_lo, 1);
            else if (count > 0) idx = std::clamp(idx + d, 0, count - 1);   // stops at its ends
        } else if (view == EmView::List) {
            if (count > 0) view = EmView::Cable;
            act = act_lo;
        } else if (act == 0) {
            cmd = EmCmd::Compat;
        } else {
            if (armed) {
                cmd = EmCmd::Delete;
                view = EmView::List;
            }
            armed = !armed;
        }
        return true;
    }
};

}  // namespace k2
