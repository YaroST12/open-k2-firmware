// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The panel rectangle a floating pill (toast, notice, a page's status pill) owns while it is up: what is drawn under it stays
// off the panel, so a row that changes there is owed, not painted over the pill. When the pill goes, the page is painted once
// more with only that rectangle open (the Ui's restore pass): no wipe that waits for the paint pipeline, nothing outside it.
// Pure logic over a Down (begin(x0, y0, x1, y1), put(px, color, n)): lcd.cpp puts it in front of the black map, and
// tests/fake_lcd.cpp does the same.
#pragma once
#include <algorithm>
#include <cstdint>

namespace k2::lcd {

// Who draws: a held rectangle takes nothing from a lower level.
enum class Pill : std::uint8_t { Page, Status, Toast, Safety };

class PillHold {
public:
    static constexpr unsigned kSlots = 2;   // the bottom band and the top one

    // A pill draws between these: the windows it asks for make the slot's rectangle.
    void pill_begin() {
        rec_ = {};
        level_ = next_;
        recording_ = true;
    }
    void pill_end(bool top) {
        recording_ = false;
        Slot& s = slot_[top];
        if (rec_.x0 <= rec_.x1 && level_ >= s.level) s = {rec_, level_, false};
        level_ = Pill::Page;
    }
    // The pill of `level` in that slot is gone. One covered by a higher pill owes nothing: that one's restore paints the page.
    void drop(bool top, Pill level) {
        if (slot_[top].level == level) slot_[top].stale = true;
    }
    // The slot's area is about to be painted whole by its caller: hold nothing there.
    void release(bool top) { slot_[top] = {}; }
    // Another page, a rotation, a full-screen fill: nothing on the panel is a pill's any more.
    void forget() {
        for (Slot& s : slot_) s = {};
    }
    bool stale() const { return slot_[0].stale || slot_[1].stale; }

    // The restore pass of the dropped pills: until restore_end() only their rectangles take pixels.
    bool restore_begin() {
        for (unsigned i = 0; i < kSlots; ++i) {
            if (!slot_[i].stale) continue;
            only_ = static_cast<std::uint8_t>(only_ | 1u << i);
            owed_[i] = slot_[i].r;
            slot_[i] = {};
        }
        return only_ != 0;
    }
    void restore_end() { only_ = 0; }
    // In the restore pass: the panel rows that take pixels, so the painters skip the rest (lcd::sink_band).
    bool rows(std::uint16_t& first, std::uint16_t& last) const {
        if (!only_) return false;
        first = 0xFFFF;
        last = 0;
        for (unsigned i = 0; i < kSlots; ++i) {
            if (!(only_ >> i & 1u)) continue;
            first = std::min(first, owed_[i].y0);
            last = std::max(last, owed_[i].y1);
        }
        return true;
    }

    // Levels the pills drawn while one lives (Status otherwise).
    class As {
    public:
        As(PillHold& h, Pill level) : h_(h), was_(h.next_) { h.next_ = level; }
        ~As() { h_.next_ = was_; }
        As(const As&) = delete;
        As& operator=(const As&) = delete;

    private:
        PillHold& h_;
        Pill was_;
    };

    // ---- the stream ----
    template <class Down> void begin(Down&& down, std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
        if (recording_) {
            rec_.x0 = std::min(rec_.x0, x0);
            rec_.y0 = std::min(rec_.y0, y0);
            rec_.x1 = std::max(rec_.x1, x1);
            rec_.y1 = std::max(rec_.y1, y1);
        }
        const Rect w{x0, y0, x1, y1};
        cut_ = only_ != 0;
        for (const Slot& s : slot_) cut_ = cut_ || (blocks(s) && s.r.crosses(w));
        if (!cut_) return down.begin(x0, y0, x1, y1);
        win_ = w;
        pos_ = end_ = 0;
    }
    // px = nullptr: n pixels of one color.
    template <class Down> void put(Down&& down, const std::uint16_t* px, std::uint16_t color, std::uint32_t n) {
        if (!cut_) return down.put(px, color, n);
        while (n) {
            if (pos_ == end_) next_run(down);
            const std::uint32_t k = std::min(n, end_ - pos_);
            if (open_) down.put(px, color, k);
            if (px) px += k;
            pos_ += k;
            n -= k;
        }
    }

private:
    struct Rect {
        std::uint16_t x0 = 0xFFFF, y0 = 0xFFFF, x1 = 0, y1 = 0;
        bool covers(unsigned x, unsigned y) const { return x >= x0 && x <= x1 && y >= y0 && y <= y1; }
        bool crosses(const Rect& o) const { return x0 <= o.x1 && x1 >= o.x0 && y0 <= o.y1 && y1 >= o.y0; }
    };
    struct Slot {
        Rect r{};
        Pill level = Pill::Page;   // Page: nothing held
        bool stale = false;
    };
    bool blocks(const Slot& s) const { return s.level > level_; }
    bool hidden(unsigned x, unsigned y) const {
        for (const Slot& s : slot_)
            if (blocks(s) && s.r.covers(x, y)) return true;
        if (!only_) return false;
        for (unsigned i = 0; i < kSlots; ++i)
            if ((only_ >> i & 1u) && owed_[i].covers(x, y)) return false;
        return true;
    }
    // The next edge of any rectangle past `at` on one axis, at most `end`.
    static void edge(unsigned at, unsigned lo, unsigned hi, unsigned& end) {
        if (lo > at) end = std::min(end, lo);
        if (hi + 1 > at) end = std::min(end, hi + 1);
    }
    // The run of the window from pos_ that is all shown or all hidden: whole rows from a row's start, else the part of one row.
    template <class Down> [[gnu::noinline]] void next_run(Down&& down) {
        const std::uint32_t w = win_.x1 - win_.x0 + 1u;
        const unsigned x = win_.x0 + pos_ % w, y = win_.y0 + pos_ / w;
        unsigned xe = win_.x1 + 1u, ye = std::max<unsigned>(win_.y1, y) + 1u;
        for (unsigned i = 0; i < kSlots; ++i) {
            for (const Rect* r : {blocks(slot_[i]) ? &slot_[i].r : nullptr, only_ >> i & 1u ? &owed_[i] : nullptr}) {
                if (!r) continue;
                edge(x, r->x0, r->x1, xe);
                edge(y, r->y0, r->y1, ye);
            }
        }
        open_ = !hidden(x, y) && y <= win_.y1;
        if (x == win_.x0 && xe == win_.x1 + 1u) {
            end_ = pos_ + (ye - y) * w;
            ye -= 1;
        } else {
            end_ = pos_ + (xe - x);
            ye = y;
        }
        if (open_)
            down.begin(static_cast<std::uint16_t>(x), static_cast<std::uint16_t>(y), static_cast<std::uint16_t>(xe - 1),
                       static_cast<std::uint16_t>(ye));
    }

    Slot slot_[kSlots]{};
    Rect owed_[kSlots]{}, rec_{}, win_{};
    std::uint32_t pos_ = 0, end_ = 0;
    Pill level_ = Pill::Page;     // of what draws now
    Pill next_ = Pill::Status;    // of the next pill
    std::uint8_t only_ = 0;
    bool recording_ = false, cut_ = false, open_ = false;
};

inline PillHold pill_hold;

}  // namespace k2::lcd
