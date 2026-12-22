// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// K2_BSS_OBJ(T, m) and the "union { T m; }" members leave T unconstructed on ARM and rely on zeroed storage, while the host
// constructs it. That is the same object only when T's default constructor writes nothing but zeros: checked here for every
// type used so. tests/test_bss_zero.py fails when a type of the sources is missing from this list.
#include <array>
#include <cstdio>
#include <cstring>
#include <new>
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_battery.hpp"
#include "k2/ui/ui_cards.hpp"
#include "k2/ui/ui_compat.hpp"
#include "k2/ui/ui_graphs.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_pdspec_page.hpp"
#include "k2/ui/ui_ripple.hpp"
#include "k2/ui/ui_twin.hpp"
#include "test_util.h"

using namespace k2;

// Constructed over two fills: a byte equal in both was written by the constructor (or is a value it computed), and must be 0;
// a byte that kept its fill is padding or a member without an initialiser.
template <class T>
static void zero_default(const char* name) {
    alignas(T) static unsigned char a[sizeof(T)], b[sizeof(T)];
    std::memset(a, 0xA5, sizeof a);
    std::memset(b, 0x5A, sizeof b);
    __asm__ volatile("" : : "r"(a), "r"(b) : "memory");   // the fills stay, also in an optimised build
    ::new (static_cast<void*>(a)) T;
    ::new (static_cast<void*>(b)) T;
    __asm__ volatile("" : : "r"(a), "r"(b) : "memory");
    int bad = 0;
    for (std::size_t i = 0; i < sizeof(T); i++)
        if (a[i] == b[i] && a[i] != 0) {
            if (!bad++) std::printf("%s: byte %zu of %zu is 0x%02x after the default constructor\n", name, i, sizeof(T), a[i]);
        }
    CHECK_EQ(bad, 0);
}
#define ZERO(T) zero_default<T>(#T)

static void test_types_left_unconstructed_have_zero_defaults() {
    ZERO(Elem);
    ZERO(Field);
    ZERO(SmallField<6>);
    ZERO(SmallField<8>);
    ZERO(SmallField<16>);
    ZERO(kit::HeroTail);
    ZERO(shell::Band);
    ZERO(pclink::Tracker);
    ZERO(orientation::Tracker);
    ZERO(RebootChord);
    ZERO(home::SettledLevel);
    ZERO(pd::CurrentSpikeFilter);
    ZERO(pd::HrRecovery);
    ZERO(pd::PresentRead);
    ZERO(pd::CapsAsk);
    ZERO(pd::SourceCaps);
    ZERO(power::Metrics);
    ZERO(pd::VbusPulse);
    ZERO(pd::TrackScan);
    ZERO(ctsweep::Summary);
    ZERO(charger_test::HandoverInfo);
    ZERO(charger_journal::RunMeta);
    ZERO(ctcable::Choice);
    ZERO(result_layout::LinePick);
    ZERO(report_card::ListWarn);
    ZERO(report_card::Identity);
    ZERO(std::span<std::uint8_t>);
    ZERO(trig::Release);
    ZERO(report_card::ListTag);
    ZERO(raguard::PeakWindow);
    ZERO(pdspec::Judged);
    ZERO(battery::view::Rows);
    ZERO(CardGrid);
    ZERO(CardNotes);
    ZERO(GridRowBuf);
    ZERO(charger_test::DeepChecks);
    ZERO(qrview::Look);
    ZERO(qrview::Plan);
    ZERO(report_card::Context);
    ZERO(report_card::deep::MiSection);
    ZERO(result_layout::CompactGrid);
    ZERO(result_layout::CompactLine);
    ZERO(ripple::ColSpan);
    ZERO(twin::Outcome);
    ZERO(twin::Twin);
}

int main() {
    test_types_left_unconstructed_have_zero_defaults();
    return test_report("test_bss_obj_zero");
}
