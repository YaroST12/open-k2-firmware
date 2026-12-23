// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The card store's writer lock (report_card_hw.cpp; the UI tests' stub): a stepped write (Store::stepped, several calls, one flash
// step each) is its owner's until done. Another writer waits meanwhile, and once the owner has made no call for kStaleMs of
// passes open to writes (pass()) it drops the write (Store::abandon: the files stay as they were) and goes on. Readers never
// wait: between two calls the store's files and index are the committed ones. Pure: the caller gives the store's busy() and the time.
#pragma once
#include <cstdint>

namespace k2::report_card {

enum class Owner : std::uint8_t { None, Spec, Merge };
inline constexpr std::uint32_t kStaleMs = 1000;

class WriterLock {
public:
    enum class Gate : std::uint8_t { Open, Wait, Drop };   // Drop: the owner went stale: abandon its write, dropped(), go on
    void enter(Owner o) { as_ = o; }   // the calls of `o` from here to leave()
    void leave(bool busy, std::uint32_t now_ms) {
        if (busy && (owner_ == Owner::None || owner_ == as_)) {
            owner_ = as_;
            last_ms_ = now_ms;
        } else if (!busy && owner_ == as_) {
            owner_ = Owner::None;
        }
        as_ = Owner::None;
    }
    // Once per pass of the writers' loop: `open` = a write may land now. A stretch in which none could (a busy link, a stalled or
    // skipped pass) is not the owner's silence: its clock restarts, or the first pass after it would drop a live write.
    void pass(bool open, std::uint32_t now_ms) {
        if (!open || now_ms - pass_ms_ >= kStaleMs / 2) last_ms_ = now_ms;
        pass_ms_ = now_ms;
    }
    // A writer's call: may it write now?
    Gate gate(bool busy, std::uint32_t now_ms) {
        if (owner_ == Owner::None || owner_ == as_) return Gate::Open;
        if (!busy) {   // done (or dropped) under another name
            owner_ = Owner::None;
            return Gate::Open;
        }
        return now_ms - last_ms_ < kStaleMs ? Gate::Wait : Gate::Drop;
    }
    void dropped() { owner_ = Owner::None; }
    Owner owner() const { return owner_; }
    std::uint32_t idle_ms(std::uint32_t now_ms) const { return now_ms - last_ms_; }

private:
    Owner owner_ = Owner::None;
    Owner as_ = Owner::None;
    std::uint32_t last_ms_ = 0;
    std::uint32_t pass_ms_ = 0;
};

}  // namespace k2::report_card
