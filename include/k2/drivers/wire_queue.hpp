// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The pixel work on its way to the panel: windows, runs and fills wait here while the caller composes the next ones, so the wire
// and the CPU work at the same time. One transfer runs at a time. The next one starts when somebody looks (poll: every stream call,
// every main-loop pass), there is no interrupt. A caller waits only when the queue is full.
//
// Pure logic over a Hw: lcd.cpp puts it on SPI3 + DMA, tests/test_wire_queue.cpp on a panel model. Hw has
//   bool done()                              the transfer started last is over (true when there was none)
//   void window(x0, y0, x1, y1)              the pixels that follow go into this window
//   void start(const uint16_t* px, n, inc)   n pixels from px, or n times *px; px stays valid until done()
//   void idle()                              one turn of waiting (services USB and PD)
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include "k2/core/math_opt.hpp"

namespace k2::lcd {

class WireQueue {
public:
    static constexpr std::uint32_t kPx = 704;      // pixels waiting (1408 B)
    static constexpr std::uint32_t kOps = 32;      // runs waiting
    static constexpr std::uint32_t kLead = 4096;   // pixels of wire time (2.2 ms) a caller may be ahead: bounds the wait of the next one
    static constexpr std::uint32_t kInline = 32;   // a shorter fill joins the run before it, as pixels
    static constexpr std::uint32_t kStart = 128;   // a run that still grows goes out from this length on

    // What follows goes to this window. A window with nothing after it costs nothing.
    void window(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
        win_[0] = static_cast<std::uint8_t>(x0); win_[1] = static_cast<std::uint8_t>(y0);
        win_[2] = static_cast<std::uint8_t>(x1); win_[3] = static_cast<std::uint8_t>(y1);
        win_pending_ = sealed_ = true;
    }

    template <class Hw> void pixels(Hw& hw, const std::uint16_t* px, std::uint32_t n) {
        while (n) {
            std::uint16_t* to;
            const std::uint32_t k = room(hw, n, to);
            std::uint32_t i = 0;
            for (; i + 4 <= k; i += 4) std::memcpy(to + i, px + i, 4 * sizeof *px);   // two words, inline
            for (; i < k; ++i) to[i] = px[i];
            px += k;
            n -= k;
            poll(hw);
        }
    }

    template <class Hw> void fill(Hw& hw, std::uint16_t color, std::uint32_t n) {
        if (n < kInline) {
            while (n) {
                std::uint16_t* to;
                const std::uint32_t k = room(hw, n, to);
                std::fill_n(to, k, color);
                n -= k;
            }
            poll(hw);
            return;
        }
        while (n) {
            const std::uint32_t k = std::min(n, kLead / 2);
            Op& o = add(hw, k);
            o.color = color;
            o.fill = true;
            sealed_ = true;
            n -= k;
            poll(hw);
        }
    }

    // No more pixels for the last run: it need not wait for company.
    template <class Hw> void seal(Hw& hw) { sealed_ = true; poll(hw); }

    // The wire goes on if it can. True: work is left, look again.
    template <class Hw> bool poll(Hw& hw) {
        if (busy_) {
            if (!hw.done()) return true;
            retire();
        }
        if (ops_ == 0) return false;
        Op& o = op_[head_];
        if (ops_ == 1 && !sealed_ && o.n < kStart) return true;
        if (o.win) hw.window(o.at[0], o.at[1], o.at[2], o.at[3]);
        busy_ = true;
        hw.start(o.fill ? &o.color : px_ + o.color, o.n, !o.fill);
        return true;
    }

    // Until everything is out.
    template <class Hw> void drain(Hw& hw) {
        sealed_ = true;
        while (poll(hw)) hw.idle();
        win_pending_ = false;
    }

    bool empty() const { return ops_ == 0; }

private:
    struct Op {
        std::uint16_t n;
        std::uint16_t color;   // of a fill; of a run: where it starts in px_
        std::uint8_t at[4];
        bool win, fill;
    };

    void retire() {
        const Op& o = op_[head_];
        if (!o.fill) used_ -= o.n;
        lead_ -= o.n;
        head_ = (head_ + 1) % kOps;
        --ops_;
        busy_ = false;
    }

    template <class Hw> Op& add(Hw& hw, std::uint32_t n) {
        sealed_ = true;   // the run before is complete: it may go out while we wait
        while (ops_ == kOps || (ops_ && lead_ + n > kLead)) {
            poll(hw);
            if (ops_ == kOps || (ops_ && lead_ + n > kLead)) hw.idle();
        }
        Op& o = op_[(head_ + ops_) % kOps];
        o.n = static_cast<std::uint16_t>(n);
        o.win = win_pending_;
        for (unsigned i = 0; i < 4; ++i) o.at[i] = win_[i];
        win_pending_ = false;
        lead_ += n;
        ++ops_;
        return o;
    }

    // Room for up to n pixels of the current run in one piece: counted as filled, the caller writes them before the next poll.
    template <class Hw> std::uint32_t room(Hw& hw, std::uint32_t n, std::uint16_t*& to) {
        while (used_ == kPx) {
            sealed_ = true;
            poll(hw);
            if (used_ == kPx) hw.idle();
        }
        if (put_ == kPx) { put_ = 0; sealed_ = true; }
        n = math::min3(n, kPx - put_, kPx - used_);
        // The last run grows while it waits: not the one on the wire, and not past the lead.
        if (!sealed_ && ops_ > (busy_ ? 1u : 0u) && lead_ + n <= kLead) {
            Op& o = op_[(head_ + ops_ - 1) % kOps];
            o.n = static_cast<std::uint16_t>(o.n + n);
            lead_ += n;
        } else {
            Op& o = add(hw, n);
            o.fill = false;
            o.color = static_cast<std::uint16_t>(put_);
            sealed_ = false;
        }
        to = px_ + put_;
        put_ += n;
        used_ += n;
        return n;
    }

    std::uint32_t used_ = 0, put_ = 0;   // pixels in px_, and where the next one goes
    std::uint32_t head_ = 0, ops_ = 0;
    std::uint32_t lead_ = 0;             // pixels of all runs that are not out yet
    std::uint8_t win_[4]{};
    bool win_pending_ = false, sealed_ = false, busy_ = false;
    Op op_[kOps]{};
    std::uint16_t px_[kPx]{};
};

}  // namespace k2::lcd
