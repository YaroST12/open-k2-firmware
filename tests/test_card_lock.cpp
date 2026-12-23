// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The card store's writer lock (k2/chargertest/card_lock.hpp).
#include "k2/chargertest/card_lock.hpp"
#include "test_util.h"

using namespace k2::report_card;
using Gate = WriterLock::Gate;

// A write under way is its owner's: the owner goes on, another writer waits, and once it is done the lock is free.
static void test_owner_keeps_its_write() {
    WriterLock l;
    CHECK_EQ(int(l.gate(false, 0)), int(Gate::Open));
    l.enter(Owner::Spec);
    CHECK_EQ(int(l.gate(false, 10)), int(Gate::Open));
    l.leave(true, 10);   // under way
    CHECK_EQ(int(l.owner()), int(Owner::Spec));
    CHECK_EQ(int(l.gate(true, 20)), int(Gate::Wait));   // a sync writer (no scope)
    l.enter(Owner::Merge);
    CHECK_EQ(int(l.gate(true, 30)), int(Gate::Wait));   // the merge
    l.leave(true, 30);   // it wrote nothing: the lock stays the save's, its clock too
    CHECK_EQ(int(l.owner()), int(Owner::Spec));
    CHECK_EQ(l.idle_ms(30), 20u);
    l.enter(Owner::Spec);
    CHECK_EQ(int(l.gate(true, 40)), int(Gate::Open));
    l.leave(true, 40);
    CHECK_EQ(l.idle_ms(40), 0u);
    l.enter(Owner::Spec);
    l.leave(false, 50);   // done
    CHECK_EQ(int(l.owner()), int(Owner::None));
    l.enter(Owner::Merge);
    CHECK_EQ(int(l.gate(false, 60)), int(Gate::Open));
    l.leave(true, 60);
    CHECK_EQ(int(l.owner()), int(Owner::Merge));
    CHECK_EQ(int(l.gate(true, 70)), int(Gate::Wait));
}

// An owner with no call for kStaleMs loses its write to the next writer; one that ended under another name frees the lock.
static void test_stale_owner_is_dropped() {
    WriterLock l;
    l.enter(Owner::Spec);
    l.leave(true, 1000);
    CHECK_EQ(int(l.gate(true, 1000 + kStaleMs - 1)), int(Gate::Wait));
    CHECK_EQ(int(l.gate(true, 1000 + kStaleMs)), int(Gate::Drop));
    l.dropped();
    CHECK_EQ(int(l.owner()), int(Owner::None));
    CHECK_EQ(int(l.gate(true, 1000 + kStaleMs)), int(Gate::Open));
    l.enter(Owner::Spec);
    l.leave(true, 0xFFFFFF00u);   // across the clock's wrap
    CHECK_EQ(int(l.gate(true, 0x10u)), int(Gate::Wait));
    CHECK_EQ(int(l.gate(false, 0x10u)), int(Gate::Open));   // the store is no longer busy: free
    CHECK_EQ(int(l.owner()), int(Owner::None));
}

// Time in which nobody could write (a busy link, a screenshot holding the loop, a flash-quiet trigger) is not the owner's
// silence: the writers' pass restarts its clock. An owner that stays silent while writes are open is still dropped.
static void test_a_closed_stretch_is_not_the_owners_silence() {
    WriterLock l;
    l.enter(Owner::Spec);
    l.leave(true, 1000);
    for (std::uint32_t t = 1000; t <= 4050; t += 10) l.pass(false, t);   // 3 s of closed passes
    l.pass(true, 4060);
    CHECK_EQ(int(l.gate(true, 4060)), int(Gate::Wait));
    l.enter(Owner::Spec);
    l.leave(true, 4070);
    l.pass(true, 7200);   // no pass for 3 s (the loop stood still): held too
    CHECK_EQ(int(l.gate(true, 7200)), int(Gate::Wait));
    std::uint32_t t = 7200;
    for (; t < 7200 + kStaleMs; t += 10) l.pass(true, t);
    CHECK_EQ(int(l.gate(true, t)), int(Gate::Drop));
}

int main() {
    test_owner_keeps_its_write();
    test_stale_owner_is_dropped();
    test_a_closed_stretch_is_not_the_owners_silence();
    return test_report("test_card_lock");
}
