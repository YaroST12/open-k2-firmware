// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// UFCS / VIVO request arithmetic and watchdog timing, pure.
#include "k2/fastcharge/ufcs.hpp"
#include "test_util.h"

using namespace k2;

#define CHECK(c) CHECK_EQ(!!(c), 1)

static void test_units() {
    CHECK_EQ(ufcs::mv_to_units(9000), 900);     // 10 mV per unit
    CHECK_EQ(ufcs::units_to_mv(900), 9000);
    CHECK_EQ(ufcs::ma_to_units(3000), 300);     // 10 mA per unit
    CHECK_EQ(ufcs::units_to_ma(325), 3250);
}

static void test_clamp() {
    CHECK_EQ(ufcs::clamp_request_mv(9000, 36000), 9000);
    CHECK_EQ(ufcs::clamp_request_mv(20000, 12000), 12000);   // never above the ceiling
    CHECK_EQ(ufcs::clamp_request_mv(1000, 36000), ufcs::kMinMv);
    CHECK_EQ(ufcs::clamp_request_mv(9005, 36000), 9000);     // rounds down to a 10 mV unit
    CHECK_EQ(ufcs::clamp_request_mv(9000, 0), 0);            // no ceiling: nothing may be requested
}

static void test_watchdog() {
    ufcs::Watchdog w;
    CHECK(!w.due(0));
    w.fed(1000);
    CHECK(!w.due(1999));   // the source's default watchdog is 1 s
    CHECK(w.due(2000));
    CHECK(w.due(5000));
    w.fed(5000);
    CHECK(!w.due(5100));
}

// Table 17's neighbours (reference 4.2): Source / Device / Cable / Error_Information, big-endian.
static void test_source_info() {
    ufcs::SourceInfo s;
    // sink-info period 3 x 100 ms (bits 51..48), internal 75 - 50 = 25 C, port not given (0), 9.00 V, 2.50 A
    const std::uint8_t p[] = {0x00, 0x03, 75, 0, 0x03, 0x84, 0x00, 0xFA};
    CHECK(ufcs::decode_source_info(p, s));
    CHECK_EQ(s.sink_info_ms, 300);
    CHECK_EQ(s.temp_c, 25);
    CHECK_EQ(s.port_c, ufcs::kNoTemp);
    CHECK_EQ(s.mv, 9000);
    CHECK_EQ(s.ma, 2500);
    CHECK(!ufcs::decode_source_info(std::span(p).first(7), s));
}
static void test_device_info() {
    ufcs::DeviceInfo d;
    const std::uint8_t p[] = {0x2C, 0x99, 0x00, 0x07, 0x01, 0x02, 0x03, 0x04};
    CHECK(ufcs::decode_device_info(p, d));
    CHECK_EQ(d.vid, 0x2C99);
    CHECK_EQ(d.id, 0x0007);
    CHECK_EQ(d.hw, 0x0102);
    CHECK_EQ(d.sw, 0x0304);
    CHECK(!ufcs::decode_device_info(std::span(p).first(4), d));
}
static void test_cable_info() {
    ufcs::CableInfo c;
    const std::uint8_t p[] = {0x12, 0x34, 0x00, 0x01, 0x00, 0xC8, 0x07, 0xD0, 0x01, 0xF4};   // 2024: 200 mohm, 20 V, 5 A
    CHECK(ufcs::decode_cable_info(p, c));
    CHECK_EQ(c.vid, 0x1234);
    CHECK_EQ(c.id, 1);
    CHECK_EQ(c.mohm, 200);
    CHECK_EQ(c.mv, 20000);
    CHECK_EQ(c.ma, 5000);
    const std::uint8_t old[] = {0, 0, 0, 0, 0x00, 0x96, 20, 5};   // 2022: 8 bytes, 1 V and 1 A units
    CHECK(ufcs::decode_cable_info(old, c));
    CHECK_EQ(c.vid, 0);
    CHECK_EQ(c.mohm, 150);
    CHECK_EQ(c.mv, 20000);
    CHECK_EQ(c.ma, 5000);
    CHECK(!ufcs::decode_cable_info(std::span(p).first(9), c));
}
static void test_error_info() {
    std::uint32_t bits = 0;
    const std::uint8_t p[] = {0x00, 0x00, 0x01, 0x40};
    CHECK(ufcs::decode_error_info(p, bits));
    CHECK_EQ(bits, 0x140u);
    CHECK(!ufcs::decode_error_info(std::span(p).first(2), bits));
}

