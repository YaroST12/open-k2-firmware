// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::emk_retry: the query order of the Link page's cable-alone read retry.
#include "k2/pd/emk_retry.hpp"
#include "test_util.h"

using namespace k2;
namespace er = k2::emk_retry;
using O = er::Outcome;
using N = er::Next;

static_assert(er::Cursor{}.row == 0 && !er::Cursor{}.no_fallbacks, "a zero Cursor is the start (the driver state stays in .bss)");

static void test_first_row_repeats_for_the_dwell_then_the_fallbacks() {
    er::Cursor c;
    CHECK_EQ(int(er::after(c, O::Silent, false)), int(N::Query));
    CHECK_EQ(unsigned(c.attempt), 0u);
    CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Query));   // the first visit runs the fallbacks
    CHECK_EQ(unsigned(c.attempt), 1u);
    CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Query));
    CHECK_EQ(unsigned(c.attempt), 2u);
    CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Visit));
    CHECK_EQ(unsigned(c.step), 1u);
    CHECK_EQ(unsigned(c.attempt), 0u);
    CHECK_EQ(unsigned(c.visit), 1u);
}

static void test_fallbacks_run_on_every_fourth_orientation_pair() {
    er::Cursor c;
    int with = 0;
    for (int v = 0; v < 16; v++) {
        const bool fb = !c.no_fallbacks;
        with += fb;
        CHECK_EQ(int(er::after(c, O::Silent, true)), int(fb ? N::Query : N::Visit));
        if (fb) {
            er::after(c, O::Silent, true);
            CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Visit));
        }
        CHECK_EQ(unsigned(c.step), unsigned((v + 1) & 1));   // the orientations alternate
    }
    CHECK_EQ(with, 4);   // visits 0,1 then 8,9 of 16
}

static void test_first_row_answer_is_found_at_once() {
    er::Cursor c;
    er::after(c, O::Silent, false);
    CHECK_EQ(int(er::after(c, O::Answered, false)), int(N::Found));
    CHECK_EQ(unsigned(c.row), 0u);
}

static void test_fallback_answer_after_a_first_row_goodcrc_is_kept() {
    er::Cursor c;
    er::after(c, O::Acked, true);                                   // first row GoodCRC, no answer
    CHECK_EQ(int(er::after(c, O::Answered, true)), int(N::Found));  // row 1 answered
    CHECK_EQ(unsigned(c.row), 1u);
}

static void test_fallback_answer_with_a_silent_first_row_reasks_it() {
    er::Cursor c;
    er::after(c, O::Silent, true);
    er::after(c, O::Silent, true);                                  // row 1 silent
    CHECK_EQ(int(er::after(c, O::Answered, true)), int(N::Query));  // row 2 answered: re-ask row 0
    CHECK_EQ(unsigned(c.attempt), 0u);
    CHECK_EQ(unsigned(c.row), 2u);
    CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Query));
    CHECK_EQ(int(er::after(c, O::Silent, true)), int(N::Found));    // kFirstRetries spent: the fallback stays
    CHECK_EQ(unsigned(c.row), 2u);

    er::Cursor d;
    er::after(d, O::Silent, true);
    er::after(d, O::Answered, true);
    CHECK_EQ(int(er::after(d, O::Answered, true)), int(N::Found));  // the re-ask answered: row 0
    CHECK_EQ(unsigned(d.row), 0u);
}

int main() {
    test_first_row_repeats_for_the_dwell_then_the_fallbacks();
    test_fallbacks_run_on_every_fourth_orientation_pair();
    test_first_row_answer_is_found_at_once();
    test_fallback_answer_after_a_first_row_goodcrc_is_kept();
    test_fallback_answer_with_a_silent_first_row_reasks_it();
    return test_report("test_emk_retry");
}
