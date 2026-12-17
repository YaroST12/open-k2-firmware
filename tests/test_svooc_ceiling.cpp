// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger test's SuperVOOC ceiling stage, the pure part (k2/chargertest/svooc_ceiling.hpp): the 100 mA/LSB decode,
// when the ladder is judged, how the stage ended, how the result reads, and the probe responder's word sequence the stage
// relies on (the same Responder the trigger runs; the on-hardware ISR path is not under test here).
#include <array>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>

#include "k2/chargertest/svooc_ceiling.hpp"
#include "k2/core/strpack.hpp"
#include "test_util.h"

using namespace k2;
namespace sc = k2::svooc_ceiling;
using sc::End;

#define CHECK(c) CHECK_EQ(!!(c), 1)

namespace {

std::string cap_text(std::uint16_t word, End end, std::uint16_t vmax_mv = 0, std::uint16_t stop_ms = 0,
                     svooc::Abort why = svooc::Abort::None) {
    char b[56];
    sc::format_cap({word, end, vmax_mv, stop_ms, std::uint8_t(why)}, b);
    return b;
}

void test_decode_is_100ma_per_count() {
    CHECK_EQ(sc::ceiling_ma(0x000), 0u);
    CHECK_EQ(sc::ceiling_ma(0x00F), 1500u);
    CHECK_EQ(sc::ceiling_ma(0x028), 4000u);
    CHECK_EQ(sc::ceiling_ma(0x03F), 6300u);
    CHECK_EQ(sc::ceiling_ma(0x06D), 10900u);
    CHECK_EQ(sc::ceiling_ma(0x1FF), 51100u);
    CHECK_EQ(sc::ceiling_ma(0xFFFF), 51100u);   // a 9-bit word: anything above is clamped, never wraps
}

void test_ladder_judged_needs_every_rung_and_the_last_standing() {
    using Ask = svooc::Responder::Ask;
    std::array<Ask, 4> a{Ask{100, 0x00F, 6}, Ask{2000, 0x028, 6}, Ask{4000, 0x03F, 6}, Ask{6000, 0x06D, 3}};
    CHECK(!sc::ladder_judged(std::span<const Ask>(a.data(), 0)));
    CHECK(!sc::ladder_judged(std::span<const Ask>(a.data(), 3)));        // three rungs asked: the fourth is still to come
    CHECK(!sc::ladder_judged(std::span<const Ask>(a.data(), 4)));        // the last stood 3 polls only: not yet accepted
    a[3].after = svooc::kAcceptPolls;
    CHECK(sc::ladder_judged(std::span<const Ask>(a.data(), 4)));
    a[3].after = 200;
    CHECK(sc::ladder_judged(std::span<const Ask>(a.data(), 4)));
}

void test_end_of_reads_why_the_trigger_stopped() {
    sc::Live l;
    // Running: goes on until judged, or the cap plus the exit grace.
    l.running = true;
    CHECK_EQ(int(sc::end_of(l, 0)), int(End::None));
    CHECK_EQ(int(sc::end_of(l, sc::kCapMs + sc::kExitGraceMs - 1)), int(End::None));
    CHECK_EQ(int(sc::end_of(l, sc::kCapMs + sc::kExitGraceMs)), int(End::Cap));
    l.judged = true;
    CHECK_EQ(int(sc::end_of(l, 100)), int(End::Judged));
    // Not running: judged wins, then the abort says what happened.
    l = {};
    l.commands = 5; l.abort = std::uint8_t(svooc::Abort::None);
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Aborted));          // stopped without a reason but the adapter had spoken
    l.abort = std::uint8_t(svooc::Abort::TimeCap);
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Cap));
    l.abort = std::uint8_t(svooc::Abort::Stopped);
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Cancelled));
    l.abort = std::uint8_t(svooc::Abort::OffScript);
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Aborted));
    l.abort = std::uint8_t(svooc::Abort::Overvoltage);
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Aborted));
    l.abort = std::uint8_t(svooc::Abort::NoAdapter);
    l.commands = 0;
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::NoAdapter));
    l.abort = std::uint8_t(svooc::Abort::None); l.commands = 0;
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::NoAdapter));       // never a word: the wake got no answer
    l.judged = true;
    CHECK_EQ(int(sc::end_of(l, 5000)), int(End::Judged));
}

