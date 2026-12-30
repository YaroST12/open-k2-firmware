// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// K2_BSS_OBJ(T, m) and the "union { T m; }" members leave T unconstructed on ARM and rely on zeroed storage, while the host
// constructs it. That is the same object only when T's default constructor writes nothing but zeros: checked here for every
// type used so. tests/test_bss_zero.py fails when a type of the sources is missing from this list.
#include <array>
#include <cstdio>
#include <cstring>
#include <new>
#include "k2/pd/apple_readout.hpp"
#include "k2/pd/diag.hpp"
#include "k2/pd/pd_engine.hpp"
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
    ZERO(RowMemo);
    ZERO(kit::HeroTail);
    ZERO(shell::Band);
    ZERO(pclink::Tracker);
    ZERO(orientation::Tracker);
    ZERO(RebootChord);
    ZERO(home::SettledLevel);
    ZERO(pd::CurrentSpikeFilter);
    ZERO(pd::HrRecovery);
    ZERO(pd::PresentRead);
    ZERO(pd::PowerCut);
    ZERO(pd::CapsAsk);
    ZERO(pd::SourceCaps);
    ZERO(power::Metrics);
    ZERO(pd::VbusPulse);
    ZERO(pd::TrackScan);
    ZERO(ctsweep::Summary);
    ZERO(charger_test::HandoverInfo);
    ZERO(charger_journal::RunMeta);
    ZERO(ctcable::Choice);
    ZERO(emlib::Entry);
    ZERO(usbcfg::LinkNote);
    ZERO(home::DigitField);
    ZERO(result_layout::CompactRow);
    ZERO(report_card::DeltaLine);
    ZERO(pd::Choice);
    ZERO(CompatSeed);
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
    ZERO(kelvin::Meter);
    ZERO(qrview::Plan);
    ZERO(report_card::Context);
    ZERO(report_card::deep::MiSection);
    ZERO(result_layout::CompactGrid);
    ZERO(result_layout::CompactLine);
    ZERO(ripple::ColSpan);
    ZERO(twin::Outcome);
    ZERO(twin::Twin);
}

// zero_all(this) in a constructor clears the whole object on ARM, the member defaults before it included: a default that is not zero
// would be lost there. The bytes as they stand at the call must therefore be zeros (or padding).
static const void* g_obj;
static unsigned char* g_copy;
static int g_calls;
static void probe(const void* obj, std::size_t size) {
    if (obj != g_obj || g_calls++) return;
    std::memcpy(g_copy, obj, size);
}
template <class T>
static void cleared(const char* name) {
    alignas(T) static unsigned char at[sizeof(T)];
    static unsigned char seen[2][sizeof(T)];
    for (int k = 0; k < 2; k++) {
        std::memset(at, k ? 0x5A : 0xA5, sizeof at);
        __asm__ volatile("" : : "r"(at) : "memory");
        g_obj = at; g_copy = seen[k]; g_calls = 0;
        g_zero_all_probe = probe;
        ::new (static_cast<void*>(at)) T();
        g_zero_all_probe = nullptr;
        CHECK_EQ(g_calls, 1);
    }
    int bad = 0;
    for (std::size_t i = 0; i < sizeof(T); i++)
        if (seen[0][i] == seen[1][i] && seen[0][i] != 0) {
            if (!bad++) std::printf("%s: byte %zu of %zu has a default that zero_all() clears\n", name, i, sizeof(T));
        }
    CHECK_EQ(bad, 0);
}
#define CLEARED(T) cleared<T>(#T)

static void test_types_cleared_at_once_have_zero_defaults() {
    CLEARED(kit::ResultGrid);
    CLEARED(pd::AppleReadout);
    CLEARED(pd::Engine);
    CLEARED(pd::diag::Session);
    CLEARED(report_card::Card);
    CHECK_EQ(pd::diag::Session().drops_quiet, true);   // what the constructors set after the clear
    const report_card::Card c;
    CHECK_EQ(c.format, report_card::kFormat);
    CHECK_EQ(c.times, 1);
    CHECK_EQ(static_cast<int>(c.level), static_cast<int>(charger_test::Level::Medium));
    CHECK_EQ(static_cast<int>(c.state), static_cast<int>(charger_test::State::Done));
    CHECK_EQ(c.spread[0][0], report_card::kSpreadNone);
    CHECK_EQ(c.spread.back().back(), report_card::kSpreadNone);
}

int main() {
    test_types_cleared_at_once_have_zero_defaults();
    test_types_left_unconstructed_have_zero_defaults();
    return test_report("test_bss_obj_zero");
}
