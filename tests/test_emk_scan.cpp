// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::emk_scan: the stepped one-shot scan's query order, against scan_orientation's.
#include "k2/pd/emk_scan.hpp"
#include "test_util.h"

using namespace k2;
namespace es = k2::emk_scan;
using T = es::Try;
using N = es::Next;

static_assert(es::Cursor{}.step == 0 && es::Cursor{}.reask == 0, "a zero Cursor is the start (the driver state stays in .bss)");

static void test_silent_rows_then_the_next_orientation_then_a_miss() {
    es::Cursor c;
    CHECK_EQ(int(es::after(c, T::Silent, 2, false)), int(N::Query));
    CHECK_EQ(unsigned(c.attempt), 1u);
    CHECK_EQ(int(es::after(c, T::Acked, 2, false)), int(N::Query));
    CHECK_EQ(unsigned(c.attempt), 2u);
    CHECK_EQ(int(es::after(c, T::Silent, 2, false)), int(N::Visit));
    CHECK_EQ(unsigned(c.step), 1u);
    CHECK_EQ(unsigned(c.attempt), 0u);
    es::after(c, T::Silent, 2, false);
    es::after(c, T::Silent, 2, false);
    CHECK_EQ(int(es::after(c, T::Silent, 2, false)), int(N::Miss));
}

static void test_attached_plan_has_one_orientation() {
    es::Cursor c;
    es::after(c, T::Silent, 1, false);
    es::after(c, T::Silent, 1, false);
    CHECK_EQ(int(es::after(c, T::Silent, 1, false)), int(N::Miss));
}

static void test_first_row_answer_is_found_at_once() {
    es::Cursor c;
    CHECK_EQ(int(es::after(c, T::Answered, 2, false)), int(N::Found));
    CHECK_EQ(unsigned(c.row), 0u);
}

static void test_fallback_after_an_acked_first_row_is_kept() {
    es::Cursor c;
    es::after(c, T::Acked, 2, false);
    CHECK_EQ(int(es::after(c, T::Answered, 2, false)), int(N::Found));
    CHECK_EQ(unsigned(c.row), 1u);
}

static void test_fallback_after_a_silent_first_row_is_reasked() {
    es::Cursor c;
    es::after(c, T::Silent, 2, false);
    CHECK_EQ(int(es::after(c, T::Answered, 2, false)), int(N::Query));   // re-ask row 0
    CHECK_EQ(unsigned(c.attempt), 0u);
    CHECK_EQ(c.reask != 0, true);
    CHECK_EQ(int(es::after(c, T::Silent, 2, false)), int(N::Query));
    CHECK_EQ(int(es::after(c, T::Silent, 2, false)), int(N::Found));     // kFirstRetries re-asks, then the fallback
    CHECK_EQ(unsigned(c.row), 1u);

    es::Cursor d;
    es::after(d, T::Silent, 2, false);
    es::after(d, T::Answered, 2, false);
    CHECK_EQ(int(es::after(d, T::Answered, 2, false)), int(N::Found));   // the first row answers the re-ask
    CHECK_EQ(unsigned(d.row), 0u);

    es::Cursor e;
    es::after(e, T::Silent, 2, false);
    es::after(e, T::Silent, 2, false);
    es::after(e, T::Answered, 2, false);
    CHECK_EQ(int(es::after(e, T::Abort, 2, false)), int(N::Found));      // an Abort keeps the fallback the cable gave
    CHECK_EQ(unsigned(e.row), 2u);
}

static void test_abort_ends_the_orientation_and_a_fault_the_scan() {
    es::Cursor c;
    CHECK_EQ(int(es::after(c, T::Abort, 2, false)), int(N::Visit));   // a Hard Reset: the next orientation
    CHECK_EQ(unsigned(c.step), 1u);
    es::Cursor d;
    CHECK_EQ(int(es::after(d, T::Abort, 2, true)), int(N::Miss));     // a VCONN trip: no more orientations
}

int main() {
    test_silent_rows_then_the_next_orientation_then_a_miss();
    test_attached_plan_has_one_orientation();
    test_first_row_answer_is_found_at_once();
    test_fallback_after_an_acked_first_row_is_kept();
    test_fallback_after_a_silent_first_row_is_reasked();
    test_abort_ends_the_orientation_and_a_fault_the_scan();
    return test_report("test_emk_scan");
}
