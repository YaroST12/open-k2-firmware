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

// Who draws: a held rectangle takes nothing from a lower level. Warning is a standing amber line (the K2 is hot): every other
// pill goes over it and it comes back when that one goes.
enum class Pill : std::uint8_t { Page, Warning, Status, Toast, Safety };

class PillHold {
public:
    static constexpr unsigned kBottom = 0, kTop = 1, kMid = 2, kSlots = 3;   // the two pill bands, and the ring overlay's in the middle

    // A pill draws between these: the windows it asks for make the slot's rectangle.
    void pill_begin() {
        rec_ = {};
        level_ = next_ == Pill::Page ? Pill::Status : next_;
        recording_ = true;
    }
    void pill_end(unsigned slot) {
        recording_ = false;
        Slot& s = slot_[slot];
        if (rec_.x1 && level_ >= s.level) s = {rec_, level_, false};
        level_ = Pill::Page;
    }
    // The pill of `level` in that slot is gone. One covered by a higher pill owes nothing: that one's restore paints the page.
    void drop(unsigned slot, Pill level) {
        if (slot_[slot].level == level) slot_[slot].stale = true;
    }
    // A pill of `level` or higher stands in that slot: one of `level` need not be drawn again.
    bool held(unsigned slot, Pill level) const { return slot_[slot].level >= level && !slot_[slot].stale; }
    // The slot's area is about to be painted whole by its caller: hold nothing there.
    void release(unsigned slot) { slot_[slot] = {}; }
    // Another page, a rotation, a full-screen fill: nothing on the panel is a pill's any more.
    void forget() {
        for (Slot& s : slot_) s = {};
    }
    bool stale() const { return slot_[kBottom].stale || slot_[kTop].stale || slot_[kMid].stale; }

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
            last = std::max(last, static_cast<std::uint16_t>(owed_[i].y1 - 1u));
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
        if (recording_) record(x0, y0, x1, y1);
        cut_ = only_ != 0;
        for (const Slot& s : slot_) cut_ = cut_ || (blocks(s) && s.r.crosses(x0, y0, x1, y1));
        if (!cut_) return down.begin(x0, y0, x1, y1);
        win_ = {x0, y0, static_cast<std::uint16_t>(x1 + 1u), static_cast<std::uint16_t>(y1 + 1u)};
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
    struct Rect {   // x1, y1 one past the last pixel; all zero: empty
        std::uint16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        bool covers(unsigned x, unsigned y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
        bool crosses(unsigned ax, unsigned ay, unsigned bx, unsigned by) const { return ax < x1 && bx >= x0 && ay < y1 && by >= y0; }   // a..b, b included
    };
    struct Slot {
        Rect r{};
        Pill level = Pill::Page;   // Page: nothing held
        bool stale = false;
    };
    [[gnu::noinline]] void record(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
        if (!rec_.x1) rec_ = {x0, y0, 0, 0};
        rec_ = {std::min(rec_.x0, x0), std::min(rec_.y0, y0), static_cast<std::uint16_t>(std::max<unsigned>(rec_.x1, x1 + 1u)),
                static_cast<std::uint16_t>(std::max<unsigned>(rec_.y1, y1 + 1u))};
    }
    bool blocks(const Slot& s) const { return s.level > level_; }
    // The next edge of a rectangle past `at` on one axis, at most `end`.
    static unsigned edge(unsigned at, unsigned lo, unsigned hi, unsigned end) { return lo > at ? std::min(lo, end) : hi > at ? std::min(hi, end) : end; }
    // The run of the window from pos_ that is all shown or all hidden: whole rows from a row's start, else the part of one row.
    template <class Down> [[gnu::noinline]] void next_run(Down&& down) {
        const std::uint32_t w = win_.x1 - win_.x0;
        const unsigned x = win_.x0 + pos_ % w, y = win_.y0 + pos_ / w;
        unsigned xe = win_.x1, ye = std::max<unsigned>(win_.y1, y + 1u);
        bool held = y >= win_.y1, owed = only_ == 0;
        for (unsigned i = 0; i < 2 * kSlots; ++i) {   // each slot's held rectangle, then the owed ones
            const unsigned k = i % kSlots;
            const bool back = i >= kSlots;
            if (back ? !(only_ >> k & 1u) : !blocks(slot_[k])) continue;
            const Rect& r = back ? owed_[k] : slot_[k].r;
            xe = edge(x, r.x0, r.x1, xe);
            ye = edge(y, r.y0, r.y1, ye);
            if (r.covers(x, y)) (back ? owed : held) = true;
        }
        open_ = owed && !held;
        const bool whole = x == win_.x0 && xe == win_.x1;
        end_ = pos_ + (whole ? (ye - y) * w : xe - x);
        if (open_)
            down.begin(static_cast<std::uint16_t>(x), static_cast<std::uint16_t>(y), static_cast<std::uint16_t>(xe - 1),
                       static_cast<std::uint16_t>(whole ? ye - 1 : y));
    }

    Slot slot_[kSlots]{};
    Pill level_ = Pill::Page;     // of what draws now
    Pill next_ = Pill::Page;      // of the next pill, Page: Status (all zero at boot: the object is in .bss)
    std::uint8_t only_ = 0;
    bool recording_ = false, cut_ = false, open_ = false;
    Rect owed_[kSlots]{}, rec_{}, win_{};
    std::uint32_t pos_ = 0, end_ = 0;
};

inline PillHold pill_hold;

}  // namespace k2::lcd
