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

int main() {
    test_owner_keeps_its_write();
    test_stale_owner_is_dropped();
    return test_report("test_card_lock");
}