static void test_ask_order() {
    ufcs::Answers q;
    CHECK_EQ(ufcs::next_ask(q, ufcs::kAsksInfo), ufcs::kAskSource);
    q.state[ufcs::kAskSource] = ufcs::Answer::Pending;
    q.state[ufcs::kAskDevice] = ufcs::Answer::Refused;
    CHECK_EQ(ufcs::next_ask(q, ufcs::kAsksInfo), ufcs::kAskCable);
    for (auto& s : q.state) s = ufcs::Answer::Silent;
    CHECK_EQ(ufcs::next_ask(q, ufcs::kAsksInfo), -1);
    ufcs::Answers r;                                             // the extra ones only when asked for, behind the four
    for (int i = 0; i < ufcs::kAsksInfo; i++) r.state[std::size_t(i)] = ufcs::Answer::Refused;
    CHECK_EQ(ufcs::next_ask(r, ufcs::kAsksInfo), -1);
    CHECK_EQ(ufcs::next_ask(ufcs::Answers{}, 0), -1);
    CHECK_EQ(ufcs::next_ask(r, ufcs::kAsks), ufcs::kAskWatchdog);
}
// The reply of the shell's read: the last session's answers, or only that they were another charger's.
static void test_info_reply() {
    ufcs::Answers q;
    q.state[0] = ufcs::Answer::Answered;
    q.raw[5] = 77;
    std::array<std::uint8_t, 60> b{};
    b.fill(0xEE);
    CHECK_EQ(ufcs::info_reply(b, &q, true), 1 + sizeof q);
    CHECK(b[0] == 1 && b[1] == 2 && b[1 + 18 + 5] == 77);
    CHECK_EQ(ufcs::info_reply(b, &q, false), 1 + sizeof q);
    CHECK(b[0] == 0 && b[1] == 2);
    CHECK_EQ(ufcs::info_reply(b, nullptr, false), 1 + sizeof q);
    CHECK_EQ(int(b[0]), 2);
    CHECK(std::all_of(b.begin() + 1, b.begin() + 1 + sizeof q, [](std::uint8_t v) { return v == 0; }) && b[1 + sizeof q] == 0xEE);
}
static void test_ask_data() {
    std::array<std::uint8_t, ufcs::kAskDataMax> a{}, b{};
    CHECK_EQ(ufcs::ask_data(ufcs::kAskWatchdog, 5, a), 2u);
    CHECK_EQ(a[0] << 8 | a[1], 1000);                            // never shorter than the default
    CHECK_EQ(ufcs::ask_data(ufcs::kAskVerify, 5, b), 17u);
    a = {};
    CHECK_EQ(ufcs::ask_data(ufcs::kAskVerify, 6, a), 17u);
    CHECK_EQ(a[0], 0); CHECK_EQ(b[0], 0);
    CHECK(a != b);                                               // another seed, another value
}
static void test_ask_matching() {
    ufcs::Answers q;
    CHECK_EQ(ufcs::ask_of_reply(q, ufcs::kDataSourceInfo), -1);   // not asked: not ours
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 0, ufcs::kCtlGetSourceInfo, 2}), -1);
    q.state[ufcs::kAskSource] = ufcs::Answer::Pending;
    q.state[ufcs::kAskError] = ufcs::Answer::Silent;              // a late answer still counts
    CHECK_EQ(ufcs::ask_of_reply(q, ufcs::kDataSourceInfo), ufcs::kAskSource);
    CHECK_EQ(ufcs::ask_of_reply(q, ufcs::kDataErrorInfo), ufcs::kAskError);
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 0, ufcs::kCtlGetSourceInfo, 2}), ufcs::kAskSource);
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 1, ufcs::kDataRequest, 4}), -1);   // a Request's refusal is never a question's
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 0, ufcs::kCtlGetOutputCap, 2}), -1);
    q.state[ufcs::kAskWatchdog] = q.state[ufcs::kAskVerify] = ufcs::Answer::Pending;
    CHECK_EQ(ufcs::ask_of_reply(q, 0), -1);                      // a Config_Watchdog has no data answer
    CHECK_EQ(ufcs::ask_of_reply(q, ufcs::kDataVerifyResponse), ufcs::kAskVerify);
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 1, ufcs::kDataConfigWatchdog, 2}), ufcs::kAskWatchdog);
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 1, ufcs::kDataVerifyRequest, 2}), ufcs::kAskVerify);
    CHECK_EQ(ufcs::ask_of_refusal(q, {0, 0, ufcs::kCtlGetDeviceInfo, 2}), -1);   // the same number as a control message: another one
}
static void test_record() {
    ufcs::Answers q;
    const std::uint8_t cable[] = {0x12, 0x34, 0x00, 0x01, 0x00, 0xC8, 0x07, 0xD0, 0x01, 0xF4, 0xEE, 0xEE};
    ufcs::record(q, ufcs::kAskCable, ufcs::Answer::Answered, 0, cable);   // longer than the layout: cut to the slot
    CHECK(q.state[ufcs::kAskCable] == ufcs::Answer::Answered);
    CHECK_EQ(q.payload(ufcs::kAskCable).size(), 10u);
    CHECK_EQ(q.payload(ufcs::kAskCable)[9], 0xF4);
    ufcs::record(q, ufcs::kAskError, ufcs::Answer::Refused, ufcs::kRefuseUnsupported, {});
    CHECK_EQ(q.reason[ufcs::kAskError], ufcs::kRefuseUnsupported);
    CHECK_EQ(q.payload(ufcs::kAskError).size(), 0u);
    static_assert(sizeof(ufcs::Answers) == 48);   // the shell readout's wire form
}

int main() {
    test_units();
    test_info_reply();
    test_clamp();
    test_watchdog();
    test_source_info();
    test_device_info();
    test_cable_info();
    test_error_info();
    test_ask_order();
    test_ask_data();
    test_ask_matching();
    test_record();
    return test_report("test_ufcs");
}