// The no-load stop: an adapter that spoke and then went quiet for kQuietMs ended the session while the trigger still listens.
void test_end_of_reads_a_quiet_adapter_as_stopped() {
    sc::Live l; l.running = true; l.commands = 9;
    l.quiet_ms = sc::kQuietMs - 1; CHECK_EQ(int(sc::end_of(l, 4000)), int(End::None));
    l.quiet_ms = sc::kQuietMs;     CHECK_EQ(int(sc::end_of(l, 4000)), int(End::Stopped));
    l.commands = 0;                CHECK_EQ(int(sc::end_of(l, 4000)), int(End::None));   // never spoke: the wakes go on
    l.commands = 9; l.judged = true; CHECK_EQ(int(sc::end_of(l, 4000)), int(End::Judged));
    CHECK_STR(sc::name(End::Stopped), "stopped");
}

void test_result_text() {
    // The ask is what the K2 claimed in the protocol, never a drawn current.
    // Units take no space (k2-micro-gui copy rule): "10.9A", "11.1V", "3.3s".
    CHECK_STR(cap_text(0x00F, End::Judged).c_str(), "1.5A claimed");
    CHECK_STR(cap_text(0x028, End::Cap).c_str(), "4.0A claimed");
    CHECK_STR(cap_text(0x03F, End::Cap).c_str(), "6.3A claimed");
    CHECK_STR(cap_text(0x06D, End::Judged).c_str(), "10.9A claimed");
    CHECK_STR(cap_text(0x1FF, End::Judged).c_str(), "51.1A claimed");
    CHECK_STR(cap_text(0, End::Refused).c_str(), "refused");
    CHECK_STR(cap_text(0, End::NoAdapter).c_str(), "no adapter");
    CHECK_STR(cap_text(0, End::Aborted).c_str(), "aborted, none claimed");
    CHECK_STR(cap_text(0, End::Judged).c_str(), "none claimed");
    CHECK_STR(cap_text(0, End::None).c_str(), "-");
    // The highest VBUS the trigger saw ("<=11.1V": VBUS stayed at or under it), tenths rounded, ahead of the claim; "stopped at"
    // the adapter's last edge after the wake.
    // The claimed power is the top VBUS x the ask, whole watts (never a drawn power): 11.12 V x 10.9 A = 121 W. It needs both
    // numbers, so no VBUS read (above) or no ask (below) leaves it out.
    CHECK_STR(cap_text(0x06D, End::Judged, 11120).c_str(), "<=11.1V, 10.9A 121W claimed");
    CHECK_STR(cap_text(0x06D, End::Stopped, 11020, 3300).c_str(), "stopped at 3.3s, <=11.0V, 10.9A 120W claimed");
    CHECK_STR(cap_text(0x028, End::Stopped, 9100, 3300).c_str(), "stopped at 3.3s, <=9.1V, 4.0A 36W claimed");
    CHECK_STR(cap_text(0x00F, End::Judged, 5000).c_str(), "<=5.0V, 1.5A 8W claimed");   // 7.5 W rounds up
    CHECK_STR(cap_text(0x06D, End::Judged, 11000).c_str(), "<=11.0V, 10.9A 120W claimed");   // 119.9 W
    CHECK_STR(cap_text(0x06D, End::Stopped, 11999, 12000).c_str(), "stopped at 12.0s, <=12.0V, 10.9A 131W claimed");   // the worst case
    CHECK_STR(cap_text(0, End::Stopped, 5270, 12500).c_str(), "stopped at 12.5s, <=5.3V, none claimed");
    CHECK_STR(cap_text(0x028, End::Stopped, 0, 3349).c_str(), "stopped at 3.3s, 4.0A claimed");
    CHECK_STR(cap_text(0, End::Refused, 5270, 3300).c_str(), "refused");   // nothing ran: no numbers
    // An abort says so, with its cause in a short word (hardware 2026-11-15 read "none claimed" for a session the K2 cut).
    CHECK_STR(cap_text(0, End::Aborted, 7983, 1305, svooc::Abort::Sink).c_str(), "aborted: sink, <=8.0V, none claimed");
    CHECK_STR(cap_text(0x028, End::Aborted, 9100, 0, svooc::Abort::Overvoltage).c_str(), "aborted: over 12V, <=9.1V, 4.0A 36W claimed");
    // The longest phrase (48 characters) still fits the 55 of the note buffer.
    CHECK_STR(cap_text(0x06D, End::Aborted, 11120, 0, svooc::Abort::OffScript).c_str(),
              "aborted: off-script, <=11.1V, 10.9A 121W claimed");
    for (unsigned a = 0; a <= unsigned(svooc::Abort::ContractChanged) + 1; ++a) {
        const char* w = sc::abort_word(std::uint8_t(a));
        CHECK(w != nullptr && k2::strpack::cells_rt(w) <= 10);   // packed: the decoded word
        CHECK_EQ(int(cap_text(0x06D, End::Aborted, 11120, 0, svooc::Abort(a)).size()) <= 55, true);
    }
    // The K2 Results row (format_row): an abort shows its cause where the watts were (user, 2026-11-30), every cause whole at
    // the widest numbers; no cause recorded keeps "aborted", no accepted ask reads "none aborted".
    {
        char r[sc::kRowChars];
        sc::format_row({0x06D, End::Stopped, 11020, 3300, 0}, r);
        CHECK_STR(r, "<=11.0V 10.9A 120W");
        sc::format_row({0x06D, End::Aborted, 11999, 12000, std::uint8_t(svooc::Abort::Storm)}, r);
        CHECK_STR(r, "<=12.0V 10.9A edge storm");
        sc::format_row({0x06D, End::Aborted, 0, 0, std::uint8_t(svooc::Abort::OffScript)}, r);
        CHECK_STR(r, "10.9A off-script");
        sc::format_row({0x1FF, End::Aborted, 36000, 0, 0}, r);
        CHECK_STR(r, "<=36.0V 51.1A 1840W aborted");   // the widest row: 27 characters
        sc::format_row({0, End::Aborted, 7983, 1305, std::uint8_t(svooc::Abort::Sink)}, r);
        CHECK_STR(r, "<=8.0V none aborted");
        sc::format_row({0, End::Judged, 7983, 0, 0}, r);
        CHECK_STR(r, "<=8.0V none");
        for (unsigned a = 1; a <= unsigned(svooc::Abort::ContractChanged); ++a) {
            char w[16];
            const std::string want = "<=36.0V 51.1A " + std::string(k2::strpack::unpack(sc::abort_word(std::uint8_t(a)), w));
            CHECK_EQ(int(sc::format_row({0x1FF, End::Aborted, 36000, 0, std::uint8_t(a)}, r)), int(want.size()));
            CHECK_STR(r, want.c_str());
        }
    }
    // The VOOC family's ident as the "VOOC id" row reads it; 0 (none heard) writes nothing.
    {
        char id[8];
        CHECK_EQ(int(sc::format_ident(0xAC, id)), 4); CHECK(std::strcmp(id, "0xAC") == 0);
        CHECK_EQ(int(sc::format_ident(0xA6, id)), 4); CHECK(std::strcmp(id, "0xA6") == 0);
        CHECK_EQ(int(sc::format_ident(0, id)), 0); CHECK(id[0] == '\0');
        char two[2];
        CHECK_EQ(int(sc::format_ident(0xA8, two)), 0);   // too short for the whole word: nothing, never a cut
    }
    // The OPPO row: the cable, the unanswered challenges, then the ceiling words when the stage ran.
    {
        char o[sc::kOppoChars];
        const sc::Outcome stopped{0x06D, End::Stopped, 11020, 3300, std::uint8_t(svooc::Abort::None)};
        CHECK_EQ(int(sc::format_oppo(3, stopped, true, o)), int(std::strlen(o)));
        CHECK_STR(o, "cable presented, auth unanswered (3), stopped at 3.3s, <=11.0V, 10.9A 120W claimed");
        sc::format_oppo(0, stopped, false, o);   // no stage: the cable and the count alone
        CHECK_STR(o, "cable presented, auth unanswered (0)");
        // no PD link (Huawei 100W USB-A, 2026-12-17): no challenge could come, the row says why instead of a count
        sc::format_oppo(0, stopped, false, o, true);
        CHECK_STR(o, "cable presented, no PD link, auth not asked");
        CHECK_EQ(int(sc::oppo_cable_code(false, 0, 0)), int(sc::kOppoNone));
        CHECK_EQ(int(sc::oppo_cable_code(true, 0, 0)), int(sc::kOppoNoPd));
        CHECK_EQ(int(sc::oppo_cable_code(true, 0, 2)), int(sc::kOppoPresented));   // a challenge seen: the count stands
        CHECK_EQ(int(sc::oppo_cable_code(true, 6, 0)), int(sc::kOppoPresented));
        // The worst case: five digits of count and the longest ceiling phrase (90 characters) fit the buffer.
        const sc::Outcome worst{0x06D, End::Aborted, 11120, 0, std::uint8_t(svooc::Abort::OffScript)};
        CHECK_EQ(int(sc::format_oppo(65535, worst, true, o)), 90);
        CHECK_STR(o, "cable presented, auth unanswered (65535), aborted: off-script, <=11.1V, 10.9A 121W claimed");
        CHECK_EQ(int(sc::format_oppo(0, worst, true, o, true)), 93);   // the no-PD-link words: 3 longer than the five-digit count, in the buffer
        CHECK_STR(o, "cable presented, no PD link, auth not asked, aborted: off-script, <=11.1V, 10.9A 121W claimed");
        for (unsigned a = 0; a <= unsigned(svooc::Abort::ContractChanged) + 1; ++a) {
            const sc::Outcome w{0x06D, End::Aborted, 11120, 0, std::uint8_t(a)};
            CHECK(sc::format_oppo(65535, w, true, o) <= 90);
        }
        char tiny[8];
        CHECK_EQ(int(sc::format_oppo(1, stopped, true, tiny)), 7);   // cut and terminated
        CHECK_EQ(int(sc::format_oppo(1, stopped, true, std::span<char>{})), 0);
    }
    // A short buffer truncates and still terminates.
    char tiny[4];
    CHECK_EQ(int(sc::format_cap({0x06D, End::Judged}, tiny)), 3);
    CHECK(std::strcmp(tiny, "10.") == 0);   // "10.9A claimed" cut to three characters
    CHECK_EQ(int(sc::format_cap({1, End::Judged}, std::span<char>{})), 0);
    CHECK(std::strlen(sc::name(sc::Mode::UsbA)) > 0);
    CHECK_EQ(int(sc::kModeCount), 3);
    CHECK_EQ(int(sc::kEndCount), 8);
}

}  // namespace

int main() {
    test_decode_is_100ma_per_count();
    test_ladder_judged_needs_every_rung_and_the_last_standing();
    test_end_of_reads_why_the_trigger_stopped();
    test_end_of_reads_a_quiet_adapter_as_stopped();
    test_result_text();
    return test_report("test_svooc_ceiling");
}
