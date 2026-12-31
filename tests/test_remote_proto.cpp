// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the remote-control framing and dispatcher (bytes in, bytes out, fake backend).
// Expected bytes are written out literally from the layout in remote_proto.hpp.
#include "test_util.h"
#include "k2/core/remote_proto.hpp"
#include "k2/core/remote.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/chargertest/report_card_remote.hpp"
#include <initializer_list>
#include <array>
#include <cstdio>
#include <string_view>
#include <vector>

using namespace k2::remote;

// The dispatcher refuses a Cards GET past kCardsChunks: it must be exactly the chunks of one card payload (a card that grows
// needs this bumped, or its last chunk is refused on the wire and `k2_remote cards show` reads a short card).
static_assert(kCardsChunks == k2::report_card::remote::kChunks);

#include "fake_remote_backend.hpp"
namespace setwire = k2::setwire;

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using Frame = std::array<uint8_t, kFrameSize>;

static std::vector<uint8_t> request(uint8_t cmd, uint8_t seq, std::initializer_list<uint8_t> payload) {
    std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
    v.insert(v.end(), payload);
    v.resize(kFrameSize, 0);
    return v;
}

// Runs one request; returns whether a response was produced.
template <class B>
static bool run(B &b, const std::vector<uint8_t> &req, Frame &rsp) {
    rsp.fill(0xEE);
    return handle_request(req, b, rsp);
}

static void check_header(const Frame &r, uint8_t cmd, uint8_t seq, Status st, uint8_t len) {
    CHECK_EQ(r[0], 0xA6);
    CHECK_EQ(r[1], 0x4B);
    CHECK_EQ(r[2], cmd);
    CHECK_EQ(r[3], seq);
    CHECK_EQ(r[4], static_cast<uint8_t>(st));
    CHECK_EQ(r[5], len);
    for (size_t i = kRspHeader + len; i < kFrameSize; i++) CHECK_EQ(r[i], 0);   // zero padded
}

static void check_bytes(const Frame &r, size_t offset, std::initializer_list<uint8_t> want) {
    size_t i = offset;
    for (uint8_t w : want) CHECK_EQ(r[i++], w);
}

static void test_parse_valid() {
    auto req = request(0x02, 7, {2, 100, 0});
    ParseResult p = parse_request(req);
    CHECK_EQ(static_cast<int>(p.error), static_cast<int>(ParseError::None));
    CHECK_EQ(p.header_valid, 1);
    CHECK_EQ(p.cmd, 2);
    CHECK_EQ(p.seq, 7);
    CHECK_EQ(p.payload.size(), 3);
    CHECK_EQ(p.payload[0], 2);
    CHECK_EQ(p.payload[1], 100);
}

static void test_parse_bad_magic_and_short() {
    auto bad = request(0x01, 1, {});
    bad[0] = 0xFF; bad[1] = 0x55;                       // a bootloader frame
    CHECK_EQ(static_cast<int>(parse_request(bad).error), static_cast<int>(ParseError::BadMagic));
    CHECK_EQ(parse_request(bad).header_valid, 0);

    auto text = std::vector<uint8_t>{'[', 'S', 'Y', 'S', ']', ' ', 'h', 'i'};   // a log line echoed back
    CHECK_EQ(static_cast<int>(parse_request(text).error), static_cast<int>(ParseError::BadMagic));

    std::vector<uint8_t> tiny = {kReqMagic0, kReqMagic1, 0x01};
    CHECK_EQ(static_cast<int>(parse_request(tiny).error), static_cast<int>(ParseError::TooShort));
    CHECK_EQ(static_cast<int>(parse_request({}).error), static_cast<int>(ParseError::TooShort));

    Fake f; Frame r;
    CHECK_EQ(run(f, bad, r), 0);                         // no answer to something that is not ours
    CHECK_EQ(run(f, tiny, r), 0);
    CHECK_EQ(f.calls, 0);
}

static void test_truncated() {
    auto req = request(0x02, 9, {2, 100, 0});
    req.resize(kReqHeader + 2);                          // header says 3 payload bytes, only 2 arrived
    ParseResult p = parse_request(req);
    CHECK_EQ(static_cast<int>(p.error), static_cast<int>(ParseError::Truncated));
    CHECK_EQ(p.header_valid, 1);
    Fake f; Frame r;
    CHECK_EQ(run(f, req, r), 1);
    check_header(r, 0x02, 9, Status::BadLength, 0);
    CHECK_EQ(f.calls, 0);
}

static void test_oversize() {
    auto req = request(0x01, 3, {});
    req[4] = 60;                                         // 59 is the most a 64-byte report can carry
    CHECK_EQ(static_cast<int>(parse_request(req).error), static_cast<int>(ParseError::Oversize));
    Fake f; Frame r;
    CHECK_EQ(run(f, req, r), 1);
    check_header(r, 0x01, 3, Status::BadLength, 0);
    CHECK_EQ(f.calls, 0);

    req[4] = 59;                                         // exactly full is fine at parser level
    CHECK_EQ(static_cast<int>(parse_request(req).error), static_cast<int>(ParseError::None));
    CHECK_EQ(parse_request(req).payload.size(), 59);
}

static void test_unknown_command() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x7F, 42, {1, 2}), r), 1);
    check_header(r, 0x7F, 42, Status::UnknownCmd, 0);
    CHECK_EQ(run(f, request(0x00, 1, {}), r), 1);
    check_header(r, 0x00, 1, Status::UnknownCmd, 0);
    CHECK_EQ(f.calls, 0);
}

static void test_seq_echo() {
    Fake f; Frame r;
    for (int seq : {0, 1, 127, 128, 254, 255}) {
        CHECK_EQ(run(f, request(0x01, static_cast<uint8_t>(seq), {}), r), 1);
        CHECK_EQ(r[3], seq);
    }
}

static void test_ping() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x01, 5, {}), r), 1);
    check_header(r, 0x01, 5, Status::Ok, 32);
    check_bytes(r, kRspHeader, {1,  0x04, 0x03, 0x02, 0x01,
                                'a', 'b', 'c', '1', '2', '3', '4', 0, 0, 0, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                '1', '.', '0'});
    CHECK_EQ(run(f, request(0x01, 5, {1}), r), 1);      // PING part 1: hardware facts, then the serial (older clients read 4)
    check_header(r, 0x01, 5, Status::Ok, 8);
    check_bytes(r, kRspHeader, {0x11, 2, 3, 1,  0x38, 0x31, 0xD1, 0x4E});
    CHECK_EQ(run(f, request(0x01, 5, {2}), r), 1);
    check_header(r, 0x01, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x01, 5, {1, 0}), r), 1);
    check_header(r, 0x01, 5, Status::BadLength, 0);
}

static void test_ping_long_git_string() {
    // "git describe --always --dirty" with a tag-less tree: 7-char hash + "-dirty" = 13, must not be cut.
    std::array<uint8_t, 64> buf{};
    PingInfo p{1, "cef22c4-dirty", "1.0"};
    size_t n = encode_ping(buf, p);
    CHECK_EQ(n, size_t(1 + 4 + kPingGitLen + 3));
    CHECK_EQ(std::string_view(reinterpret_cast<const char *>(&buf[5]), 13) == "cef22c4-dirty", true);
}

static void test_ping_full_version_string() {
    // The version is one string `<major>.<minor>.<patch>-<iteration>-<hash>[-dirty]`; git stays the raw describe.
    std::array<uint8_t, 64> buf{};
    const std::string_view ver = "1.0.0-435-26b245ac-dirty";           // 24 characters
    const std::string_view git = "v1.0-435-g26b245ac-dirty";           // 24 characters: exactly kPingGitLen
    PingInfo p{1, git, ver};
    const size_t n = encode_ping(buf, p);
    CHECK_EQ(n, size_t(1 + 4 + kPingGitLen + ver.size()));
    CHECK_EQ(std::string_view(reinterpret_cast<const char *>(&buf[5]), git.size()) == git, true);
    CHECK_EQ(std::string_view(reinterpret_cast<const char *>(&buf[5 + kPingGitLen]), ver.size()) == ver, true);
    // 29 characters is the most the 58-byte response payload holds after proto, uptime and git (version.cpp
    // static_asserts the build's string to that).
    CHECK_EQ(1 + 4 + kPingGitLen + 29, kMaxRspPayload);
}

static void test_button() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x02, 1, {2, 100, 0}), r), 1);
    check_header(r, 0x02, 1, Status::Ok, 3);
    check_bytes(r, kRspHeader, {2, 100, 0});
    CHECK_EQ(f.last_btn, 2);
    CHECK_EQ(f.last_ms, 100);

    f = Fake{};
    CHECK_EQ(run(f, request(0x02, 2, {3, 0xB8, 0x0B}), r), 1);   // 3000 ms, little endian
    CHECK_EQ(f.last_ms, 3000);

    CHECK_EQ(run(f, request(0x02, 3, {4, 100, 0}), r), 1);       // no such button
    check_header(r, 0x02, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x02, 4, {0, 29, 0}), r), 1);        // below the debounce margin
    check_header(r, 0x02, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x02, 5, {0, 0x11, 0x27}), r), 1);   // 10001 ms
    check_header(r, 0x02, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x02, 6, {0, 100}), r), 1);          // payload too short
    check_header(r, 0x02, 6, Status::BadLength, 0);
    CHECK_EQ(f.last_ms, 3000);                                   // none of the rejects reached the backend

    f.press_status = Status::Busy;
    CHECK_EQ(run(f, request(0x02, 7, {1, 100, 0}), r), 1);
    check_header(r, 0x02, 7, Status::Busy, 0);
}

// The shell-drive hook (PC-link hourglass): control commands raise it, reads and an unknown id do not.
struct ShellFake : Fake {
    int seen = 0, port_cmds = 0;
    void shell_control_seen() { seen++; }
    void port_command() { port_cmds++; }
};

static void test_shell_control_hook() {
    ShellFake f; Frame r;
    run(f, request(0x01, 1, {}), r);                  // ping
    run(f, request(0x03, 2, {}), r);                  // state
    CHECK_EQ(f.seen, 0);
    run(f, request(0x02, 3, {2, 100, 0}), r);         // button press
    CHECK_EQ(f.seen, 1);
    run(f, request(0x03, 4, {}), r);
    CHECK_EQ(f.seen, 1);
    run(f, request(0x02, 5, {1, 100, 0}), r);
    CHECK_EQ(f.seen, 2);
    // the same commands are "another command" to a kept `pd attach` level; the host's own lease length is not
    CHECK_EQ(f.port_cmds, 2);
    run(f, request(static_cast<uint8_t>(k2::remote::Cmd::Lease), 6, {1, 60, 0}), r);
    CHECK_EQ(f.seen, 3);
    CHECK_EQ(f.port_cmds, 2);
}

static void test_state() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x03, 8, {}), r), 1);
    check_header(r, 0x03, 8, Status::Ok, 57);
    check_bytes(r, kRspHeader, {1, 2, 2, 4, 1, 3, 1, 1,
                                0x20, 0x4E, 0x00, 0x00,          // 20000 mV
                                0x24, 0xFA, 0xFF, 0xFF,          // -1500 mA
                                0x45, 0x23, 0x01, 0x00,          // 74565 mW
                                0x07, 0x00, 0x00, 0x00,          // 7 mWh
                                0x23, 0x01, 0x56, 0x04,          // D+ 0x0123, D- 0x0456
                                0x89, 0x07, 0xBC, 0x0A,          // CC1 0x0789, CC2 0x0ABC
                                0x45, 0x23,                      // aux 0x2345
                                0xE7, 0xFF,                      // -25 deci-degrees
                                6, 11,                           // verdict 6, flags (reading, NTC, MCU valid)
                                0x73, 0x01,                      // MCU 371 deci-degrees
                                0x05,                            // link: stale | inline
                                83, 0, 0, 0,                     // unplugged 83 s ago
                                0x02, 0x01, 0, 0,                // cable scanned 258 s ago
                                0x00, 0x00, 0x00, 0x0C,          // boot reset flags: POR | PIN (CTRLSTS bits 27, 26)
                                0x05,                            // inline cause: far rd
                                1, 3, 7});                       // survey running, 3 of 7 read
    CHECK(57 <= k2::remote::kMaxRspPayload);
}

// GET_STATE parts: an empty request (or part 0) is the base reply above; part 1 is the session block, the chrome the
// screens show as data. An old firmware answered BadLength to any payload, which the host tool reads as "no parts here".
static void test_state_session_part() {
    Fake f; Frame r;
    f.sess.mah = 0x0102; f.sess.elapsed_s = 0x0304;
    f.sess.proto_kind = 1; f.sess.limit_ma = 5000; f.sess.max_mv = 20000; f.sess.typec_ma = 3000;
    f.sess.busy = 4; f.sess.fc_release = 1; f.sess.topology = 3; f.sess.wait_kind = 2; f.sess.pd_none_why = 1;
    f.sess.open_cc_mv = 2900; f.sess.depth = 2; f.sess.stack = {10, 1, 0xFF};
    f.sess.sub = 0x05; f.sess.sel = 3; f.sess.count = 7; f.sess.home_window = 2; f.sess.flags = 0x14; f.sess.pc_link = 3; f.sess.ring_target = 4;
    CHECK_EQ(run(f, request(0x03, 40, {1}), r), 1);
    check_header(r, 0x03, 40, Status::Ok, kSessionLen);
    check_bytes(r, kRspHeader, {0x02, 0x01, 0, 0,           // 258 mAh
                                0x04, 0x03, 0, 0,           // 772 s
                                1, 0x88, 0x13, 0x20, 0x4E, 0xB8, 0x0B,   // proto kind, limit 5000 mA, max 20000 mV, Type-C 3000 mA
                                4, 1, 3, 2, 1,              // busy, fc_release, topology, wait_kind, pd_none_why
                                0x54, 0x0B,                 // open CC 2900 mV
                                2, 10, 1, 0xFF,             // depth and the menu stack
                                0x05, 3, 7, 2, 0x14,        // sub, sel, count, home window, flags
                                3, 4});                     // PC link: shell; the ring overlay aims at Link
    CHECK_EQ(run(f, request(0x03, 41, {0}), r), 1);          // part 0 = the base reply
    check_header(r, 0x03, 41, Status::Ok, 57);
    CHECK_EQ(run(f, request(0x03, 42, {9}), r), 1);          // an unknown part
    check_header(r, 0x03, 42, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x03, 43, {1, 1}), r), 1);       // more than the part byte
    check_header(r, 0x03, 43, Status::BadLength, 0);
}

static void test_state_diag_part() {
    Fake f; Frame r;
    f.dg.fusb_id = 0x91; f.dg.pd_rx = 0x01020304; f.dg.usb_resets = 5; f.dg.usb_isrs = 0x0A0B0C0D;
    f.dg.log_sent = 300; f.dg.log_dropped = 2; f.dg.poll_gap_max_ms = 17; f.dg.usb_configured = 1;
    f.dg.loop = kLoopCertain | kLoopHost; f.dg.loop_events = 0x0102;
    f.dg.collisions = 3; f.dg.alerts = 0x0201; f.dg.rx_full = 1; f.dg.retry_fail = 7; f.dg.tx_timeout = 9;
    f.dg.vconn_ocp = 1; f.dg.vconn_ovrtemp = 0; f.dg.vconn_fault = 1; f.dg.cable_fault = 2; f.dg.i2c_nacks = 4; f.dg.i2c_stretch = 0x0105;
    f.dg.i2c_speed = 2; f.dg.i2c_nack_fail = 0x0203; f.dg.i2c_ina_nacks = 0x0405;
    CHECK_EQ(run(f, request(0x03, 50, {2}), r), 1);
    check_header(r, 0x03, 50, Status::Ok, kDiagLen);
    check_bytes(r, kRspHeader, {0x91,                          // FUSB302 device id
                                0x04, 0x03, 0x02, 0x01,        // PD messages received
                                5, 0, 0, 0,                    // USB resets
                                0x0D, 0x0C, 0x0B, 0x0A,        // USB interrupts
                                0x2C, 0x01, 0, 0,              // log reports sent (300)
                                2, 0, 0, 0,                    // log reports dropped
                                17, 0, 0, 0,                   // longest main-loop gap, ms
                                1,                             // USB configured
                                0x09,                          // loop: certain lock (1), USB host active (bit 3)
                                0x02, 0x01,                    // loop locks since boot
                                3, 0, 0x01, 0x02, 1, 0,        // FUSB302: collisions, alerts, RX FIFO full
                                7, 0, 9, 0,                    // RETRYFAIL, TX timeouts
                                1, 0, 1, 2,                    // VCONN trips (OCP, overtemp), last trip, last cable read's
                                4, 0, 0x05, 0x01,              // FUSB bus NACKs, clock-stretch timeouts
                                2,                             // FUSB bus timing: slow (the boot check failed)
                                0x03, 0x02,                    // FUSB bus NACKs whose retry failed too
                                0x05, 0x04});                  // INA bus NACKs
    CHECK_EQ(kDiagLen, 52);
    CHECK_EQ(kLoopSuspected, 2); CHECK_EQ(kLoopReasonMask, 3); CHECK_EQ(kLoopHost, 8);
}

static void test_state_keys_part() {
    Fake f; Frame r;
    auto set = [&](int i, std::string_view s, std::string_view l) {
        std::copy(s.begin(), s.end(), f.ky.k[i].shrt); std::copy(l.begin(), l.end(), f.ky.k[i].lng);
    };
    set(0, "Back", ""); set(1, "-", "Prev"); set(2, "Rescan", "Charger"); set(3, "+", "Next");
    f.ky.flags = 0x12;                                          // [-] dim, strip covered
    CHECK_EQ(run(f, request(0x03, 60, {3}), r), 1);
    check_header(r, 0x03, 60, Status::Ok, kKeysLen);
    check_bytes(r, kRspHeader, {0x12,                           // bit i = button i dim, bit 4 strip hidden
                                'B', 'a', 'c', 'k', 0, 0, 0,   0, 0, 0, 0, 0, 0, 0,
                                '-', 0, 0, 0, 0, 0, 0,         'P', 'r', 'e', 'v', 0, 0, 0,
                                'R', 'e', 's', 'c', 'a', 'n', 0, 'C', 'h', 'a', 'r', 'g', 'e', 'r',
                                '+', 0, 0, 0, 0, 0, 0,         'N', 'e', 'x', 't', 0, 0, 0});
    CHECK_EQ(kKeysLen, 57);
    CHECK_EQ(kKeysLen <= kMaxRspPayload, 1);
    CHECK_EQ(run(f, request(0x03, 61, {4}), r), 1);
    check_header(r, 0x03, 61, Status::Ok, kCalibrationLen);
}

static void test_state_calibration_part() {
    Fake f;
    f.cal = {CalibrationStatus::Corrupt, -1'024'000, -305, -307'550};
    std::array<uint8_t, kFrameSize> r{};
    CHECK_EQ(run(f, request(0x03, 62, {4}), r), 1);
    check_header(r, 0x03, 62, Status::Ok, kCalibrationLen);
    check_bytes(r, kRspHeader, {2,
                                0x00, 0x60, 0xF0, 0xFF,
                                0xCF, 0xFE, 0xFF, 0xFF,
                                0xA2, 0x4E, 0xFB, 0xFF});
    CHECK_EQ(run(f, request(0x03, 63, {5}), r), 1);
    check_header(r, 0x03, 63, Status::BadArg, 0);
}

static void test_adc_raw() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x21, 4, {}), r), 1);
    check_header(r, 0x21, 4, Status::Ok, 35);
    CHECK_EQ(r[6], 1);
    CHECK_EQ(r[7], 0x00); CHECK_EQ(r[8], 0x01);                   // all[0] = 0x0100
    CHECK_EQ(r[7 + 18], 0x09); CHECK_EQ(r[8 + 18], 0x01);         // all[9] = 0x0109
    CHECK_EQ(r[27], 0x00); CHECK_EQ(r[28], 0x02);                 // scan[0] = 0x0200
    CHECK_EQ(r[39], 0x06); CHECK_EQ(r[40], 0x02);                 // scan[6] = 0x0206
    CHECK_EQ(run(f, request(0x21, 5, {1}), r), 1);
    check_header(r, 0x21, 5, Status::BadLength, 0);
}

static void test_lab() {
    Fake f;
    Frame r;
    { const auto q = request(0x51, 1, {0, 30, 100, 0, 1}); CHECK_EQ(run(f, q, r), 1); }        // duty 30, 100 ms, confirmed
    check_header(r, 0x51, 1, Status::Ok, 17);
    CHECK_EQ(f.lab_duty, 30);
    CHECK_EQ(f.lab_ms, 100);
    f.lab_duty = 0;
    { const auto q = request(0x51, 2, {0, 30, 100, 0, 0}); CHECK_EQ(run(f, q, r), 1); }        // not confirmed
    check_header(r, 0x51, 2, Status::NeedConfirm, 0);
    CHECK_EQ(f.lab_duty, 0);
    { const auto q = request(0x51, 3, {0, 30, 100}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 3, Status::BadLength, 0);
    { const auto q = request(0x51, 4, {9, 30, 100, 0, 1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 4, Status::BadArg, 0);
    // sniff: arm answers state, reason, flags, edges (LE)
    { const auto q = request(0x51, 5, {1, 1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 5, Status::Ok, 5);
    check_bytes(r, kRspHeader, {2, 3, 2, 0x23, 0x01});
    CHECK_EQ(f.sniff_sub, 1);
    { const auto q = request(0x51, 6, {1, 3}); CHECK_EQ(run(f, q, r), 1); }                  // selftest needs confirm
    check_header(r, 0x51, 6, Status::NeedConfirm, 0);
    { const auto q = request(0x51, 7, {1, 3, 1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 7, Status::Ok, 5);
    CHECK_EQ(f.sniff_sub, 3);
    { const auto q = request(0x51, 8, {1, 4}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 8, Status::BadArg, 0);
    { const auto q = request(0x51, 9, {1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 9, Status::BadLength, 0);
    // A refused arm says why in one byte: the shared RAM held by the USB drive is not "busy".
    f.sniff_status = static_cast<uint8_t>(Status::Busy);
    f.sniff_refusal = static_cast<uint8_t>(SniffRefusal::NoRam);
    { const auto q = request(0x51, 10, {1, 1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 10, Status::Busy, 1);
    check_bytes(r, kRspHeader, {2});
    f.sniff_refusal = static_cast<uint8_t>(SniffRefusal::Ports);
    { const auto q = request(0x51, 11, {1, 1}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 11, Status::Busy, 1);
    check_bytes(r, kRspHeader, {1});
}

// Lab listen attach: [2, sub] stop 0 / status 2, [2, 1, secs, port] start (detach first), [2, 1, secs, port, flags] with flags bit 0 =
// no detach. Reply state (0 idle, 1 listening, 2 dropping Rd), end, secs, left_s, frames (LE), port.
// Lab op 3: the Legacy timing knobs of the charger test, read and set over the wire; the defaults are the constants.
static void test_lab_tune() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    ct::legacy_tune_reset();
    { const auto q = request(0x51, 1, {3, 0}); CHECK_EQ(run(f, q, r), 1); }                       // read quiet_ms: the default is 0
    check_header(r, 0x51, 1, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});
    { const auto q = request(0x51, 2, {3, 0, 0xC4, 0x09, 0, 0}); CHECK_EQ(run(f, q, r), 1); }     // quiet_ms = 2500 = 0x09C4
    check_header(r, 0x51, 2, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0xC4, 0x09, 0, 0});
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::QuietMs), 2500u);
    { const auto q = request(0x51, 3, {3, 3, 0x2C, 0x01, 0, 0}); CHECK_EQ(run(f, q, r), 1); }     // gap_ms = 300
    check_header(r, 0x51, 3, Status::Ok, 5);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::GapMs), 300u);
    { const auto q = request(0x51, 4, {3, uint8_t(ct::LegacyKnob::Count)}); CHECK_EQ(run(f, q, r), 1); }   // unknown knob
    check_header(r, 0x51, 4, Status::BadArg, 0);
    { const auto q = request(0x51, 14, {3, 7}); CHECK_EQ(run(f, q, r), 1); }                      // sweep_early: on by default
    check_header(r, 0x51, 14, Status::Ok, 5);
    check_bytes(r, kRspHeader, {7, 1, 0, 0, 0});
    { const auto q = request(0x51, 11, {3, 6}); CHECK_EQ(run(f, q, r), 1); }                      // accp_exit: the timeout exit is on by default
    check_header(r, 0x51, 11, Status::Ok, 5);
    check_bytes(r, kRspHeader, {6, 1, 0, 0, 0});
    { const auto q = request(0x51, 12, {3, 6, 2, 0, 0, 0}); CHECK_EQ(run(f, q, r), 1); }          // 0 or 1 only
    check_header(r, 0x51, 12, Status::BadArg, 0);
    { const auto q = request(0x51, 13, {3, 6, 0, 0, 0, 0}); CHECK_EQ(run(f, q, r), 1); }          // 0 = the 0 V reset
    check_header(r, 0x51, 13, Status::Ok, 5);
    CHECK_EQ(k2::fc::accp_exit_mode(), 0u);
    { const auto q = request(0x51, 9, {3, 5}); CHECK_EQ(run(f, q, r), 1); }                       // chain level: on by default
    check_header(r, 0x51, 9, Status::Ok, 5);
    check_bytes(r, kRspHeader, {5, 2, 0, 0, 0});   // the reply starts with the knob id
    { const auto q = request(0x51, 10, {3, 5, 3, 0, 0, 0}); CHECK_EQ(run(f, q, r), 1); }          // a level above the known ones
    check_header(r, 0x51, 10, Status::BadArg, 0);
    { const auto q = request(0x51, 5, {3, 1, 0x60, 0xEA, 0, 0}); CHECK_EQ(run(f, q, r), 1); }     // 60000 ms is the cap
    check_header(r, 0x51, 5, Status::Ok, 5);
    { const auto q = request(0x51, 6, {3, 1, 0x61, 0xEA, 0, 0}); CHECK_EQ(run(f, q, r), 1); }     // 60001 is over it
    check_header(r, 0x51, 6, Status::BadArg, 0);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::SteadyMs), 60000u);                                   // the refused set changed nothing
    { const auto q = request(0x51, 7, {3, 4, 100, 0, 0, 0}); CHECK_EQ(run(f, q, r), 1); }         // a Hold under the capture floor
    check_header(r, 0x51, 7, Status::BadArg, 0);
    { const auto q = request(0x51, 8, {3, 0, 1}); CHECK_EQ(run(f, q, r), 1); }                    // a value is 4 bytes
    check_header(r, 0x51, 8, Status::BadLength, 0);
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::QuietMs), 0u);   // the default: start inside the source's announcement
}

static void test_lab_listen() {
    Fake f; Frame r;
    { const auto q = request(0x51, 1, {2, 1, 10, 2}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 1, Status::Ok, 7);
    check_bytes(r, kRspHeader, {1, 2, 10, 7, 0x02, 0x01, 2});
    CHECK_EQ(f.listen_sub, 1); CHECK_EQ(f.listen_secs, 10); CHECK_EQ(f.listen_port, 2); CHECK_EQ(f.listen_flags, 0);   // the default detaches
    { const auto q = request(0x51, 11, {2, 1, 5, 1, 1}); CHECK_EQ(run(f, q, r), 1); }         // flags: no detach
    check_header(r, 0x51, 11, Status::Ok, 7);
    CHECK_EQ(f.listen_secs, 5); CHECK_EQ(f.listen_port, 1); CHECK_EQ(f.listen_flags, 1);
    { const auto q = request(0x51, 12, {2, 1, 5, 1, 0}); CHECK_EQ(run(f, q, r), 1); }         // an explicit 0 is the default
    check_header(r, 0x51, 12, Status::Ok, 7);
    CHECK_EQ(f.listen_flags, 0);
    f.listen_state = 2;                                                                        // the backend is still dropping Rd
    { const auto q = request(0x51, 13, {2, 2}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 13, Status::Ok, 7);
    CHECK_EQ(int(r[kRspHeader]), 2);
    f.listen_state = 1;
    { const auto q = request(0x51, 2, {2, 2}); CHECK_EQ(run(f, q, r), 1); }                   // status: no start arguments reach the backend
    check_header(r, 0x51, 2, Status::Ok, 7);
    CHECK_EQ(f.listen_sub, 2); CHECK_EQ(f.listen_secs, 0); CHECK_EQ(f.listen_port, 0);
    { const auto q = request(0x51, 3, {2, 0}); CHECK_EQ(run(f, q, r), 1); }                   // stop
    check_header(r, 0x51, 3, Status::Ok, 7);
    CHECK_EQ(f.listen_sub, 0);
    f.listen_sub = 0xFF;
    { const auto q = request(0x51, 4, {2, 1, 31, 0}); CHECK_EQ(run(f, q, r), 1); }            // over the 30 s cap
    check_header(r, 0x51, 4, Status::BadArg, 0);
    { const auto q = request(0x51, 5, {2, 1, 10, 3}); CHECK_EQ(run(f, q, r), 1); }            // unknown port label
    check_header(r, 0x51, 5, Status::BadArg, 0);
    { const auto q = request(0x51, 6, {2, 3}); CHECK_EQ(run(f, q, r), 1); }                   // unknown sub-op
    check_header(r, 0x51, 6, Status::BadArg, 0);
    { const auto q = request(0x51, 7, {2, 1, 10}); CHECK_EQ(run(f, q, r), 1); }               // start needs secs and port
    check_header(r, 0x51, 7, Status::BadLength, 0);
    { const auto q = request(0x51, 8, {2, 2, 0}); CHECK_EQ(run(f, q, r), 1); }                // status takes nothing
    check_header(r, 0x51, 8, Status::BadLength, 0);
    { const auto q = request(0x51, 9, {2}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 9, Status::BadLength, 0);
    { const auto q = request(0x51, 14, {2, 1, 10, 0, 2}); CHECK_EQ(run(f, q, r), 1); }        // an unknown flag bit
    check_header(r, 0x51, 14, Status::BadArg, 0);
    { const auto q = request(0x51, 15, {2, 1, 10, 0, 0, 0}); CHECK_EQ(run(f, q, r), 1); }     // too long
    check_header(r, 0x51, 15, Status::BadLength, 0);
    { const auto q = request(0x51, 16, {2, 2, 1}); CHECK_EQ(run(f, q, r), 1); }               // flags belong to a start only
    check_header(r, 0x51, 16, Status::BadLength, 0);
    CHECK_EQ(f.listen_sub, 0xFF);                                                           // none of the bad frames reached the backend
    // A refused start carries the one-byte reason (pd::ListenRefusal) of the backend.
    f.listen_status = static_cast<uint8_t>(Status::Busy); f.listen_refusal = 3;
    { const auto q = request(0x51, 10, {2, 1, 10, 0}); CHECK_EQ(run(f, q, r), 1); }
    check_header(r, 0x51, 10, Status::Busy, 1);
    check_bytes(r, kRspHeader, {3});
}

// CABLE_R (0x50) is retired in 1.4: every shape answers UnknownCmd and nothing reaches the backend.
static void test_cable_r_retired() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x50, 1, {}), r), 1);
    check_header(r, 0x50, 1, Status::UnknownCmd, 0);
    CHECK_EQ(run(f, request(0x50, 2, {0}), r), 1);
    check_header(r, 0x50, 2, Status::UnknownCmd, 0);
    CHECK_EQ(run(f, request(0x50, 3, {1}), r), 1);   // the old reset
    check_header(r, 0x50, 3, Status::UnknownCmd, 0);
    CHECK_EQ(run(f, request(0x50, 4, {3}), r), 1);   // the old Kelvin mode
    check_header(r, 0x50, 4, Status::UnknownCmd, 0);
    CHECK_EQ(f.calls, 0);
}

static void test_cards() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x62, 1, {0}), r), 1);                      // list
    check_header(r, 0x62, 1, Status::Ok, 2);
    check_bytes(r, kRspHeader, {0xC4, 0x33});
    CHECK_EQ(run(f, request(0x62, 2, {0, 0}), r), 1);                   // list from offset 0
    check_header(r, 0x62, 2, Status::Ok, 2);
    CHECK_EQ(run(f, request(0x62, 2, {0, 0, 1}), r), 1);                // flags: every list of a charger
    check_header(r, 0x62, 2, Status::Ok, 2);
    CHECK_EQ(run(f, request(0x62, 2, {0, 0, 1, 0}), r), 1);
    check_header(r, 0x62, 2, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x62, 3, {1, 3, 0, 2}), r), 1);             // get card 3, chunk 2
    check_header(r, 0x62, 3, Status::Ok, 2);
    CHECK_EQ(int(f.cards_req.size()), 4); CHECK_EQ(int(f.cards_req[3]), 2);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x62, 4, {1, 3, 0, 3}), r), 1);             // get card 3, chunk 3 (v4 has 4 chunks)
    check_header(r, 0x62, 4, Status::Ok, 2);
    CHECK_EQ(int(f.cards_req.size()), 4); CHECK_EQ(int(f.cards_req[3]), 3);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x62, 4, {1, 3, 0, 4}), r), 1);             // v10 payload: 250 bytes = chunks 0..5
    check_header(r, 0x62, 4, Status::Ok, 2);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x62, 5, {1, 3, 0, 5}), r), 1);             // chunk 5 exists (the v10 payload is 250 B)
    check_header(r, 0x62, 5, Status::Ok, 2);
    CHECK_EQ(run(f, request(0x62, 6, {1, 3, 0, 6}), r), 1);             // chunk 6 does not exist
    check_header(r, 0x62, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x62, 6, {1, 3, 0}), r), 1);
    check_header(r, 0x62, 6, Status::BadLength, 0);
    // Delete needs the confirm byte.
    CHECK_EQ(run(f, request(0x62, 6, {3, 1, 0}), r), 1);
    check_header(r, 0x62, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x62, 7, {3, 1, 0, 0}), r), 1);
    check_header(r, 0x62, 7, Status::BadArg, 0);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x62, 8, {3, 1, 0, 1}), r), 1);
    check_header(r, 0x62, 8, Status::Ok, 2);
    // Rename: 1..20 name bytes.
    CHECK_EQ(run(f, request(0x62, 9, {2, 1, 0}), r), 1);
    check_header(r, 0x62, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x62, 10, {2, 1, 0, 'A', 'b'}), r), 1);
    check_header(r, 0x62, 10, Status::Ok, 2);
    {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, 0x62, 11, 23, 2, 1, 0};
        v.insert(v.end(), 20, 'x');
        v.resize(kFrameSize, 0);
        CHECK_EQ(run(f, v, r), 1);
        check_header(r, 0x62, 11, Status::Ok, 2);
        v[4] = 24; v.insert(v.begin() + 8, 'x');
        v.resize(kFrameSize, 0);
        CHECK_EQ(run(f, v, r), 1);
        check_header(r, 0x62, 11, Status::BadLength, 0);
    }
    CHECK_EQ(run(f, request(0x62, 12, {11}), r), 1);                    // unknown op
    check_header(r, 0x62, 12, Status::BadArg, 0);
}

// The library writes (save, delete, rename, learn-save) share the flash with the charger test's own card
// save, so they are refused with Busy + kEmErrBusy while a run or an FC release owns the link, before the
// backend sees them. Reads, spoof and learn status stay available.
static void test_emlib_writes_refused_while_busy() {
    auto request = [](uint8_t cmd, uint8_t seq, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
        v.insert(v.end(), payload.begin(), payload.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    Fake f; Frame r;
    f.ports_busy_value = true;
    const std::vector<std::vector<uint8_t>> writes = {
        {2}, {3, 1, 0, 1}, {4, 1, 0, 'A'}, {6, 3},
    };
    uint8_t seq = 100;
    for (const auto& w : writes) {
        f.calls = 0;
        CHECK_EQ(run(f, request(0x61, seq, w), r), 1);
        check_header(r, 0x61, seq, Status::Busy, 1);
        CHECK_EQ(int(r[kRspHeader]), int(k2::remote::kEmErrBusy));
        CHECK_EQ(f.calls, 0);                                        // never reached the backend
        seq++;
    }
    const std::vector<std::vector<uint8_t>> allowed = {
        {0}, {1, 1, 0}, {5, 0}, {5, 2}, {6, 0}, {6, 2, 0}, {7, 255},
    };
    for (const auto& a : allowed) {
        f.calls = 0;
        CHECK_EQ(run(f, request(0x61, seq, a), r), 1);
        check_header(r, 0x61, seq, Status::Ok, 3);
        CHECK_EQ(f.calls, 1);
        seq++;
    }
    // Not busy: the same writes go through.
    f.ports_busy_value = false;
    for (const auto& w : writes) {
        f.calls = 0;
        CHECK_EQ(run(f, request(0x61, seq, w), r), 1);
        check_header(r, 0x61, seq, Status::Ok, 3);
        CHECK_EQ(f.calls, 1);
        seq++;
    }
}

// Cmd::Twin: the dispatcher checks lengths and ranges, the confirm bit of a run and the busy guard of the writes before the
// backend sees anything; an accepted run arms the HID lease (it holds the output above 5 V).
static void test_twin_dispatch() {
    auto request = [](uint8_t seq, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, 0x63, seq, static_cast<uint8_t>(payload.size())};
        v.insert(v.end(), payload.begin(), payload.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    Fake f; Frame r;
    // reads reach the backend, with the exact payload
    CHECK_EQ(run(f, request(1, {0}), r), 1);
    check_header(r, 0x63, 1, Status::Ok, 2);
    CHECK_EQ(int(f.twin_req.size()), 1);
    CHECK_EQ(run(f, request(2, {1, 12, 2}), r), 1);     // get twin 12, part 2 (the last)
    check_header(r, 0x63, 2, Status::Ok, 2);
    CHECK_EQ(run(f, request(3, {1, 12, 3}), r), 1);     // part 3 does not exist
    check_header(r, 0x63, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(4, {1, 0, 0}), r), 1);      // twin 0 and 13 do not exist
    check_header(r, 0x63, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(5, {2, 13}), r), 1);
    check_header(r, 0x63, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(6, {2, 3}), r), 1);
    check_header(r, 0x63, 6, Status::Ok, 2);
    CHECK_EQ(run(f, request(7, {9, 3, 1}), r), 1);      // usb, observed
    check_header(r, 0x63, 7, Status::Ok, 2);
    CHECK_EQ(run(f, request(8, {9, 3, 2}), r), 1);
    check_header(r, 0x63, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(9, {7}), r), 1);            // status
    check_header(r, 0x63, 9, Status::Ok, 2);
    CHECK_EQ(run(f, request(10, {7, 0}), r), 1);
    check_header(r, 0x63, 10, Status::BadLength, 0);
    CHECK_EQ(run(f, request(11, {8, 4}), r), 1);        // result
    check_header(r, 0x63, 11, Status::Ok, 2);
    CHECK_EQ(run(f, request(12, {10}), r), 1);          // cancel is always allowed
    check_header(r, 0x63, 12, Status::Ok, 2);
    CHECK_EQ(run(f, request(13, {13}), r), 1);          // unknown op
    check_header(r, 0x63, 13, Status::BadArg, 0);
    CHECK_EQ(run(f, request(14, {}), r), 1);
    check_header(r, 0x63, 14, Status::BadLength, 0);
    // learn: how 0 / 1, flags bit0 only, a name up to kTwNameMax
    CHECK_EQ(run(f, request(15, {3, 0, 0}), r), 1);
    check_header(r, 0x63, 15, Status::Ok, 2);
    CHECK_EQ(run(f, request(16, {3, 2, 0}), r), 1);
    check_header(r, 0x63, 16, Status::BadArg, 0);
    CHECK_EQ(run(f, request(17, {3, 0, 2}), r), 1);
    check_header(r, 0x63, 17, Status::BadArg, 0);
    CHECK_EQ(run(f, request(18, {3, 1}), r), 1);
    check_header(r, 0x63, 18, Status::BadLength, 0);
    std::vector<uint8_t> longname(3 + kTwNameMax + 1, 'a');
    longname[0] = 3; longname[1] = 0; longname[2] = 0;
    CHECK_EQ(run(f, request(19, longname), r), 1);
    check_header(r, 0x63, 19, Status::BadLength, 0);
    // delete wants its confirm byte
    CHECK_EQ(run(f, request(20, {5, 2, 0}), r), 1);
    check_header(r, 0x63, 20, Status::BadArg, 0);
    CHECK_EQ(run(f, request(21, {5, 2, 1}), r), 1);
    check_header(r, 0x63, 21, Status::Ok, 2);
    CHECK_EQ(run(f, request(22, {4, 2, 'X'}), r), 1);   // rename
    check_header(r, 0x63, 22, Status::Ok, 2);
    CHECK_EQ(run(f, request(23, {4, 2}), r), 1);        // rename to nothing
    check_header(r, 0x63, 23, Status::BadLength, 0);

    // run: the confirm bit last of the checks, then the busy guard; an accepted run arms the lease
    f.calls = 0; f.lease_arms = 0;
    CHECK_EQ(run(f, request(30, {6, 0, 0}), r), 1);
    check_header(r, 0x63, 30, Status::NeedConfirm, 0);
    CHECK_EQ(f.calls, 0);
    CHECK_EQ(run(f, request(31, {6, 2, 0}), r), 1);     // an unknown flag bit
    check_header(r, 0x63, 31, Status::BadArg, 0);
    CHECK_EQ(run(f, request(32, {6, 1, 2, 3}), r), 1);  // count says 2, one number follows
    check_header(r, 0x63, 32, Status::BadLength, 0);
    CHECK_EQ(run(f, request(33, {6, 1, 2, 3, 3}), r), 1);   // the same twin twice
    check_header(r, 0x63, 33, Status::BadArg, 0);
    CHECK_EQ(run(f, request(34, {6, 1, 1, 13}), r), 1);
    check_header(r, 0x63, 34, Status::BadArg, 0);
    CHECK_EQ(f.calls, 0);
    CHECK_EQ(run(f, request(35, {6, 1, 0}), r), 1);     // all, confirmed
    check_header(r, 0x63, 35, Status::Ok, 2);
    CHECK_EQ(f.lease_arms, 1);
    f.twin_first = 5;                                    // a refusal from the backend: no lease
    CHECK_EQ(run(f, request(36, {6, 1, 1, 3}), r), 1);
    check_header(r, 0x63, 36, Status::Ok, 2);
    CHECK_EQ(f.lease_arms, 1);
    f.twin_first = 0;
    f.ports_busy_value = true;                           // writes refused before the backend: Busy + [kTwErrBusy]
    f.calls = 0;
    const std::vector<std::vector<uint8_t>> writes = {{6, 1, 0}, {5, 2, 1}, {4, 2, 'X'}, {3, 0, 0}, {12, 0, 0x80, 1}};
    uint8_t seq = 40;
    for (const auto& w : writes) {
        CHECK_EQ(run(f, request(seq, w), r), 1);
        check_header(r, 0x63, seq, Status::Busy, 1);
        CHECK_EQ(int(r[kRspHeader]), int(kTwErrBusy));
        seq++;
    }
    CHECK_EQ(f.calls, 0);
    // reads, the dry learn, cancel and status stay open while busy
    for (const auto& g : std::vector<std::vector<uint8_t>>{{0}, {1, 1, 0}, {2, 1}, {3, 0, 1}, {7}, {8, 1}, {9, 1, 0}, {10}}) {
        CHECK_EQ(run(f, request(seq, g), r), 1);
        check_header(r, 0x63, seq, Status::Ok, 2);
        seq++;
    }
    CHECK_EQ(f.calls, 8);

    // import: [12, slot, part | 0x80, bytes]: parts before the last carry exactly 48 bytes, the last 1..48, 129 in all at most
    f.ports_busy_value = false;
    f.calls = 0;
    seq = 60;
    auto imp = [&](uint8_t slot, uint8_t part, size_t n) {
        std::vector<uint8_t> p = {12, slot, part};
        p.resize(3 + n, 0x55);
        CHECK_EQ(run(f, request(seq, p), r), 1);
        return seq++;
    };
    check_header(r, 0x63, imp(0, 0, 48), Status::Ok, 2);          // a first part, a new twin
    check_header(r, 0x63, imp(12, 1, 48), Status::Ok, 2);         // the highest number
    check_header(r, 0x63, imp(3, 0x82, 33), Status::Ok, 2);       // the last part: 96 + 33 = 129
    check_header(r, 0x63, imp(0, 0x80, 1), Status::Ok, 2);        // a one-part record (the backend refuses it as too short)
    check_header(r, 0x63, imp(0, 0x82, 34), Status::BadLength, 0);   // 130 bytes
    check_header(r, 0x63, imp(0, 0, 47), Status::BadLength, 0);   // a part before the last that is not 48 bytes
    check_header(r, 0x63, imp(0, 0, 49), Status::BadLength, 0);
    check_header(r, 0x63, imp(0, 0x80, 49), Status::BadLength, 0);
    check_header(r, 0x63, imp(0, 0x80, 0), Status::BadLength, 0); // no bytes
    check_header(r, 0x63, imp(13, 0x80, 8), Status::BadArg, 0);   // no twin 13
    check_header(r, 0x63, imp(0, 3, 48), Status::BadArg, 0);      // no part 3
    check_header(r, 0x63, imp(0, 0x83, 8), Status::BadArg, 0);
    CHECK_EQ(f.calls, 4);
    f.ports_busy_value = true;                                   // a write: Busy before the backend
    check_header(r, 0x63, imp(0, 0x80, 8), Status::Busy, 1);
    CHECK_EQ(f.calls, 4);
    f.ports_busy_value = false;

    // inline interrogation: status / abort / answers are reads; start needs the confirm bit and is a write
    f.ports_busy_value = false;
    f.calls = 0;
    seq = 70;
    const struct { std::vector<uint8_t> p; Status st; } iq[] = {
        {{11}, Status::BadLength},             {{11, 0}, Status::Ok},          {{11, 0, 0}, Status::BadLength},
        {{11, 2}, Status::Ok},                 {{11, 3, 3}, Status::Ok},       {{11, 3, 4}, Status::Ok},
        {{11, 3}, Status::BadLength},          {{11, 4}, Status::BadArg},      {{11, 1, 0}, Status::NeedConfirm},
        {{11, 1, 1}, Status::NeedConfirm},     {{11, 1, 8}, Status::BadArg},   {{11, 1}, Status::BadLength},
        {{11, 1, 2}, Status::Ok},              {{11, 1, 3, 'C', 'a'}, Status::Ok},
        // the spoof bit (4): [11, 1, flags, kind, id u16, name...], kind 0 built-in / 1 saved, confirm still needed
        {{11, 3, 5}, Status::BadArg},          {{11, 1, 6, 0, 3, 0}, Status::Ok},
        {{11, 1, 7, 1, 5, 0, 'a'}, Status::Ok}, {{11, 1, 4, 0, 3, 0}, Status::NeedConfirm},
        {{11, 1, 6, 2, 3, 0}, Status::BadArg}, {{11, 1, 6, 0, 3}, Status::BadLength},
        {{11, 1, 6}, Status::BadLength},
    };
    int reached = 0;
    for (const auto& c : iq) {
        CHECK_EQ(run(f, request(seq, c.p), r), 1);
        check_header(r, 0x63, seq, c.st, c.st == Status::Ok ? 2 : 0);
        if (c.st == Status::Ok) reached++;
        seq++;
    }
    CHECK_EQ(f.calls, reached);
    std::vector<uint8_t> iq_long(3 + kTwNameMax + 1, 'a');
    iq_long[0] = 11; iq_long[1] = 1; iq_long[2] = 2;
    CHECK_EQ(run(f, request(seq, iq_long), r), 1);
    check_header(r, 0x63, seq, Status::BadLength, 0);
    seq++;
    std::vector<uint8_t> sp_name(kTwIqSpoofHead + kTwNameMax, 'a');   // with the spoof bit the name starts at byte 6
    sp_name[0] = 11; sp_name[1] = 1; sp_name[2] = 6; sp_name[3] = 0; sp_name[4] = 3; sp_name[5] = 0;
    CHECK_EQ(run(f, request(seq, sp_name), r), 1);
    check_header(r, 0x63, seq, Status::Ok, 2);
    seq++;
    sp_name.push_back('a');
    CHECK_EQ(run(f, request(seq, sp_name), r), 1);
    check_header(r, 0x63, seq, Status::BadLength, 0);
    seq++;
    f.ports_busy_value = true;                           // start is refused while the ports are owned; the reads stay open
    f.calls = 0;
    CHECK_EQ(run(f, request(seq, {11, 1, 2}), r), 1);
    check_header(r, 0x63, seq, Status::Busy, 1);
    CHECK_EQ(int(r[kRspHeader]), int(kTwErrBusy));
    seq++;
    for (const auto& g : std::vector<std::vector<uint8_t>>{{11, 0}, {11, 2}, {11, 3, 0}}) {
        CHECK_EQ(run(f, request(seq, g), r), 1);
        check_header(r, 0x63, seq, Status::Ok, 2);
        seq++;
    }
    CHECK_EQ(f.calls, 3);
}

// The flash store saves (emarker, log) and the card rename / delete share the flash with a charger test's own
// card save: refused while a run or an FC release owns the link, before the backend sees them. The store
// replies Status::Busy (no payload); the cards keep their Ok + [kCardsErrBusy] shape the host tool already
// reads. Lists and gets stay open.
static void test_store_cards_writes_refused_while_busy() {
    auto request = [](uint8_t cmd, uint8_t seq, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
        v.insert(v.end(), payload.begin(), payload.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    Fake f; Frame r;
    f.ports_busy_value = true;
    for (uint8_t op : {uint8_t(1), uint8_t(3)}) {
        f.calls = 0; f.store_calls = 0;
        CHECK_EQ(run(f, request(0x60, 40 + op, {op}), r), 1);
        check_header(r, 0x60, 40 + op, Status::Busy, 0);
        CHECK_EQ(f.store_calls, 0);                                  // never reached the backend
    }
    f.calls = 0;
    CHECK_EQ(run(f, request(0x60, 50, {0}), r), 1);                  // list stays open
    check_header(r, 0x60, 50, Status::Ok, 8);
    CHECK_EQ(f.store_calls, 1);
    const std::vector<std::vector<uint8_t>> card_writes = {{3, 1, 0, 1}, {2, 1, 0, 'A'}, {4, 1, 0, 1, 0x2B, 0, 0}, {10, 1, 0, 19, 0, 1}};
    uint8_t seq = 60;
    for (const auto& w : card_writes) {
        f.calls = 0;
        CHECK_EQ(run(f, request(0x62, seq, w), r), 1);
        check_header(r, 0x62, seq, Status::Ok, 1);
        CHECK_EQ(int(r[kRspHeader]), int(k2::remote::kCardsErrBusy));
        CHECK_EQ(f.calls, 0);
        seq++;
    }
    for (const auto& g : std::vector<std::vector<uint8_t>>{{0}, {1, 1, 0, 0}}) {
        f.calls = 0;
        CHECK_EQ(run(f, request(0x62, seq, g), r), 1);
        check_header(r, 0x62, seq, Status::Ok, 2);
        CHECK_EQ(f.calls, 1);
        seq++;
    }
    f.ports_busy_value = false;
    f.calls = 0; f.store_calls = 0;
    CHECK_EQ(run(f, request(0x60, 70, {1}), r), 1);
    check_header(r, 0x60, 70, Status::Ok, 8);
    CHECK_EQ(f.store_calls, 1);
    CHECK_EQ(run(f, request(0x62, 71, {3, 1, 0, 1}), r), 1);
    check_header(r, 0x62, 71, Status::Ok, 2);
}

// While a PD timing run owns the link the flash store's reads answer Busy before the backend sees them (one card chunk held the
// K2's loop 15-42 ms and spoiled PD Spec's Accept times); RAM reads stay open, the writes keep their own shapes, and an FC
// release alone (ports busy, no timing run) refuses nothing new.
static void test_store_reads_wait_for_a_timing_run() {
    static_assert(store_read(Cmd::Cards, std::array<uint8_t, 1>{kCardsSteps}) && !store_read(Cmd::Cards, std::array<uint8_t, 1>{kCardsRename}));
    static_assert(store_read(Cmd::PdSpec, std::array<uint8_t, 1>{kPdSpecSaved}) && !store_read(Cmd::PdSpec, std::array<uint8_t, 1>{kPdSpecRead}));
    static_assert(!store_read(Cmd::BlackBox, std::array<uint8_t, 1>{0}) && !store_read(Cmd::Cards, std::span<const uint8_t>{}));
    auto request = [](uint8_t cmd, uint8_t seq, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
        v.insert(v.end(), payload.begin(), payload.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    Fake f; Frame r;
    f.timing_busy_value = f.ports_busy_value = true;
    const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> reads = {
        {0x62, {0}}, {0x62, {1, 1, 0, 0}}, {0x62, {5, 1, 0, 0}}, {0x62, {7, 1, 0, 0}}, {0x62, {6, 1, 0}}, {0x62, {9, 1, 0}},
        {0x61, {0}}, {0x61, {1, 1, 0}}, {0x61, {8, 1, 0, 0, 0}}, {0x60, {0}}, {0x5A, {4, 0, 0, 0, 0}}, {0x5A, {5, 0, 0}}, {0x58, {6}}, {0x58, {0}},
        {0x71, {6}}, {0x71, {7, 1, 0, 0, 0, 0, 0, 0, 0}}};
    uint8_t seq = 1;
    for (const auto& [cmd, p] : reads) {
        f.calls = 0; f.store_calls = 0;
        CHECK_EQ(run(f, request(cmd, seq, p), r), 1);
        check_header(r, cmd, seq, Status::Busy, 0);
        CHECK_EQ(f.calls + f.store_calls, 0);
        seq++;
    }
    CHECK_EQ(run(f, request(0x62, seq, {2, 1, 0, 'A'}), r), 1);   // a rename keeps Ok + [kCardsErrBusy]
    check_header(r, 0x62, seq++, Status::Ok, 1);
    CHECK_EQ(int(r[kRspHeader]), int(k2::remote::kCardsErrBusy));
    CHECK_EQ(run(f, request(0x5A, seq, {0}), r), 1);               // PD Spec status (RAM) stays open
    CHECK_EQ(r[4], uint8_t(Status::Ok)); seq++;
    CHECK_EQ(run(f, request(0x71, seq, {5, 0, 0, 0, 0}), r), 1);   // the live capture (RAM) stays open
    CHECK_EQ(r[4], uint8_t(Status::Ok)); seq++;
    f.timing_busy_value = false;                                      // an FC release: ports busy, no timing run
    f.calls = 0;
    CHECK_EQ(run(f, request(0x62, seq, {1, 1, 0, 0}), r), 1);
    check_header(r, 0x62, seq, Status::Ok, 2);
    CHECK_EQ(f.calls, 1);
}

static void test_emlib() {
    Fake f; Frame r;
    // Each op reaches the backend with its whole payload; the response is the backend's bytes.
    CHECK_EQ(run(f, request(0x61, 1, {0}), r), 1);
    check_header(r, 0x61, 1, Status::Ok, 3);
    check_bytes(r, kRspHeader, {0xE0, 0x11, 0x22});
    CHECK_EQ(int(f.em_req.size()), 1);
    CHECK_EQ(run(f, request(0x61, 2, {0, 30}), r), 1);                 // list from index 30
    CHECK_EQ(int(f.em_req.size()), 2); CHECK_EQ(int(f.em_req[1]), 30);
    CHECK_EQ(run(f, request(0x61, 3, {1, 0x34, 0x12}), r), 1);         // get 0x1234
    CHECK_EQ(int(f.em_req.size()), 3); CHECK_EQ(int(f.em_req[2]), 0x12);
    CHECK_EQ(run(f, request(0x61, 4, {2}), r), 1);                     // save the current cable
    // Delete needs the confirm byte.
    f.calls = 0;
    CHECK_EQ(run(f, request(0x61, 5, {3, 1, 0}), r), 1);
    check_header(r, 0x61, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 6, {3, 1, 0, 0}), r), 1);
    check_header(r, 0x61, 6, Status::BadArg, 0);
    CHECK_EQ(f.calls, 0);
    CHECK_EQ(run(f, request(0x61, 7, {3, 1, 0, 1}), r), 1);
    check_header(r, 0x61, 7, Status::Ok, 3);
    // Rename: 1..24 name bytes.
    CHECK_EQ(run(f, request(0x61, 8, {4, 1, 0}), r), 1);
    check_header(r, 0x61, 8, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 9, {4, 1, 0, 'A', 'b'}), r), 1);
    check_header(r, 0x61, 9, Status::Ok, 3);
    CHECK_EQ(int(f.em_req.size()), 5);
    {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, 0x61, 10, 27, 4, 1, 0};
        v.insert(v.end(), 24, 'x');                                   // 24 chars fit, 25 do not
        v.resize(kFrameSize, 0);
        CHECK_EQ(run(f, v, r), 1);
        check_header(r, 0x61, 10, Status::Ok, 3);
        v[4] = 28; v[8 + 24] = 'y';
        CHECK_EQ(run(f, v, r), 1);
        check_header(r, 0x61, 10, Status::BadLength, 0);
    }
    // Spoof: status / disarm are two bytes, arm carries the number; unknown sub-op refused.
    CHECK_EQ(run(f, request(0x61, 11, {5, 0}), r), 1);
    check_header(r, 0x61, 11, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 12, {5, 1, 7, 0}), r), 1);
    check_header(r, 0x61, 12, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 13, {5, 1}), r), 1);
    check_header(r, 0x61, 13, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 14, {5, 2, 0}), r), 1);
    check_header(r, 0x61, 14, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 15, {5, 4}), r), 1);
    check_header(r, 0x61, 15, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 16, {9}), r), 1);
    check_header(r, 0x61, 16, Status::BadArg, 0);
    // The stored record, a chunk at a time [8, seq, off].
    CHECK_EQ(run(f, request(0x61, 18, {8, 1, 0, 55, 0}), r), 1);
    check_header(r, 0x61, 18, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 19, {8, 1, 0}), r), 1);
    check_header(r, 0x61, 19, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 17, {}), r), 1);
    check_header(r, 0x61, 17, Status::BadLength, 0);
    // Built-in spoof [5, 3, id]: ids 0..7 arm (3 as 4, the removed 5, 6 and 7 as the EPR cable 1), the first id past them is refused,
    // a missing id is a length error.
    for (uint8_t id = 0; id < k2::emrec::kBuiltinIdEnd; ++id) {
        CHECK_EQ(run(f, request(0x61, 30, {5, 3, id}), r), 1);
        check_header(r, 0x61, 30, Status::Ok, 3);
    }
    CHECK_EQ(run(f, request(0x61, 31, {5, 3, uint8_t(k2::emrec::kBuiltinIdEnd)}), r), 1);
    check_header(r, 0x61, 31, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 32, {5, 3}), r), 1);
    check_header(r, 0x61, 32, Status::BadLength, 0);
    // Learn [6, op, ...]: status/save are two bytes, entry carries an index, run carries the options.
    CHECK_EQ(run(f, request(0x61, 40, {6, 0}), r), 1);
    check_header(r, 0x61, 40, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 41, {6, 3}), r), 1);
    check_header(r, 0x61, 41, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 42, {6, 2, 5}), r), 1);
    check_header(r, 0x61, 42, Status::Ok, 3);
    CHECK_EQ(int(f.em_req.size()), 3); CHECK_EQ(int(f.em_req[2]), 5);
    CHECK_EQ(run(f, request(0x61, 43, {6, 2}), r), 1);                  // entry needs its index
    check_header(r, 0x61, 43, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 49, {6, 2, 5, 12}), r), 1);          // entry from word 12 (the chunked fetch of a 14-word entry)
    check_header(r, 0x61, 49, Status::Ok, 3);
    CHECK_EQ(int(f.em_req.size()), 4); CHECK_EQ(int(f.em_req[3]), 12);
    CHECK_EQ(run(f, request(0x61, 50, {6, 2, 5, 12, 0}), r), 1);        // but no more than that
    check_header(r, 0x61, 50, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 44, {6, 0, 0}), r), 1);               // status takes nothing more
    check_header(r, 0x61, 44, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 45, {6}), r), 1);
    check_header(r, 0x61, 45, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 46, {6, 4}), r), 1);                  // no such learn op
    check_header(r, 0x61, 46, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 47, {6, 1, 0, 0}), r), 1);            // run: no flags, no seeds
    check_header(r, 0x61, 47, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 48, {6, 1, 3, 0}), r), 1);            // run: sweep + confirm
    check_header(r, 0x61, 48, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 49, {6, 1, 1, 1, 0xD9, 0x22, 31, 0}), r), 1);   // one seed, no data objects
    check_header(r, 0x61, 49, Status::Ok, 3);
    CHECK_EQ(int(f.em_req.size()), 8);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x61, 50, {6, 1, 4, 0}), r), 1);            // unknown flag bit
    check_header(r, 0x61, 50, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 51, {6, 1, 0, 1}), r), 1);            // seed count without the seed
    check_header(r, 0x61, 51, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 52, {6, 1, 0, 0, 0}), r), 1);         // trailing byte
    check_header(r, 0x61, 52, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 53, {6, 1, 0, 5}), r), 1);            // more than four seeds
    check_header(r, 0x61, 53, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 54, {6, 1}), r), 1);                  // run without options
    check_header(r, 0x61, 54, Status::BadArg, 0);
    CHECK_EQ(f.calls, 0);
    // Unmatched [7, i]: totals (255) and the four held entries; anything else is refused.
    CHECK_EQ(run(f, request(0x61, 60, {7, 255}), r), 1);
    check_header(r, 0x61, 60, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 61, {7, 0}), r), 1);
    check_header(r, 0x61, 61, Status::Ok, 3);
    CHECK_EQ(run(f, request(0x61, 62, {7, 3}), r), 1);
    check_header(r, 0x61, 62, Status::Ok, 3);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x61, 63, {7, 4}), r), 1);
    check_header(r, 0x61, 63, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x61, 64, {7}), r), 1);
    check_header(r, 0x61, 64, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x61, 65, {7, 0, 0}), r), 1);
    check_header(r, 0x61, 65, Status::BadLength, 0);
    CHECK_EQ(f.calls, 0);
}

static void test_transcap() {
    Fake f; Frame r;
    // Argument-less ops: exactly the op byte.
    for (uint8_t op : {kTcStatus, kTcArm, kTcTrigger, kTcDisarm, kTcSave, kTcList, kTcClear}) {
        CHECK_EQ(run(f, request(0x71, 1, {op}), r), 1);
        check_header(r, 0x71, 1, Status::Ok, 2);
        check_bytes(r, kRspHeader, {0x7C, op});
        CHECK_EQ(f.tc_req.size(), 1u); CHECK_EQ(f.tc_req[0], op);
        CHECK_EQ(run(f, request(0x71, 2, {op, 0}), r), 1);
        check_header(r, 0x71, 2, Status::BadLength, 0);
    }
    // Live read: op + u32 offset; stored read: op + seq + offset.
    CHECK_EQ(run(f, request(0x71, 3, {kTcLive, 0x10, 0x20, 0, 0}), r), 1);
    check_header(r, 0x71, 3, Status::Ok, 2);
    CHECK_EQ(f.tc_req.size(), 5u); CHECK_EQ(f.tc_req[1], 0x10);
    CHECK_EQ(run(f, request(0x71, 4, {kTcLive, 0, 0}), r), 1);
    check_header(r, 0x71, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x71, 5, {kTcStored, 1, 0, 0, 0, 0x40, 0, 0, 0}), r), 1);
    check_header(r, 0x71, 5, Status::Ok, 2);
    CHECK_EQ(f.tc_req.size(), 9u);
    CHECK_EQ(run(f, request(0x71, 6, {kTcStored, 1, 0, 0, 0}), r), 1);
    check_header(r, 0x71, 6, Status::BadLength, 0);
    // No op, unknown op.
    CHECK_EQ(run(f, request(0x71, 7, {}), r), 1);
    check_header(r, 0x71, 7, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x71, 8, {9}), r), 1);
    check_header(r, 0x71, 8, Status::BadArg, 0);
}
static void test_trace_hid() {
    Fake f; Frame r;
    // stop / keepalive / status: the op byte only
    for (uint8_t op : {kThStop, kThKeepalive, kThStatus}) {
        CHECK_EQ(run(f, request(0x73, 1, {op}), r), 1);
        check_header(r, 0x73, 1, Status::Ok, 2);
        check_bytes(r, kRspHeader, {0x7D, op});
        CHECK_EQ(f.th_req.size(), 1u); CHECK_EQ(f.th_req[0], op);
        CHECK_EQ(run(f, request(0x73, 2, {op, 0}), r), 1);
        check_header(r, 0x73, 2, Status::BadLength, 0);
    }
    // start: op flags timeout_ms(2, little endian)
    CHECK_EQ(run(f, request(0x73, 3, {kThStart, 1, 0xB8, 0x0B}), r), 1);
    check_header(r, 0x73, 3, Status::Ok, 2);
    CHECK_EQ(f.th_req.size(), 4u); CHECK_EQ(f.th_req[1], 1); CHECK_EQ(f.th_req[2], 0xB8); CHECK_EQ(f.th_req[3], 0x0B);
    CHECK_EQ(run(f, request(0x73, 4, {kThStart}), r), 1);
    check_header(r, 0x73, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x73, 5, {kThStart, 0, 0}), r), 1);
    check_header(r, 0x73, 5, Status::BadLength, 0);
    // flag bits this protocol does not know are refused
    CHECK_EQ(run(f, request(0x73, 6, {kThStart, 0x02, 0, 0}), r), 1);
    check_header(r, 0x73, 6, Status::BadArg, 0);
    // no op, unknown op
    CHECK_EQ(run(f, request(0x73, 7, {}), r), 1);
    check_header(r, 0x73, 7, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x73, 8, {9}), r), 1);
    check_header(r, 0x73, 8, Status::BadArg, 0);
}
static void test_cdc_stream() {
    Fake f; Frame r;
    // status / stop: the op byte only; log: op on; start: op mask hz(2) history
    for (uint8_t op : {kCdcStatus, kCdcStop}) {
        CHECK_EQ(run(f, request(0x2C, 1, {op}), r), 1);
        check_header(r, 0x2C, 1, Status::Ok, 4);
        CHECK_EQ(f.cdc_req.size(), 1u); CHECK_EQ(f.cdc_req[0], op);
        CHECK_EQ(run(f, request(0x2C, 2, {op, 0}), r), 1);
        check_header(r, 0x2C, 2, Status::BadLength, 0);
    }
    CHECK_EQ(run(f, request(0x2C, 3, {kCdcStart, 15, 50, 0, 1}), r), 1);
    check_header(r, 0x2C, 3, Status::Ok, 4);
    CHECK_EQ(f.cdc_req.size(), 5u); CHECK_EQ(f.cdc_req[2], 50);
    CHECK_EQ(run(f, request(0x2C, 4, {kCdcStart, 0, 0, 0, 0}), r), 1);    // no kind
    check_header(r, 0x2C, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2C, 5, {kCdcStart, 16, 0, 0, 0}), r), 1);   // unknown kind bit
    check_header(r, 0x2C, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2C, 6, {kCdcStart, 4, 101, 0, 0}), r), 1);  // power above 100 Hz
    check_header(r, 0x2C, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2C, 7, {kCdcStart, 4, 0, 0, 2}), r), 1);
    check_header(r, 0x2C, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2C, 8, {kCdcStart, 4}), r), 1);
    check_header(r, 0x2C, 8, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2C, 9, {kCdcLog, 1}), r), 1);
    check_header(r, 0x2C, 9, Status::Ok, 4);
    CHECK_EQ(run(f, request(0x2C, 10, {kCdcLog, 2}), r), 1);
    check_header(r, 0x2C, 10, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2C, 11, {kCdcLog}), r), 1);
    check_header(r, 0x2C, 11, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2C, 12, {}), r), 1);
    check_header(r, 0x2C, 12, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2C, 13, {4}), r), 1);
    check_header(r, 0x2C, 13, Status::BadArg, 0);
    CHECK_EQ(shell_control(Cmd::CdcStream, std::span<const uint8_t>{}), false);
}
static void test_diagnose() {
    Fake f; Frame r;
    // status: the op byte only; line: op idx off; finding: op idx
    CHECK_EQ(run(f, request(0x72, 1, {0}), r), 1);
    check_header(r, 0x72, 1, Status::Ok, 2);
    check_bytes(r, kRspHeader, {0xD1, 0});
    CHECK_EQ(run(f, request(0x72, 2, {1, 3, 40}), r), 1);
    check_header(r, 0x72, 2, Status::Ok, 2);
    CHECK_EQ(f.diag_req.size(), 3u); CHECK_EQ(f.diag_req[1], 3); CHECK_EQ(f.diag_req[2], 40);
    CHECK_EQ(run(f, request(0x72, 3, {2, 5}), r), 1);
    check_header(r, 0x72, 3, Status::Ok, 2);
    CHECK_EQ(f.diag_req.size(), 2u);
    f.calls = 0;
    CHECK_EQ(run(f, request(0x72, 4, {0, 1}), r), 1);
    check_header(r, 0x72, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x72, 5, {1, 3}), r), 1);
    check_header(r, 0x72, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x72, 6, {2}), r), 1);
    check_header(r, 0x72, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x72, 7, {}), r), 1);
    check_header(r, 0x72, 7, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x72, 8, {3}), r), 1);
    check_header(r, 0x72, 8, Status::BadArg, 0);
    CHECK_EQ(f.calls, 0);
}
static void test_battery() {
    Fake f; Frame r;
    // every op with its exact length reaches the backend; the reply is the backend's bytes
    uint8_t seq = 1;
    const auto ok = [&](std::initializer_list<uint8_t> req) {
        CHECK_EQ(run(f, request(0x58, seq, req), r), 1);
        check_header(r, 0x58, seq, Status::Ok, 2);
        check_bytes(r, kRspHeader, {0xBA, *req.begin()});
        CHECK_EQ(f.batt_req.size(), req.size());
        seq++;
    };
    ok({0});
    ok({1, 2, 1});
    ok({2});
    ok({3});
    ok({4});
    ok({5, 50, 0, 60, 0, 0});
    ok({6});
    ok({7, 1, 0, 48, 0});
    ok({8, 0, 0});
    f.calls = 0;
    CHECK_EQ(run(f, request(0x58, seq, {}), r), 1);
    check_header(r, 0x58, seq++, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x58, seq, {1, 2}), r), 1);          // start without the wiring
    check_header(r, 0x58, seq++, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x58, seq, {0, 0}), r), 1);          // status with a stray byte
    check_header(r, 0x58, seq++, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x58, seq, {7, 1, 0, 0}), r), 1);    // read without the high offset byte
    check_header(r, 0x58, seq++, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x58, seq, {8}), r), 1);             // continue without its id
    check_header(r, 0x58, seq++, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x58, seq, {9}), r), 1);
    check_header(r, 0x58, seq++, Status::BadArg, 0);
    CHECK_EQ(f.calls, 0);
}
static void test_blackbox() {
    Fake f; Frame r;
    // Read: the cursor is a u32 (default 0); the backend's bytes come back as the payload.
    CHECK_EQ(run(f, request(0x70, 1, {0, 0x10, 0x20, 0x00, 0x00}), r), 1);
    check_header(r, 0x70, 1, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0xA5, 0x78, 0x56, 0x34, 0x12});
    CHECK_EQ(f.bb_op, 0); CHECK_EQ(f.bb_arg, 0x2010u);
    CHECK_EQ(run(f, request(0x70, 2, {0}), r), 1);
    check_header(r, 0x70, 2, Status::Ok, 5);
    CHECK_EQ(f.bb_arg, 0u);
    // Clear, freeze (arg 1 / 0), status.
    CHECK_EQ(run(f, request(0x70, 3, {1}), r), 1);
    CHECK_EQ(f.bb_op, 1);
    CHECK_EQ(run(f, request(0x70, 4, {2, 1}), r), 1);
    CHECK_EQ(f.bb_op, 2); CHECK_EQ(f.bb_arg, 1u);
    CHECK_EQ(run(f, request(0x70, 5, {3}), r), 1);
    CHECK_EQ(f.bb_op, 3);
    // Captures: list / clear take no argument, read takes slot and a u16 offset (packed slot << 16 | offset).
    CHECK_EQ(run(f, request(0x70, 20, {4}), r), 1);
    CHECK_EQ(f.bb_op, 4);
    CHECK_EQ(run(f, request(0x70, 21, {5, 2, 0x34, 0x01}), r), 1);
    CHECK_EQ(f.bb_op, 5); CHECK_EQ(f.bb_arg, 0x20134u);
    CHECK_EQ(run(f, request(0x70, 22, {6}), r), 1);
    CHECK_EQ(f.bb_op, 6);
    // Bad lengths and an unknown op never reach the backend.
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x70, 23, {5, 2}), r), 1);
    check_header(r, 0x70, 23, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 24, {4, 0}), r), 1);
    check_header(r, 0x70, 24, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 6, {}), r), 1);
    check_header(r, 0x70, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 7, {0, 1, 2}), r), 1);
    check_header(r, 0x70, 7, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 8, {2}), r), 1);
    check_header(r, 0x70, 8, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 9, {1, 1}), r), 1);
    check_header(r, 0x70, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x70, 10, {9}), r), 1);
    check_header(r, 0x70, 10, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
}

static void test_fc() {
    {
        FcInfo info;
        info.num_results = 7;
        for (size_t k = 0; k < info.results.size(); k++) info.results[k] = {0, 1, 9000};
        info.results.back() = {2, 1, 6000};
        std::array<uint8_t, kMaxRspPayload> payload{};
        CHECK_EQ(encode_fc(payload, info), 38);
        CHECK_EQ(payload[9], 7);
        CHECK_EQ(payload[34], 2);
        CHECK_EQ(payload[36] | payload[37] << 8, 6000);
    }
    Fake f; Frame r;
    // Status is read-only and needs no confirmation.
    CHECK_EQ(run(f, request(0x32, 1, {0}), r), 1);
    check_header(r, 0x32, 1, Status::Ok, 10 + 8);
    check_bytes(r, kRspHeader, {2, 1, 0, 1, 3, 0x28, 0x23, 0xF6, 0x22, 2,
                                4, 1, 0x32, 0x23, 5, 2, 0x00, 0x00});
    CHECK_EQ(f.fc_calls, 0);
    // Reset: always allowed.
    CHECK_EQ(run(f, request(0x32, 2, {1}), r), 1);
    check_header(r, 0x32, 2, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_op, 1);
    // Scan without the confirm byte is refused before the backend sees it.
    f.fc_calls = 0;
    CHECK_EQ(run(f, request(0x32, 3, {2}), r), 1);
    check_header(r, 0x32, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 4, {2, 0}), r), 1);
    check_header(r, 0x32, 4, Status::BadArg, 0);
    CHECK_EQ(f.fc_calls, 0);
    CHECK_EQ(run(f, request(0x32, 5, {2, 1}), r), 1);
    check_header(r, 0x32, 5, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_op, 2); CHECK_EQ(f.fc_flags, 1);
    // Trigger: proto, mV (LE), confirm. Above 5 V without confirm is refused.
    f.fc_calls = 0;
    CHECK_EQ(run(f, request(0x32, 6, {3, 0, 0x28, 0x23, 0}), r), 1);   // QC2 9000 mV, no confirm
    check_header(r, 0x32, 6, Status::BadArg, 0);
    CHECK_EQ(f.fc_calls, 0);
    CHECK_EQ(run(f, request(0x32, 7, {3, 0, 0x28, 0x23, 1}), r), 1);
    check_header(r, 0x32, 7, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_op, 3); CHECK_EQ(f.fc_proto, 0); CHECK_EQ(f.fc_mv, 9000); CHECK_EQ(f.fc_flags, 1);
    // 5 V needs no confirm.
    CHECK_EQ(run(f, request(0x32, 8, {3, 6, 0x88, 0x13, 0}), r), 1);   // VOOC 5000 mV
    check_header(r, 0x32, 8, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_proto, 6); CHECK_EQ(f.fc_flags, 0);
    // Bad proto, bad op, bad lengths.
    f.fc_calls = 0;
    CHECK_EQ(run(f, request(0x32, 9, {3, 11, 0x88, 0x13, 1}), r), 1);
    check_header(r, 0x32, 9, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 10, {7}), r), 1);
    check_header(r, 0x32, 10, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 11, {3, 0, 0x28}), r), 1);
    check_header(r, 0x32, 11, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 12, {}), r), 1);
    check_header(r, 0x32, 12, Status::BadLength, 0);
    CHECK_EQ(f.fc_calls, 0);
    // Flags: bit0 confirms the voltage, bit1 overrides the PD-contract / load guard. The override
    // alone is no confirmation; unknown bits are refused.
    CHECK_EQ(run(f, request(0x32, 20, {3, 0, 0x28, 0x23, 3}), r), 1);
    check_header(r, 0x32, 20, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_flags, 3);
    CHECK_EQ(run(f, request(0x32, 21, {2, 3}), r), 1);
    check_header(r, 0x32, 21, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_flags, 3);
    f.fc_calls = 0;
    CHECK_EQ(run(f, request(0x32, 22, {3, 0, 0x28, 0x23, 2}), r), 1);   // 9 V, override only
    check_header(r, 0x32, 22, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 23, {2, 2}), r), 1);                  // scan, override only
    check_header(r, 0x32, 23, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 24, {3, 0, 0x88, 0x13, 4}), r), 1);   // unknown bit
    check_header(r, 0x32, 24, Status::BadArg, 0);
    // The override drives D+/D- with a sink possibly attached: the hazard is the attach, not the voltage level, so
    // `--allow-inline` needs the confirm bit at 5 V too (RED before the fix: this was accepted, fc_calls == 1).
    CHECK_EQ(run(f, request(0x32, 25, {3, 6, 0x88, 0x13, 2}), r), 1);   // 5 V with the override only: refused
    check_header(r, 0x32, 25, Status::BadArg, 0);
    CHECK_EQ(f.fc_calls, 0);
    CHECK_EQ(run(f, request(0x32, 26, {3, 6, 0x88, 0x13, 3}), r), 1);   // 5 V, both flags: fine
    check_header(r, 0x32, 26, Status::Ok, 10 + 8);
    CHECK_EQ(f.fc_flags, 3);
    CHECK_EQ(f.fc_calls, 1);
    f.fc_calls = 1;
    // A backend refusal is passed on.
    f.fc_status = Status::Busy;
    CHECK_EQ(run(f, request(0x32, 13, {3, 0, 0x88, 0x13, 0}), r), 1);
    check_header(r, 0x32, 13, Status::Busy, 0);
}

static void test_ripple() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x22, 6, {}), r), 1);                 // default sample code 0
    check_header(r, 0x22, 6, Status::Ok, 13);
    CHECK_EQ(f.last_code, 0);
    check_bytes(r, kRspHeader, {0, 0x01, 0x02, 0x03, 0x00,        // code, period 0x00030201 ns
                                0x00, 0x02,                       // 512 samples
                                0x10, 0x00, 0xF0, 0x0F, 0x00, 0x08});
    CHECK_EQ(run(f, request(0x22, 7, {5}), r), 1);
    check_header(r, 0x22, 7, Status::Ok, 13);
    CHECK_EQ(f.last_code, 5);
    CHECK_EQ(r[6], 5);
    f.last_code = 0xFF;
    CHECK_EQ(run(f, request(0x22, 8, {8}), r), 1);                // codes are 0..7
    check_header(r, 0x22, 8, Status::BadArg, 0);
    CHECK_EQ(f.last_code, 0xFF);
    CHECK_EQ(run(f, request(0x22, 9, {1, 2}), r), 1);
    check_header(r, 0x22, 9, Status::BadLength, 0);
    f.ripple_status = Status::Busy;                               // capture timed out
    CHECK_EQ(run(f, request(0x22, 10, {}), r), 1);
    check_header(r, 0x22, 10, Status::Busy, 0);
}

static void test_ripple_frame() {
    Frame r; r.fill(0xEE);
    const uint16_t s[3] = {0x0102, 0x0A0B, 0x0FFF};
    size_t n = build_ripple_frame(r, 9, 56, s);
    CHECK_EQ(n, 6 + 2 + 6);
    const uint8_t want[14] = {0xA6, 0x4B, 0x8B, 9, 0, 8, 56, 0, 0x02, 0x01, 0x0B, 0x0A, 0xFF, 0x0F};
    CHECK_EQ(memcmp(r.data(), want, 14), 0);
    CHECK_EQ(r[14], 0);                                           // zero padded
    // a full chunk is 28 samples; more are cut
    std::array<uint16_t, 40> big{};
    n = build_ripple_frame(r, 1, 500, big);
    CHECK_EQ(n, 64);
    CHECK_EQ(r[5], 58);
    CHECK_EQ(r[6], 500 & 0xFF); CHECK_EQ(r[7], 500 >> 8);
    CHECK_EQ(kRippleChunk, 28);
}

static void test_pdos() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x04, 1, {}), r), 1);                // nothing decoded yet
    check_header(r, 0x04, 1, Status::Ok, 9);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0, 0, 0, 0, 0});     // + the tail: pdp_w pdp_src epr_pdp_w raw_header

    f.snap.valid = 1; f.snap.spec_rev = 2; f.snap.num_pdos = 2;
    f.snap.pdo[0] = {1, 0x0001912C, 5000, 5000, 3000, 15000};    // fixed 5 V 3 A
    f.snap.pdo[1] = {4, 0xC0A4C8C8, 3300, 11000, 5000, 55000};   // PPS
    f.snap.pdp_w = 65; f.snap.pdp_src = kPdpSce; f.snap.epr_pdp_w = 0; f.snap.raw_header = 0x21A1;
    CHECK_EQ(run(f, request(0x04, 2, {0}), r), 1);
    check_header(r, 0x04, 2, Status::Ok, 24);
    check_bytes(r, kRspHeader, {1, 2, 2, 0,
                                1, 0x2C, 0x91, 0x01, 0x00, 0x88, 0x13, 0x88, 0x13, 0xB8, 0x0B, 0x98, 0x3A, 0x00, 0x00,
                                65, 1, 0, 0xA1, 0x21});
    CHECK_EQ(run(f, request(0x04, 3, {1}), r), 1);
    check_header(r, 0x04, 3, Status::Ok, 24);
    check_bytes(r, kRspHeader, {1, 2, 2, 1, 4, 0xC8, 0xC8, 0xA4, 0xC0, 0xE4, 0x0C, 0xF8, 0x2A, 0x88, 0x13, 0xD8, 0xD6, 0x00, 0x00,
                                65, 1, 0, 0xA1, 0x21});
    CHECK_EQ(run(f, request(0x04, 4, {2}), r), 1);               // one past the end
    check_header(r, 0x04, 4, Status::BadArg, 0);
}

static void test_emarker() {
    Fake f; Frame r;
    f.em.valid = 1; f.em.is_active = 1; f.em.vid = 0x05AC; f.em.pid = 0x1234; f.em.xid = 0x11223344;
    f.em.hw_rev = 2; f.em.fw_rev = 3; f.em.max_a = 5; f.em.max_v = 50; f.em.max_w = 240; f.em.num_vdos = 2;
    f.em.vendor = "Apple"; f.em.speed = "USB4";
    f.em.vdo[0] = 0xAABBCCDD; f.em.vdo[1] = 0x01020304;

    CHECK_EQ(run(f, request(0x05, 1, {}), r), 1);
    check_header(r, 0x05, 1, Status::Ok, 17 + 6 + 4);
    check_bytes(r, kRspHeader, {1, 1, 0xAC, 0x05, 0x34, 0x12, 0x44, 0x33, 0x22, 0x11,
                                2, 3, 5, 50, 240, 0, 2,
                                'A', 'p', 'p', 'l', 'e', 0, 'U', 'S', 'B', '4'});
    CHECK_EQ(run(f, request(0x05, 2, {1}), r), 1);
    check_header(r, 0x05, 2, Status::Ok, 8);
    check_bytes(r, kRspHeader, {0xDD, 0xCC, 0xBB, 0xAA, 0x04, 0x03, 0x02, 0x01});
    f.em.sop = 1; f.em.spec_rev = 2; f.em.vdo_version = 1; f.em.latency_code = 3; f.em.termination = 3;
    f.em.flags = kEmFlagEpr | kEmFlagVdo2 | kEmFlagThunderbolt;
    f.em.max_temp_c = 60; f.em.shutdown_temp_c = 70; f.em.u3_power = 2; f.em.usb_lanes = 2;
    // The answered tail (orientation B, PD 3.x header, SVDM 1.0, attempt 2: the Baseus cable) follows the 10 detail bytes.
    f.em.answered_orientation = 2; f.em.answered_hdr_rev = 2; f.em.answered_svdm = 1; f.em.answered_attempt = 2;
    // Then the read tail: how the read ran (2 = a source was attached, Rd kept) and the variants the chip acknowledged.
    f.em.read_mode = 2; f.em.read_acks = 1;
    // Last: the Ra probe's pull-down verdict (3 = a pull-down on CC2).
    f.em.pull_down = 3;
    CHECK_EQ(run(f, request(0x05, 3, {2}), r), 1);
    check_header(r, 0x05, 3, Status::Ok, 17);
    check_bytes(r, kRspHeader, {1, 2, 1, 3, 3, 0x8C, 60, 70, 2, 2, 2, 2, 1, 2, 2, 1, 3});
    // Part 3: no full read yet -> valid 0 and nothing else.
    CHECK_EQ(run(f, request(0x05, 4, {3}), r), 1);
    check_header(r, 0x05, 4, Status::Ok, 4);
    check_bytes(r, kRspHeader, {0, 0, 0, 0});
    CHECK_EQ(run(f, request(0x05, 5, {4}), r), 1);
    check_header(r, 0x05, 5, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});
    // A read: SOP' answered SVIDs 0x8087 and 0xFF01 (both modes), SOP'' answered identity (3 VDOs) and one SVID, no mode.
    f.em.full.valid = true;
    f.em.full.p1.svids_ack = true; f.em.full.p1.nsvid = 2; f.em.full.p1.mode_ack = 3;
    f.em.full.p1.svid = {0x8087, 0xFF01, 0, 0}; f.em.full.p1.mode = {0x00030001, 0x0000100C, 0, 0};
    f.em.full.id2_ack = true; f.em.full.id2_n = 3; f.em.full.id2 = {0x11111111, 0x22222222, 0x33333333, 0, 0};
    f.em.full.p2.svids_ack = true; f.em.full.p2.nsvid = 1; f.em.full.p2.svid = {0xFF01, 0, 0, 0};
    CHECK_EQ(run(f, request(0x05, 6, {3}), r), 1);
    check_header(r, 0x05, 6, Status::Ok, 4 + 12);
    check_bytes(r, kRspHeader, {1, 1, 2, 3, 0x87, 0x80, 0x01, 0x00, 0x03, 0x00, 0x01, 0xFF, 0x0C, 0x10, 0x00, 0x00});
    CHECK_EQ(run(f, request(0x05, 7, {4}), r), 1);
    check_header(r, 0x05, 7, Status::Ok, 2 + 12 + 3 + 6);
    check_bytes(r, kRspHeader, {1, 3, 0x11, 0x11, 0x11, 0x11, 0x22, 0x22, 0x22, 0x22, 0x33, 0x33, 0x33, 0x33,
                                1, 1, 0, 0x01, 0xFF, 0, 0, 0, 0});
    // The worst case fits one frame: four SVIDs on each plug, five identity VDOs.
    f.em.full.p1.nsvid = 4; f.em.full.p2.nsvid = 4; f.em.full.id2_n = 5;
    CHECK_EQ(run(f, request(0x05, 8, {3}), r), 1);
    check_header(r, 0x05, 8, Status::Ok, 4 + 24);
    CHECK_EQ(run(f, request(0x05, 9, {4}), r), 1);
    check_header(r, 0x05, 9, Status::Ok, 2 + 20 + 3 + 24);
    CHECK_EQ(run(f, request(0x05, 10, {5}), r), 1);
    check_header(r, 0x05, 10, Status::BadArg, 0);
}

static void test_identity() {
    Fake f; Frame r;
    f.id.flags = kIdFlagEpr | kIdFlagCuktech; f.id.valid = 1;
    f.id.vid = 0x05AC; f.id.pid = 0x1234; f.id.bcd = 0x0100;
    f.id.num_svids = 2; f.id.svids[0] = 0xFF01; f.id.svids[1] = 0x8087;
    f.id.vendor = "Apple"; f.id.model = "iPad";
    CHECK_EQ(run(f, request(0x24, 1, {}), r), 1);
    check_header(r, 0x24, 1, Status::Ok, 9 + 4 + 6 + 4);
    check_bytes(r, kRspHeader, {5, 1, 0xAC, 0x05, 0x34, 0x12, 0x00, 0x01, 2, 0x01, 0xFF, 0x87, 0x80,
                                'A', 'p', 'p', 'l', 'e', 0, 'i', 'P', 'a', 'd'});
    CHECK_EQ(run(f, request(0x24, 2, {0}), r), 1);
    check_header(r, 0x24, 2, Status::BadLength, 0);
}

// DFU_ENTER (0x30) needs the confirm magic "DFU!" (44 46 55 21) as its whole payload.
static void test_dfu_enter() {
    Fake f; Frame r;
    CHECK_EQ(k2::remote::kDfuMagic, 0x21554644u);
    CHECK_EQ(run(f, request(0x30, 1, {0x44, 0x46, 0x55, 0x21}), r), 1);
    check_header(r, 0x30, 1, Status::Ok, 0);
    CHECK_EQ(f.dfus, 1);
    // no payload, short, long, wrong magic, byte-swapped magic: refused, backend not called
    CHECK_EQ(run(f, request(0x30, 2, {}), r), 1);
    check_header(r, 0x30, 2, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x30, 3, {0x44, 0x46, 0x55}), r), 1);
    check_header(r, 0x30, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x30, 4, {0x44, 0x46, 0x55, 0x21, 0, 0}), r), 1);
    check_header(r, 0x30, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x30, 5, {0x44, 0x46, 0x55, 0x22}), r), 1);
    check_header(r, 0x30, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x30, 6, {0x21, 0x55, 0x46, 0x44}), r), 1);
    check_header(r, 0x30, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x30, 7, {0, 0, 0, 0}), r), 1);
    check_header(r, 0x30, 7, Status::BadArg, 0);
    CHECK_EQ(f.dfus, 1);
    CHECK_EQ(f.dfu_mode, 0);                 // the 4-byte form means the system reset
    // optional 5th byte: reset mode 0 = sys, 1 = iwdg, anything else refused
    CHECK_EQ(run(f, request(0x30, 9, {0x44, 0x46, 0x55, 0x21, 1}), r), 1);
    check_header(r, 0x30, 9, Status::Ok, 0);
    CHECK_EQ(f.dfus, 2);
    CHECK_EQ(f.dfu_mode, 1);
    CHECK_EQ(run(f, request(0x30, 10, {0x44, 0x46, 0x55, 0x21, 0}), r), 1);
    check_header(r, 0x30, 10, Status::Ok, 0);
    CHECK_EQ(f.dfus, 3);
    CHECK_EQ(f.dfu_mode, 0);
    CHECK_EQ(run(f, request(0x30, 11, {0x44, 0x46, 0x55, 0x21, 2}), r), 1);
    check_header(r, 0x30, 11, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x30, 12, {0x44, 0x46, 0x55, 0x22, 1}), r), 1);
    check_header(r, 0x30, 12, Status::BadArg, 0);
    CHECK_EQ(f.dfus, 3);
    // REBOOT and the other commands never trigger it
    CHECK_EQ(run(f, request(0x08, 8, {}), r), 1);
    CHECK_EQ(f.dfus, 3);
}

// FACTORY_WIPE (0x33): magic "WIPE" (57 49 50 45, u32 0x45504957) + optional reset byte (0 sys, 1 iwdg).
// The reply carries the backend's wipe result: err(1) sectors(2) erased(2) verified(2) failed(2)
// first_fail(4) status(1), 14 bytes, always with Status::Ok once the request parsed.
static void test_factory_wipe() {
    Fake f; Frame r;
    CHECK_EQ(k2::remote::kFactoryWipeMagic, 0x45504957u);
    f.wipe_snap.err = 2; f.wipe_snap.sectors = 152; f.wipe_snap.erased = 152; f.wipe_snap.verified = 150;
    f.wipe_snap.failed = 2; f.wipe_snap.first_fail = 0x080FA000; f.wipe_snap.status = 6;
    CHECK_EQ(run(f, request(0x33, 1, {0x57, 0x49, 0x50, 0x45}), r), 1);
    check_header(r, 0x33, 1, Status::Ok, 14);
    check_bytes(r, kRspHeader, {2, 0x98, 0x00, 0x98, 0x00, 0x96, 0x00, 0x02, 0x00, 0x00, 0xA0, 0x0F, 0x08, 6});
    CHECK_EQ(f.wipes, 1);
    CHECK_EQ(f.wipe_mode, 0);                // the 4-byte form means the system reset
    CHECK_EQ(run(f, request(0x33, 2, {0x57, 0x49, 0x50, 0x45, 1}), r), 1);
    check_header(r, 0x33, 2, Status::Ok, 14);
    CHECK_EQ(f.wipes, 2);
    CHECK_EQ(f.wipe_mode, 1);
    // no payload, short, long, wrong magic (the DFU one included), bad reset byte: refused, backend not called
    CHECK_EQ(run(f, request(0x33, 3, {}), r), 1);
    check_header(r, 0x33, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x33, 4, {0x57, 0x49, 0x50}), r), 1);
    check_header(r, 0x33, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x33, 5, {0x57, 0x49, 0x50, 0x45, 0, 0}), r), 1);
    check_header(r, 0x33, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x33, 6, {0x44, 0x46, 0x55, 0x21}), r), 1);
    check_header(r, 0x33, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x33, 7, {0, 0, 0, 0}), r), 1);
    check_header(r, 0x33, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x33, 8, {0x57, 0x49, 0x50, 0x45, 2}), r), 1);
    check_header(r, 0x33, 8, Status::BadArg, 0);
    CHECK_EQ(f.wipes, 2);
    // the wipe magic does not enter DFU
    CHECK_EQ(run(f, request(0x30, 9, {0x57, 0x49, 0x50, 0x45}), r), 1);
    check_header(r, 0x30, 9, Status::BadArg, 0);
    CHECK_EQ(f.dfus, 0);
    CHECK_EQ(f.wipes, 2);
}

// FLASH_DUMP (0x34): read-only window into the native device storage, 0x080E0000..0x08100000.
// req addr(4) len(1), len 1..48; rsp addr(4) len(1) data(len). The backend only copies memory.
static void test_flash_dump() {
    Fake f; Frame r;
    // first window of the native area: 16 bytes
    CHECK_EQ(run(f, request(0x34, 1, {0x00, 0x00, 0x0E, 0x08, 16}), r), 1);
    check_header(r, 0x34, 1, Status::Ok, 5 + 16);
    check_bytes(r, kRspHeader, {0x00, 0x00, 0x0E, 0x08, 16});
    for (int i = 0; i < 16; i++) CHECK_EQ(r[kRspHeader + 5 + i], static_cast<uint8_t>((0x080E0000 + i) ^ 0x5A));
    CHECK_EQ(f.dump_calls, 1);
    CHECK_EQ(f.dump_addr, 0x080E0000u);
    // the largest window, flush with the end of the flash
    CHECK_EQ(run(f, request(0x34, 2, {0xD0, 0xFF, 0x0F, 0x08, 48}), r), 1);
    check_header(r, 0x34, 2, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0xD0, 0xFF, 0x0F, 0x08, 48});
    CHECK_EQ(f.dump_calls, 2);
    // one past the end, one below the area, zero and oversize lengths, a wrap-around: BadArg, nothing read
    CHECK_EQ(run(f, request(0x34, 3, {0xD1, 0xFF, 0x0F, 0x08, 48}), r), 1);
    check_header(r, 0x34, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x34, 4, {0xFF, 0xFF, 0x0D, 0x08, 1}), r), 1);
    check_header(r, 0x34, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x34, 5, {0x00, 0x00, 0x0E, 0x08, 0}), r), 1);
    check_header(r, 0x34, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x34, 6, {0x00, 0x00, 0x0E, 0x08, 49}), r), 1);
    check_header(r, 0x34, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x34, 7, {0xF0, 0xFF, 0xFF, 0xFF, 48}), r), 1);
    check_header(r, 0x34, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x34, 8, {0x00, 0x30, 0x00, 0x08, 16}), r), 1);   // the bootloader/app area is not offered
    check_header(r, 0x34, 8, Status::BadArg, 0);
    // wrong payload sizes
    CHECK_EQ(run(f, request(0x34, 9, {}), r), 1);
    check_header(r, 0x34, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x34, 10, {0x00, 0x00, 0x0E, 0x08}), r), 1);
    check_header(r, 0x34, 10, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x34, 11, {0x00, 0x00, 0x0E, 0x08, 16, 0}), r), 1);
    check_header(r, 0x34, 11, Status::BadLength, 0);
    CHECK_EQ(f.dump_calls, 2);
}

// --- vooc-monitor (k2/vooc-detect) ---
// FC op 4: the inline VOOC monitor, page 0 summary, pages 1 / 2 the command rows; an optional switch byte first.
// FC op 5: the guarded SuperVOOC trigger. Start needs the confirm flag (NeedConfirm, never reaching the backend), a cap
// of at most 20 s; a refused start is Busy with the summary (refusal byte) and arms no lease; an accepted one arms it.
static void test_fc_svooc_trigger() {
    Fake f; Frame r;
    int calls = f.calls;
    CHECK_EQ(run(f, request(0x32, 1, {5, 1, 0, 0}), r), 1);
    check_header(r, 0x32, 1, Status::NeedConfirm, 0);
    CHECK_EQ(run(f, request(0x32, 2, {5, 1, 3, 0}), r), 1);          // an unknown flag (allow-inline) is no confirm
    check_header(r, 0x32, 2, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 40, {5, 1, 0x21, 0}), r), 1);      // an unknown bit beside the confirm
    check_header(r, 0x32, 40, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 41, {5, 1, 4, 0}), r), 1);         // the USB-A waiver alone is no confirm either
    check_header(r, 0x32, 41, Status::NeedConfirm, 0);
    CHECK_EQ(run(f, request(0x32, 3, {5, 1, 1, 21}), r), 1);         // cap above 20 s
    check_header(r, 0x32, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 4, {5, 1, 1}), r), 1);
    check_header(r, 0x32, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 5, {5}), r), 1);
    check_header(r, 0x32, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 6, {5, 9}), r), 1);
    check_header(r, 0x32, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 7, {5, 0, 3}), r), 1);             // the status has three pages; pairs are op 3
    check_header(r, 0x32, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 42, {5, 3, 0}), r), 1);
    check_header(r, 0x32, 42, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(f.svooc_starts, 0);
    // Refused for the RAM: Busy, the summary carries the reason, no lease.
    f.svooc_refusal = k2::svooc::Refusal::NoRam;
    CHECK_EQ(run(f, request(0x32, 8, {5, 1, 1, 0}), r), 1);
    check_header(r, 0x32, 8, Status::Busy, 54);
    CHECK_EQ(r[kRspHeader + 1], static_cast<uint8_t>(k2::svooc::Refusal::NoRam));
    CHECK_EQ(f.lease_arms, 0);
    // Accepted with a 12 s cap: Ok, the lease armed once.
    f.svooc_refusal = k2::svooc::Refusal::None;
    CHECK_EQ(run(f, request(0x32, 9, {5, 1, 1, 12}), r), 1);
    check_header(r, 0x32, 9, Status::Ok, 54);
    CHECK_EQ(f.svooc_cap, 12);
    CHECK(!f.svooc_usb_a);
    // The 4-byte request is the old one: every operator parameter at its default (0x86 target 0x005, 0x82 word 0x051, no
    // closed loop, no escape).
    CHECK_EQ(f.svooc_params.i86_first, 0x005);
    CHECK_EQ(f.svooc_params.i86_esc, 0x005);
    CHECK_EQ(f.svooc_params.r82, 0x051);
    CHECK_EQ(f.svooc_params.vtarget_mv, 0);
    CHECK_EQ(f.svooc_params.esc_at_s, 0);
    CHECK_EQ(f.lease_arms, 1);
    CHECK_EQ(r[kRspHeader], static_cast<uint8_t>(k2::svooc::Stage::Wake));
    // The USB-A waiver rides the start flags (bit 2) beside the confirm and reaches the backend.
    CHECK_EQ(run(f, request(0x32, 43, {5, 1, 5, 0}), r), 1);
    check_header(r, 0x32, 43, Status::Ok, 54);
    CHECK(f.svooc_usb_a);
    CHECK_EQ(r[kRspHeader + 4] & 0x10, 0x10);                         // summary flags bit 4: waiver in use
    f.svooc_snap.report.usb_a = false; f.svooc_usb_a = false;
    // The extended start [5, 1, flags, cap_s, i86_first, i86_esc, r82, vtarget_lo, vtarget_hi, esc_at_s] (10 bytes) hands
    // the parameters to the backend as sent (the firmware clamps); the lengths in between are BadLength.
    CHECK_EQ(run(f, request(0x32, 47, {5, 1, 1, 9, 0x0F, 0x23, 0x60, 0xF8, 0x2A, 4}), r), 1);   // vtarget 0x2AF8 = 11000
    check_header(r, 0x32, 47, Status::Ok, 54);
    CHECK_EQ(f.svooc_cap, 9);
    CHECK_EQ(f.svooc_params.i86_first, 0x00F);
    CHECK_EQ(f.svooc_params.i86_esc, 0x023);
    CHECK_EQ(f.svooc_params.r82, 0x060);
    CHECK_EQ(f.svooc_params.vtarget_mv, 11000);
    CHECK_EQ(f.svooc_params.esc_at_s, 4);
    CHECK_EQ(f.lease_arms, 3);
    CHECK_EQ(run(f, request(0x32, 48, {5, 1, 1, 0, 5}), r), 1);                             // 5 bytes
    check_header(r, 0x32, 48, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 49, {5, 1, 1, 0, 5, 5, 0x51, 0, 0}), r), 1);              // 9 bytes: no esc_at_s
    check_header(r, 0x32, 49, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 51, {5, 1, 1, 0, 5, 5, 0x51, 0, 0, 0, 0}), r), 1);        // 11 bytes
    check_header(r, 0x32, 51, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 50, {5, 1, 1, 21, 5, 5, 0x51, 0, 0, 0}), r), 1);          // the cap check still holds
    check_header(r, 0x32, 50, Status::BadArg, 0);
    CHECK_EQ(f.svooc_starts, 4);
    f.lease_arms = 2;
    f.svooc_params = {};
    // The summary in the documented order.
    k2::svooc::Report &rep = f.svooc_snap.report;
    f.svooc_snap.stage = k2::svooc::Stage::Exit;
    rep.abort = k2::svooc::Abort::Overvoltage; rep.tries = 1; rep.accepted = true; rep.exit_checked = true;
    rep.exit_ok = false; rep.cap_ms = 20000; rep.elapsed_ms = 3456; rep.vbus_start_mv = 5100; rep.vbus_max_mv = 12001;
    rep.vbus_exit_mv = 9000; rep.ibus_max_ma = 7;
    rep.contract_start = k2::svooc::Contract::Own5V; rep.contract_end = k2::svooc::Contract::Other;
    rep.inline_cause = k2::pd::InlineCause::FarRd;
    f.svooc_snap.phase = k2::svooc::Phase::Ramp; f.svooc_snap.off_run = 1; f.svooc_snap.driving = true;
    k2::svooc::Log &lg = f.svooc_snap.log;
    lg.commands = 30; lg.replies = 29; lg.missed = 1; lg.cut = 0; lg.partials = 2; lg.pairs_total = 31; lg.last_cmd = 0x82;
    lg.n = 18;
    for (unsigned i = 0; i < 18; i++) f.svooc_rows[i] = {static_cast<uint8_t>(0x80 + i), static_cast<uint16_t>(0x100 + i),
                                                         static_cast<uint16_t>(500 + 25 * i), static_cast<uint16_t>(5000 + i)};
    CHECK_EQ(run(f, request(0x32, 10, {5, 0, 0}), r), 1);
    check_header(r, 0x32, 10, Status::Ok, 54);
    check_bytes(r, kRspHeader, {static_cast<uint8_t>(k2::svooc::Stage::Exit), 0, static_cast<uint8_t>(k2::svooc::Abort::Overvoltage),
                                1, 0x0B, static_cast<uint8_t>(k2::svooc::Phase::Ramp), 1, 0x82,
                                30, 0, 29, 0, 1, 0, 0, 0, 2, 0, 31, 0, 18,
                                0x20, 0x4E, 0x80, 0x0D, 0xEC, 0x13, 0xE1, 0x2E, 0x28, 0x23, 7, 0, 1, 2, 5,
                                // appended (36..44): the effective parameters i86_first i86_esc r82 vtarget(2) esc_at_s,
                                // the escape state, when it was sent (u16): defaults and "off" here
                                0x05, 0x05, 0x51, 0, 0, 0, 0, 0, 0});
    // Parameters and escape outcome in the appended bytes.
    f.svooc_snap.params.i86_first = 0x00F; f.svooc_snap.params.i86_esc = 0x023; f.svooc_snap.params.r82 = 0x060;
    f.svooc_snap.params.vtarget_mv = 9000; f.svooc_snap.params.esc_at_s = 3;
    f.svooc_snap.escape = k2::svooc::Escape::Got86; f.svooc_snap.escape_t_ms = 3044;
    CHECK_EQ(run(f, request(0x32, 52, {5, 0, 0}), r), 1);
    check_header(r, 0x32, 52, Status::Ok, 54);
    check_bytes(r, kRspHeader + 36, {0x0F, 0x23, 0x60, 0x28, 0x23, 3, 3, 0xE4, 0x0B});
    f.svooc_snap.params = {}; f.svooc_snap.escape = k2::svooc::Escape::Off; f.svooc_snap.escape_t_ms = 0;
    // The diagnostics (45..53): edges(u16, saturates) last_edge_ms(u16) poll_gap_max_ms(u16) rec_edges(u16) rec_end(u8).
    lg.edges = 70000; lg.last_edge_ms = 3351; rep.poll_gap_max_ms = 212;
    f.svooc_snap.rec_edges = 4096; f.svooc_snap.rec_end = 1;
    CHECK_EQ(run(f, request(0x32, 53, {5, 0, 0}), r), 1);
    check_header(r, 0x32, 53, Status::Ok, 54);
    check_bytes(r, kRspHeader + 45, {0xFF, 0xFF, 0x17, 0x0D, 0xD4, 0x00, 0x00, 0x10, 1});
    lg.edges = 0; lg.last_edge_ms = 0; rep.poll_gap_max_ms = 0; f.svooc_snap.rec_edges = 0; f.svooc_snap.rec_end = 0;
    // Status page 1, the timing diagnostics (15 bytes): the main loop's worst stage since the wake, stall_us(u32)
    // at_ms(u16) stage(u8, k2::stage::Id) ticked_ms(u16), then who let D- go after the replies: timer loop edge (u16 each).
    f.svooc_snap.stall = {k2::stage::Id::UiTick, 169123, 3405, 168};
    f.svooc_snap.rel_timer = 70; f.svooc_snap.rel_loop = 1; f.svooc_snap.rel_edge = 70000;
    CHECK_EQ(run(f, request(0x32, 54, {5, 0, 1}), r), 1);
    check_header(r, 0x32, 54, Status::Ok, 15);
    check_bytes(r, kRspHeader, {0xA3, 0x94, 0x02, 0x00, 0x4D, 0x0D, static_cast<uint8_t>(k2::stage::Id::UiTick), 0xA8, 0x00,
                                70, 0, 1, 0, 0xFF, 0xFF});
    f.svooc_snap.stall = {}; f.svooc_snap.rel_timer = f.svooc_snap.rel_loop = f.svooc_snap.rel_edge = 0;
    CHECK_EQ(run(f, request(0x32, 55, {5, 0, 3}), r), 1);             // no fourth page
    check_header(r, 0x32, 55, Status::BadArg, 0);
    // The phone and probe profiles ride the start flags (bit 3 and bit 4 of the byte, beside the confirm); both together
    // are BadArg. They reach the backend in Params::profile; the extended request still carries the numbers.
    CHECK_EQ(run(f, request(0x32, 56, {5, 1, 0x09, 0}), r), 1);
    check_header(r, 0x32, 56, Status::Ok, 54);
    CHECK(f.svooc_params.profile == k2::svooc::Profile::Phone);
    CHECK_EQ(run(f, request(0x32, 57, {5, 1, 0x11, 0}), r), 1);
    check_header(r, 0x32, 57, Status::Ok, 54);
    CHECK(f.svooc_params.profile == k2::svooc::Profile::Probe);
    CHECK_EQ(run(f, request(0x32, 58, {5, 1, 0x19, 0}), r), 1);
    check_header(r, 0x32, 58, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 59, {5, 1, 0x09, 7, 0x6D, 0x3F, 0x51, 0, 0, 0}), r), 1);
    check_header(r, 0x32, 59, Status::Ok, 54);
    CHECK(f.svooc_params.profile == k2::svooc::Profile::Phone);
    CHECK_EQ(f.svooc_params.i86_esc, 0x03F);
    CHECK_EQ(run(f, request(0x32, 60, {5, 1, 0x01, 0}), r), 1);                  // no profile flag: the fixed one again
    check_header(r, 0x32, 60, Status::Ok, 54);
    CHECK(f.svooc_params.profile == k2::svooc::Profile::Fixed);
    f.lease_arms = 2; f.svooc_params = {};                                       // as before this block: the closing check counts two
    // Status page 2, the 0x86 asks: profile(1) ceiling_word(2) n(1) { t_ms(2) word(2) polls_after(1) } x n.
    f.svooc_snap.params.profile = k2::svooc::Profile::Probe;
    f.svooc_snap.ceiling_word = 0x03F;
    f.svooc_snap.n_asks = 2;
    f.svooc_snap.asks[0] = {1771, 0x00F, 40};
    f.svooc_snap.asks[1] = {3850, 0x028, 255};
    CHECK_EQ(run(f, request(0x32, 61, {5, 0, 2}), r), 1);
    check_header(r, 0x32, 61, Status::Ok, 4 + 2 * 5);
    check_bytes(r, kRspHeader, {2, 0x3F, 0x00, 2, 0xEB, 0x06, 0x0F, 0x00, 40, 0x0A, 0x0F, 0x28, 0x00, 255});
    f.svooc_snap.params.profile = k2::svooc::Profile::Fixed; f.svooc_snap.ceiling_word = 0; f.svooc_snap.n_asks = 0;
    CHECK_EQ(run(f, request(0x32, 62, {5, 0, 2}), r), 1);
    check_header(r, 0x32, 62, Status::Ok, 4);
    check_bytes(r, kRspHeader, {0, 0, 0, 0});
    // Log pages [5, 3, from_lo, from_hi]: kept(2) from(2) n(1) { cmd word(2) t_ms(2) vbus_mv(2) } x n, 7 per page.
    CHECK_EQ(run(f, request(0x32, 11, {5, 3, 0, 0}), r), 1);
    check_header(r, 0x32, 11, Status::Ok, 5 + 7 * 7);
    check_bytes(r, kRspHeader, {18, 0, 0, 0, 7,
                                0x80, 0x00, 0x01, 0xF4, 0x01, 0x88, 0x13,     // cmd 80 word 100 t 500 ms vbus 5000
                                0x81, 0x01, 0x01, 0x0D, 0x02, 0x89, 0x13});   // cmd 81 word 101 t 525 ms vbus 5001
    CHECK_EQ(run(f, request(0x32, 12, {5, 3, 14, 0}), r), 1);                 // from 14: the last 4
    check_header(r, 0x32, 12, Status::Ok, 5 + 7 * 4);
    check_bytes(r, kRspHeader, {18, 0, 14, 0, 4, 0x8E, 0x0E, 0x01});
    CHECK_EQ(run(f, request(0x32, 13, {5, 3, 18, 0}), r), 1);                 // at the end: an empty page, not an error
    check_header(r, 0x32, 13, Status::Ok, 5);
    check_bytes(r, kRspHeader, {18, 0, 18, 0, 0});
    CHECK_EQ(run(f, request(0x32, 44, {5, 3, 0x00, 0x02}), r), 1);            // from 512 > kept
    check_header(r, 0x32, 44, Status::Ok, 5);
    check_bytes(r, kRspHeader, {18, 0, 0, 2, 0});
    // A long run: kept 512 (the summary saturates its u8 count at 255), the last page holds the last 1 pair.
    lg.n = 512; lg.pairs_total = 700;
    for (unsigned i = 0; i < 512; i++) f.svooc_rows[i] = {static_cast<uint8_t>(i), static_cast<uint16_t>(i), static_cast<uint16_t>(i), 5000};
    CHECK_EQ(run(f, request(0x32, 45, {5, 0, 0}), r), 1);
    CHECK_EQ(r[kRspHeader + 20], 255);
    CHECK_EQ(run(f, request(0x32, 46, {5, 3, 0xFF, 0x01}), r), 1);            // from 511
    check_header(r, 0x32, 46, Status::Ok, 5 + 7);
    check_bytes(r, kRspHeader, {0x00, 0x02, 0xFF, 0x01, 1, 0xFF});
    lg.n = 18; lg.pairs_total = 31;
    // Stop.
    CHECK_EQ(run(f, request(0x32, 14, {5, 2}), r), 1);
    check_header(r, 0x32, 14, Status::Ok, 54);
    CHECK_EQ(f.svooc_stops, 1);
    CHECK_EQ(r[kRspHeader + 2], static_cast<uint8_t>(k2::svooc::Abort::Stopped));
    CHECK_EQ(f.lease_arms, 2);   // the plain start and the USB-A start armed it once each; the reads and the stop did not
}

// While the SuperVOOC trigger holds D+/D- (backend.lines_locked()), every remote op that drives or claims D+/D-, the
// sniffer or the output load is Busy before the backend sees it: fc scan / trigger, the vooc monitor switch, lab sniff
// arm / cancel / selftest (refusal byte Svooc), lab load, the UFCS probe, the FcScan action. Reads, fc reset, the
// trigger's own ops and stop still pass.
static void test_lines_locked_by_the_svooc_trigger() {
    Fake f; Frame r;
    f.locked = true;
    const int calls = f.calls;
    struct Case { std::vector<uint8_t> req; uint8_t cmd; };
    const auto request = [](uint8_t cmd, uint8_t seq, const std::vector<uint8_t> &payload) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
        v.insert(v.end(), payload.begin(), payload.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    const Case refused[] = {
        {{2, 1}, 0x32},                       // fc scan, confirmed
        {{3, 0, 0x88, 0x13, 0}, 0x32},        // fc trigger qc2 5000 mV
        {{4, 0, 1}, 0x32},                    // vooc monitor on
        {{4, 0, 0}, 0x32},                    // vooc monitor off
        {{1, 1}, 0x51},                       // lab sniff arm
        {{1, 0}, 0x51},                       // lab sniff cancel
        {{1, 3, 1}, 0x51},                    // lab sniff selftest
        {{2, 1, 10, 0}, 0x51},                // lab listen start (Rd on the CC line)
        {{0, 50, 10, 0, 1}, 0x51},            // lab load (a load on the output)
        {{kUfcsProbe}, 0x52},                 // UFCS probe
        {{kActionFcScan, 1}, 0x06},           // the FcScan action
    };
    uint8_t seq = 1;
    for (const Case &c : refused) {
        CHECK_EQ(run(f, request(c.cmd, seq, c.req), r), 1);
        CHECK_EQ(r[4], static_cast<uint8_t>(Status::Busy));
        if (r[4] != static_cast<uint8_t>(Status::Busy)) std::printf("  not refused: cmd 0x%02X op %u\n", c.cmd, c.req[0]);
        ++seq;
    }
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(f.lease_arms, 0);
    // lab sniff names the trigger in its refusal byte
    CHECK_EQ(run(f, request(0x51, 40, {1, 1}), r), 1);
    check_header(r, 0x51, 40, Status::Busy, 1);
    CHECK_EQ(r[kRspHeader], static_cast<uint8_t>(SniffRefusal::Svooc));
    // still open: fc status and reset, the vooc read, the trigger's status and stop, lab sniff status, UFCS status / stop
    const Case open[] = {
        {{0}, 0x32}, {{1}, 0x32}, {{4, 0}, 0x32}, {{5, 0, 0}, 0x32}, {{5, 2}, 0x32},
        {{1, 2}, 0x51}, {{2, 2}, 0x51}, {{2, 0}, 0x51}, {{kUfcsStatus}, 0x52}, {{kUfcsStop}, 0x52},
    };
    for (const Case &c : open) {
        CHECK_EQ(run(f, request(c.cmd, seq, c.req), r), 1);
        CHECK_EQ(r[4], static_cast<uint8_t>(Status::Ok));
        if (r[4] != static_cast<uint8_t>(Status::Ok)) std::printf("  refused: cmd 0x%02X op %u\n", c.cmd, c.req[0]);
        ++seq;
    }
    // unlocked: the sniff arm reaches the backend again
    f.locked = false;
    CHECK_EQ(run(f, request(0x51, 60, {1, 1}), r), 1);
    CHECK_EQ(f.sniff_sub, 1);
}

static void test_fc_vooc_monitor() {
    Fake f; Frame r;
    k2::vooc::Summary &s = f.vooc_snap.s;
    f.vooc_snap.enabled = true; f.vooc_snap.running = true;
    s.sessions = 2; s.wakes = 1; s.partials = 3; s.edges = 0x01020304; s.frames = 111; s.pairs = 55;
    s.active = true; s.handshake = true; s.hs_pairs = 26; s.ident = 0xA8; s.ident_reply = 0x00D;
    s.r82_last = 0x52; s.r82_min = 0x4C; s.r82_max = 0x7F; s.r82_n = 18;
    s.p82_last_us = 43980; s.p82_sum_us = 16 * 46230; s.p82_n = 16; s.other = 5;
    s.ncmds = 10;
    for (unsigned i = 0; i < 10; i++) s.cmds[i] = {static_cast<uint8_t>(0x80 + 2 * i), static_cast<uint16_t>(i + 1), static_cast<uint16_t>(0x100 + i)};
    // Page 0, no switch: 57 bytes in the documented order.
    CHECK_EQ(run(f, request(0x32, 1, {4, 0}), r), 1);
    check_header(r, 0x32, 1, Status::Ok, 57);
    check_bytes(r, kRspHeader, {0x0F, 2, 0, 1, 0, 3, 0, 0x04, 0x03, 0x02, 0x01, 111, 0, 0, 0, 55, 0, 0, 0,
                                26, 0xA8, 0x0D, 0x00, 0x52, 0, 0x4C, 0, 0x7F, 0, 18, 0,
                                0xCC, 0xAB, 0, 0, 0x96, 0xB4, 0, 0, 16, 0, 10, 5, 0,
                                0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                0, 0, 0});
    CHECK_EQ(f.vooc_set, 2);
    // The edge-storm guard: paused (flags bit4), storms, the last storm's interrupts and ms, the retry wait.
    f.vooc_snap.guard = {true, 3, 33, 1, 4321};
    CHECK_EQ(run(f, request(0x32, 11, {4, 0}), r), 1);
    check_header(r, 0x32, 11, Status::Ok, 57);
    CHECK_EQ(r[kRspHeader] & 0x10, 0x10);
    check_bytes(r, kRspHeader + 44, {3, 0, 33, 0, 1, 0, 0xE1, 0x10, 0, 0});
    f.vooc_snap.guard = {};
    // A stalled session: the polled command and the silent count follow the guard block; flags bit5 = stalled
    // (the firmware's threshold, k2::vooc::kStallPolls). Below it the bytes are the same and the bit stays clear.
    s.stall_cmd = 0x88; s.stall_n = 277;
    CHECK_EQ(run(f, request(0x32, 12, {4, 0}), r), 1);
    check_header(r, 0x32, 12, Status::Ok, 57);
    CHECK_EQ(r[kRspHeader] & 0x2F, 0x2F);
    check_bytes(r, kRspHeader + 54, {0x88, 0x15, 0x01});
    s.stall_n = 15;
    CHECK_EQ(run(f, request(0x32, 13, {4, 0}), r), 1);
    CHECK_EQ(r[kRspHeader] & 0x20, 0);
    check_bytes(r, kRspHeader + 54, {0x88, 15, 0});
    s.stall_cmd = 0; s.stall_n = 0;
    // Page 1: rows 0-7; page 2: rows 8-9.
    CHECK_EQ(run(f, request(0x32, 2, {4, 1}), r), 1);
    check_header(r, 0x32, 2, Status::Ok, 1 + 5 * 8);
    check_bytes(r, kRspHeader, {8, 0x80, 1, 0, 0x00, 0x01, 0x82, 2, 0, 0x01, 0x01});
    CHECK_EQ(run(f, request(0x32, 3, {4, 2}), r), 1);
    check_header(r, 0x32, 3, Status::Ok, 1 + 5 * 2);
    check_bytes(r, kRspHeader, {2, 0x90, 9, 0, 0x08, 0x01, 0x92, 10, 0, 0x09, 0x01});
    // The switch: off, then on; flags bit0 follows.
    CHECK_EQ(run(f, request(0x32, 4, {4, 0, 0}), r), 1);
    check_header(r, 0x32, 4, Status::Ok, 57);
    CHECK_EQ(f.vooc_set, 0);
    CHECK_EQ(r[kRspHeader] & 1, 0);
    CHECK_EQ(run(f, request(0x32, 5, {4, 1, 1}), r), 1);
    CHECK_EQ(f.vooc_set, 1);
    // An empty table: page 2 answers n = 0.
    s.ncmds = 0;
    CHECK_EQ(run(f, request(0x32, 6, {4, 2}), r), 1);
    check_header(r, 0x32, 6, Status::Ok, 1);
    // Bad page, bad switch, bad lengths never reach the backend.
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x32, 7, {4, 3}), r), 1);
    check_header(r, 0x32, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 8, {4, 0, 2}), r), 1);
    check_header(r, 0x32, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x32, 9, {4}), r), 1);
    check_header(r, 0x32, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x32, 10, {4, 0, 1, 0}), r), 1);
    check_header(r, 0x32, 10, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
}
// --- end vooc-monitor ---

// BOOT_INFO (0x35): part 0 = the K2B1 text in 48-byte chunks (rendered at offset 0 only), part 1 = 9-byte power samples, 5 per reply.
// UFCS (0x52): status block, field get / set with range check, reset / probe / stop, blob read in chunks.
static void test_ufcs() {
    Fake f; Frame r;
    const auto &d1 = k2::ufcs::kFields[1];                 // any field with a real range
    f.ufcs_state = {2, 4, 2, 0, 0};
    f.ufcs_blob.resize(100);
    for (size_t i = 0; i < f.ufcs_blob.size(); i++) f.ufcs_blob[i] = uint8_t(i + 1);
    // status: state verdict class start blob_len(2) nfields
    CHECK_EQ(run(f, request(0x52, 1, {0}), r), 1);
    check_header(r, 0x52, 1, Status::Ok, 7);
    check_bytes(r, kRspHeader, {2, 4, 2, 0, 100, 0, uint8_t(k2::ufcs::kFieldCount)});
    // get: field value lo hi def (u32 le), 17 bytes
    f.ufcs_vals[1] = d1.def;
    CHECK_EQ(run(f, request(0x52, 2, {1, 1}), r), 1);
    check_header(r, 0x52, 2, Status::Ok, 17);
    CHECK_EQ(r[kRspHeader], 1);
    CHECK_EQ(r[kRspHeader + 1], uint8_t(d1.def));
    CHECK_EQ(r[kRspHeader + 5], uint8_t(d1.lo));
    CHECK_EQ(r[kRspHeader + 9], uint8_t(d1.hi));
    CHECK_EQ(r[kRspHeader + 13], uint8_t(d1.def));
    // get: bad field, bad length
    CHECK_EQ(run(f, request(0x52, 3, {1, uint8_t(k2::ufcs::kFieldCount)}), r), 1);
    check_header(r, 0x52, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x52, 4, {1}), r), 1);
    check_header(r, 0x52, 4, Status::BadLength, 0);
    // set: in range is stored and echoed
    CHECK_EQ(run(f, request(0x52, 5, {2, 1, uint8_t(d1.hi), 0, 0, 0}), r), 1);
    check_header(r, 0x52, 5, Status::Ok, 17);
    CHECK_EQ(f.ufcs_vals[1], d1.hi);
    CHECK_EQ(r[kRspHeader + 1], uint8_t(d1.hi));
    // set: out of range (hi + 1 as u32) is BadArg and not stored
    const uint32_t bad = d1.hi + 1;
    CHECK_EQ(run(f, request(0x52, 6, {2, 1, uint8_t(bad), uint8_t(bad >> 8), uint8_t(bad >> 16), uint8_t(bad >> 24)}), r), 1);
    check_header(r, 0x52, 6, Status::BadArg, 0);
    CHECK_EQ(f.ufcs_vals[1], d1.hi);
    CHECK_EQ(run(f, request(0x52, 7, {2, 1, 0}), r), 1);
    check_header(r, 0x52, 7, Status::BadLength, 0);
    // set while the backend is busy
    f.ufcs_busy = Status::Busy;
    CHECK_EQ(run(f, request(0x52, 8, {2, 1, uint8_t(d1.lo), 0, 0, 0}), r), 1);
    check_header(r, 0x52, 8, Status::Busy, 0);
    f.ufcs_busy = Status::Ok;
    // ops: reset(3) probe(4) stop(5) reach the backend and answer with the status block
    CHECK_EQ(run(f, request(0x52, 9, {3}), r), 1);
    check_header(r, 0x52, 9, Status::Ok, 7);
    CHECK_EQ(run(f, request(0x52, 10, {4}), r), 1);
    CHECK_EQ(run(f, request(0x52, 11, {5}), r), 1);
    CHECK_EQ(f.ufcs_ops.size(), size_t(3));
    CHECK_EQ(f.ufcs_ops[0], 3); CHECK_EQ(f.ufcs_ops[1], 4); CHECK_EQ(f.ufcs_ops[2], 5);
    f.ufcs_busy = Status::Busy;
    CHECK_EQ(run(f, request(0x52, 12, {4}), r), 1);
    check_header(r, 0x52, 12, Status::Busy, 0);
    f.ufcs_busy = Status::Ok;
    CHECK_EQ(run(f, request(0x52, 13, {4, 0}), r), 1);
    check_header(r, 0x52, 13, Status::BadLength, 0);
    // unknown op
    CHECK_EQ(run(f, request(0x52, 14, {9}), r), 1);
    check_header(r, 0x52, 14, Status::BadArg, 0);
    // read: chunk 0 = 48 bytes, chunk at 96 = 4 bytes, the end offset is empty, past it BadArg
    CHECK_EQ(run(f, request(0x52, 15, {6, 0, 0}), r), 1);
    check_header(r, 0x52, 15, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 100, 0, 48, 1, 2});
    CHECK_EQ(r[kRspHeader + 5 + 47], 48);
    CHECK_EQ(run(f, request(0x52, 16, {6, 96, 0}), r), 1);
    check_header(r, 0x52, 16, Status::Ok, 5 + 4);
    check_bytes(r, kRspHeader, {96, 0, 100, 0, 4, 97, 98, 99, 100});
    CHECK_EQ(run(f, request(0x52, 17, {6, 100, 0}), r), 1);
    check_header(r, 0x52, 17, Status::Ok, 5);
    // info: the backend's answers as they are, no argument
    f.ufcs_answers.assign(43, 7);
    CHECK_EQ(run(f, request(0x52, 18, {7}), r), 1);
    check_header(r, 0x52, 18, Status::Ok, 43);
    const size_t ops = f.ufcs_ops.size();
    CHECK_EQ(f.ufcs_asks.empty(), true);   // a read asks nothing
    CHECK_EQ(run(f, request(0x52, 19, {7, 4}), r), 1);   // the first four are asked
    check_header(r, 0x52, 19, Status::Ok, 43);
    CHECK_EQ(run(f, request(0x52, 19, {7, 6}), r), 1);   // all
    CHECK_EQ(f.ufcs_ops.size(), ops); CHECK_EQ(f.ufcs_asks == (std::vector<uint8_t>{4, 6}), true);
    f.ufcs_busy = Status::Busy;
    CHECK_EQ(run(f, request(0x52, 19, {7, 1}), r), 1);
    check_header(r, 0x52, 19, Status::Busy, 0);
    f.ufcs_busy = Status::Ok;
    for (const uint8_t n : {uint8_t(0), uint8_t(7)}) {
        CHECK_EQ(run(f, request(0x52, 19, {7, n}), r), 1);
        check_header(r, 0x52, 19, Status::BadArg, 0);
    }
    CHECK_EQ(run(f, request(0x52, 19, {7, 1, 1}), r), 1);
    check_header(r, 0x52, 19, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x52, 18, {6, 101, 0}), r), 1);
    check_header(r, 0x52, 18, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x52, 19, {6, 0}), r), 1);
    check_header(r, 0x52, 19, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x52, 20, {}), r), 1);
    check_header(r, 0x52, 20, Status::BadLength, 0);
    // encoder: a bad field encodes to nothing
    uint8_t tmp[32];
    CHECK_EQ(k2::remote::encode_ufcs_field(std::span<uint8_t>(tmp), uint8_t(k2::ufcs::kFieldCount), 0), size_t(0));
}

// PD_STRESS (0x55): status block, start with the confirm flag and defaults, chunked result read, stop.
static void test_pd_stress() {
    Fake f; Frame r;
    f.ps_info = {2, 0, 0, 3, 7, 4, 1, 0x0102, 0x0A0B0C0D, 0x00000FA0, 0};
    f.ps_blob.resize(100);
    for (size_t i = 0; i < f.ps_blob.size(); i++) f.ps_blob[i] = uint8_t(i + 1);
    // status: state stop start seq_idx seq_total seq_cur reboots transitions(2) elapsed_ms(4) score_cp(4) blob_len(2)
    CHECK_EQ(run(f, request(0x55, 1, {0}), r), 1);
    check_header(r, 0x55, 1, Status::Ok, 19);
    check_bytes(r, kRspHeader, {2, 0, 0, 3, 7, 4, 1, 0x02, 0x01, 0x0D, 0x0C, 0x0B, 0x0A, 0xA0, 0x0F, 0, 0, 100, 0});
    CHECK_EQ(run(f, request(0x55, 2, {0, 0}), r), 1);
    check_header(r, 0x55, 2, Status::BadLength, 0);
    // start without the confirm flag is refused before the backend sees it
    CHECK_EQ(run(f, request(0x55, 3, {1, 0xFF, 0x07, 100, 0, 0, 0x10, 0x0E, 0xB0, 0x04, 0}), r), 1);
    check_header(r, 0x55, 3, Status::NeedConfirm, 0);
    CHECK_EQ(f.ps_starts.size(), size_t(0));
    // start with it: the options reach the backend in their wire order
    CHECK_EQ(run(f, request(0x55, 4, {1, 0xFF, 0x07, 100, 0, 2, 0x10, 0x0E, 0xB0, 0x04, kPdFlagConfirm}), r), 1);
    check_header(r, 0x55, 4, Status::Ok, 19);
    CHECK_EQ(f.ps_starts.size(), size_t(1));
    CHECK_EQ(f.ps_starts[0].mask, 0x07FF); CHECK_EQ(f.ps_starts[0].cycles_pct, 100); CHECK_EQ(f.ps_starts[0].pace, 2);
    CHECK_EQ(f.ps_starts[0].max_s, 0x0E10); CHECK_EQ(f.ps_starts[0].max_trans, 0x04B0); CHECK_EQ(f.ps_starts[0].flags, kPdFlagConfirm);
    // a refusal by the session (ports busy) is Busy; any other refusal is Ok with the code in `start`
    f.ps_start_status = Status::Busy;
    CHECK_EQ(run(f, request(0x55, 5, {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, kPdFlagConfirm}), r), 1);
    check_header(r, 0x55, 5, Status::Busy, 0);
    f.ps_start_status = Status::Ok;
    f.ps_info.start = 2;
    CHECK_EQ(run(f, request(0x55, 6, {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, kPdFlagConfirm}), r), 1);
    check_header(r, 0x55, 6, Status::Ok, 19);
    CHECK_EQ(r[kRspHeader + 2], 2);
    // bad pace, bad flags, bad length
    CHECK_EQ(run(f, request(0x55, 7, {1, 0, 0, 0, 0, 3, 0, 0, 0, 0, kPdFlagConfirm}), r), 1);
    check_header(r, 0x55, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x55, 8, {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80 | kPdFlagConfirm}), r), 1);
    check_header(r, 0x55, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x55, 9, {1, 0, 0}), r), 1);
    check_header(r, 0x55, 9, Status::BadLength, 0);
    // stop reaches the backend even while the ports are busy (it is the way out of a run)
    f.ports_busy_value = true;
    CHECK_EQ(run(f, request(0x55, 10, {3}), r), 1);
    check_header(r, 0x55, 10, Status::Ok, 19);
    CHECK_EQ(f.ps_stops, 1);
    f.ports_busy_value = false;
    // read: chunk 0 = 48 bytes, the tail is 4, the end offset is empty, past it BadArg
    CHECK_EQ(run(f, request(0x55, 11, {2, 0, 0}), r), 1);
    check_header(r, 0x55, 11, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 100, 0, 48, 1, 2});
    CHECK_EQ(run(f, request(0x55, 12, {2, 96, 0}), r), 1);
    check_header(r, 0x55, 12, Status::Ok, 5 + 4);
    check_bytes(r, kRspHeader, {96, 0, 100, 0, 4, 97, 98, 99, 100});
    CHECK_EQ(run(f, request(0x55, 13, {2, 100, 0}), r), 1);
    check_header(r, 0x55, 13, Status::Ok, 5);
    CHECK_EQ(run(f, request(0x55, 14, {2, 101, 0}), r), 1);
    check_header(r, 0x55, 14, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x55, 15, {9}), r), 1);
    check_header(r, 0x55, 15, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x55, 16, {}), r), 1);
    check_header(r, 0x55, 16, Status::BadLength, 0);
}

// PD_SPEC (0x5A): the PD Spec Check's status block, start (families + confirm), the result blob in 48-byte chunks, stop.
static void test_pd_spec() {
    Fake f; Frame r;
    f.pc_info = {1, 0, 0, 2, 5, 9, 0x3F, 3, 40, 6, 1, 0x0102, 0x0304, 0, 3, 7, 1};
    f.pc_blob.resize(70);
    for (size_t i = 0; i < f.pc_blob.size(); i++) f.pc_blob[i] = uint8_t(i + 1);
    // status: state stop start family item items families fails passes skips flags score(2) elapsed_s(2) blob_len(2) save seen chained
    CHECK_EQ(run(f, request(0x5A, 1, {0}), r), 1);
    check_header(r, 0x5A, 1, Status::Ok, 20);
    check_bytes(r, kRspHeader, {1, 0, 0, 2, 5, 9, 0x3F, 3, 40, 6, 1, 0x02, 0x01, 0x04, 0x03, 70, 0, 3, 7, 1});
    CHECK_EQ(run(f, request(0x5A, 2, {0, 0}), r), 1);
    check_header(r, 0x5A, 2, Status::BadLength, 0);
    // start without the confirm flag is refused before the backend sees it
    CHECK_EQ(run(f, request(0x5A, 3, {1, 0x30, 0}), r), 1);
    check_header(r, 0x5A, 3, Status::NeedConfirm, 0);
    CHECK_EQ(f.pc_starts.size(), size_t(0));
    // with it: the family mask reaches the backend
    CHECK_EQ(run(f, request(0x5A, 4, {1, 0x30, kPdFlagConfirm}), r), 1);
    check_header(r, 0x5A, 4, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.size(), size_t(1));
    CHECK_EQ(f.pc_starts[0].families, 0x30); CHECK_EQ(f.pc_starts[0].flags, kPdFlagConfirm);
    // a busy port is Busy; any other refusal is Ok with the code in `start`
    f.pc_start_status = Status::Busy;
    CHECK_EQ(run(f, request(0x5A, 5, {1, 0, kPdFlagConfirm}), r), 1);
    check_header(r, 0x5A, 5, Status::Busy, 0);
    f.pc_start_status = Status::Ok;
    f.pc_info.start = 3;
    CHECK_EQ(run(f, request(0x5A, 6, {1, 0, kPdFlagConfirm}), r), 1);
    check_header(r, 0x5A, 6, Status::Ok, 20);
    CHECK_EQ(r[kRspHeader + 2], 3);
    // the full 20 mV sweep option rides in the flags
    CHECK_EQ(run(f, request(0x5A, 12, {1, 0x02, uint8_t(kPdFlagConfirm | kPdSpecFlagFull20)}), r), 1);
    check_header(r, 0x5A, 12, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.back().flags, kPdFlagConfirm | kPdSpecFlagFull20);
    // a family bit past the last family, an unknown flag, a wrong length
    CHECK_EQ(run(f, request(0x5A, 7, {1, 0x40, kPdFlagConfirm}), r), 1);
    check_header(r, 0x5A, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 8, {1, 0, 0x80 | kPdFlagConfirm}), r), 1);
    check_header(r, 0x5A, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 9, {1, 0}), r), 1);
    check_header(r, 0x5A, 9, Status::BadLength, 0);
    CHECK_EQ(f.pc_starts.size(), size_t(4));
    // the 1.4 form: the u16 family mask (kFamNew in the high byte) and the cable pick; the old 3-byte form keeps the default cable
    CHECK_EQ(run(f, request(0x5A, 13, {1, 0xC3, kPdFlagConfirm, 0x9F, 4}), r), 1);
    check_header(r, 0x5A, 13, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.size(), size_t(5));
    CHECK_EQ(f.pc_starts.back().families, 0x9FC3); CHECK_EQ(f.pc_starts.back().cable, 4);
    CHECK_EQ(f.pc_starts[3].cable, 0);
    CHECK_EQ(run(f, request(0x5A, 14, {1, 0, kPdFlagConfirm, 0, 0}), r), 1);   // all families, the default cable
    check_header(r, 0x5A, 14, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.back().families, 0);
    CHECK_EQ(run(f, request(0x5A, 15, {1, 0, kPdFlagConfirm, 0x60, 0}), r), 1);   // a bit past the last family
    check_header(r, 0x5A, 15, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 16, {1, 0, kPdFlagConfirm, 0}), r), 1);
    check_header(r, 0x5A, 16, Status::BadLength, 0);
    CHECK_EQ(f.pc_starts.size(), size_t(6));
    // flag bit 2 (the retired any-list override) is unknown now, as is bit 4: BadArg, no START reaches the backend
    CHECK_EQ(run(f, request(0x5A, 17, {1, 0x02, uint8_t(kPdFlagConfirm | 0x04)}), r), 1);
    check_header(r, 0x5A, 17, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 18, {1, 0, uint8_t(kPdFlagConfirm | 0x20)}), r), 1);
    check_header(r, 0x5A, 18, Status::BadArg, 0);
    CHECK_EQ(f.pc_starts.size(), size_t(6));
    // bit 3: the phone preset rides in the flags
    CHECK_EQ(run(f, request(0x5A, 19, {1, 0x02, uint8_t(kPdFlagConfirm | kPdSpecFlagPhone)}), r), 1);
    check_header(r, 0x5A, 19, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.back().flags, kPdFlagConfirm | kPdSpecFlagPhone);
    f.pc_starts.pop_back();
    // bit 4: judge every unlock in turn
    CHECK_EQ(run(f, request(0x5A, 19, {1, 0x02, uint8_t(kPdFlagConfirm | kPdSpecFlagUnlocks)}), r), 1);
    check_header(r, 0x5A, 19, Status::Ok, 20);
    CHECK_EQ(f.pc_starts.back().flags, kPdFlagConfirm | kPdSpecFlagUnlocks);
    f.pc_starts.pop_back();
    // stop reaches the backend even while the ports are busy
    f.ports_busy_value = true;
    CHECK_EQ(run(f, request(0x5A, 10, {3}), r), 1);
    check_header(r, 0x5A, 10, Status::Ok, 20);
    CHECK_EQ(f.pc_stops, 1);
    f.ports_busy_value = false;
    // read: chunk 0 = 48 bytes, the tail 22, the end empty, past it BadArg
    CHECK_EQ(run(f, request(0x5A, 11, {2, 0, 0}), r), 1);
    check_header(r, 0x5A, 11, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 70, 0, 48, 1, 2});
    CHECK_EQ(run(f, request(0x5A, 12, {2, 48, 0}), r), 1);
    check_header(r, 0x5A, 12, Status::Ok, 5 + 22);
    check_bytes(r, kRspHeader, {48, 0, 70, 0, 22, 49, 50});
    CHECK_EQ(run(f, request(0x5A, 13, {2, 70, 0}), r), 1);
    check_header(r, 0x5A, 13, Status::Ok, 5);
    CHECK_EQ(run(f, request(0x5A, 14, {2, 71, 0}), r), 1);
    check_header(r, 0x5A, 14, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 15, {9}), r), 1);
    check_header(r, 0x5A, 15, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 16, {}), r), 1);
    check_header(r, 0x5A, 16, Status::BadLength, 0);
    // saved runs: op 4 reads card no's run file (0 = the newest), total 0 when it keeps none
    f.pc_saved = {{3, std::vector<uint8_t>(60, 0xA3)}, {7, std::vector<uint8_t>(20, 0xB7)}};
    f.pc_saved_newest = 7;
    CHECK_EQ(run(f, request(0x5A, 20, {4, 3, 0, 48, 0}), r), 1);
    check_header(r, 0x5A, 20, Status::Ok, 5 + 12);
    check_bytes(r, kRspHeader, {48, 0, 60, 0, 12, 0xA3});
    CHECK_EQ(run(f, request(0x5A, 21, {4, 0, 0, 0, 0}), r), 1);
    check_header(r, 0x5A, 21, Status::Ok, 5 + 20);
    check_bytes(r, kRspHeader, {0, 0, 20, 0, 20, 0xB7});
    CHECK_EQ(run(f, request(0x5A, 22, {4, 9, 0, 0, 0}), r), 1);
    check_header(r, 0x5A, 22, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});
    CHECK_EQ(run(f, request(0x5A, 23, {4, 3, 0, 61, 0}), r), 1);
    check_header(r, 0x5A, 23, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x5A, 24, {4, 3, 0, 0}), r), 1);
    check_header(r, 0x5A, 24, Status::BadLength, 0);
    // op 2: the RAM run wins while it lasts; without one, the newest saved run
    CHECK_EQ(run(f, request(0x5A, 25, {2, 0, 0}), r), 1);
    check_bytes(r, kRspHeader, {0, 0, 70, 0, 48, 1, 2});
    f.pc_blob.clear();
    CHECK_EQ(run(f, request(0x5A, 26, {2, 0, 0}), r), 1);
    check_header(r, 0x5A, 26, Status::Ok, 5 + 20);
    check_bytes(r, kRspHeader, {0, 0, 20, 0, 20, 0xB7});
    f.pc_saved.clear();
    CHECK_EQ(run(f, request(0x5A, 27, {2, 0, 0}), r), 1);
    check_header(r, 0x5A, 27, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});
    // op 5 seen: the resolved card, its run's seen record, and the K2's boot counter and uptime now; times 0 = no run kept
    f.pc_seen = {7, 3, 0x0102, 0x01020304, 0x0105, 0x0A0B0C0D};
    CHECK_EQ(run(f, request(0x5A, 28, {5, 0, 0}), r), 1);
    check_header(r, 0x5A, 28, Status::Ok, kPdSpecSeenBytes);
    check_bytes(r, kRspHeader, {7, 0, 3, 0, 2, 1, 4, 3, 2, 1, 5, 1, 0x0D, 0x0C, 0x0B, 0x0A});
    CHECK_EQ(f.pc_seen_asked, 0);
    CHECK_EQ(run(f, request(0x5A, 29, {5, 9, 0}), r), 1);
    CHECK_EQ(f.pc_seen_asked, 9);
    CHECK_EQ(run(f, request(0x5A, 30, {5, 9}), r), 1);
    check_header(r, 0x5A, 30, Status::BadLength, 0);
}

// STORE op 8 read-log: the saved log snapshot (/log.txt) in 48-byte chunks, read-only even while the ports are busy;
// nothing saved = total 0. It replaces the drive's SAVEDLOG.TXT (removed in 1.4).
static void test_store_read_log() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x60, 1, {8, 0, 0}), r), 1);
    check_header(r, 0x60, 1, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});              // nothing saved
    f.saved_log.assign("[BOOT] one\n[PD] two\n");
    for (int i = 0; i < 4; i++) f.saved_log += "0123456789abcdef";
    f.ports_busy_value = true;                                 // a read never waits for the ports
    CHECK_EQ(run(f, request(0x60, 2, {8, 0, 0}), r), 1);
    check_header(r, 0x60, 2, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 84, 0, 48, '[', 'B'});
    CHECK_EQ(run(f, request(0x60, 3, {8, 48, 0}), r), 1);     // the last 36 bytes
    check_header(r, 0x60, 3, Status::Ok, 5 + 36);
    check_bytes(r, kRspHeader, {48, 0, 84, 0, 36, uint8_t(f.saved_log[48])});
    CHECK_EQ(run(f, request(0x60, 4, {8, 85, 0}), r), 1);     // past the end
    check_header(r, 0x60, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x60, 5, {8, 0}), r), 1);
    check_header(r, 0x60, 5, Status::BadLength, 0);
    CHECK_EQ(f.store_calls, 0);                                // never the write path
}

// LOOP_PROBE (0x57): the last loop probe result as its flash file holds it, read in 48-byte chunks; nothing stored = total 0.
static void test_loop_probe() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x57, 1, {0, 0}), r), 1);
    check_header(r, 0x57, 1, Status::Ok, 5);
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});              // no result yet
    f.lp_file.resize(407);
    for (size_t i = 0; i < f.lp_file.size(); i++) f.lp_file[i] = uint8_t(i * 7);
    CHECK_EQ(run(f, request(0x57, 2, {0, 0}), r), 1);
    check_header(r, 0x57, 2, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 0x97, 0x01, 48, 0, 7, 14});
    CHECK_EQ(run(f, request(0x57, 3, {0x80, 0x01}), r), 1);    // off 384: the last 23 bytes
    check_header(r, 0x57, 3, Status::Ok, 5 + 23);
    check_bytes(r, kRspHeader, {0x80, 0x01, 0x97, 0x01, 23, uint8_t(384 * 7)});
    CHECK_EQ(run(f, request(0x57, 4, {0x97, 0x01}), r), 1);    // the end: empty
    check_header(r, 0x57, 4, Status::Ok, 5);
    CHECK_EQ(run(f, request(0x57, 5, {0x98, 0x01}), r), 1);    // past it
    check_header(r, 0x57, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x57, 6, {0}), r), 1);
    check_header(r, 0x57, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x57, 7, {}), r), 1);
    check_header(r, 0x57, 7, Status::BadLength, 0);
    // Selector byte after the offset: 0 = the loop probe file (as without it), 1 = the Host report file (/lp/host.rec).
    f.hr_file.assign(60, 0xAB);
    f.hr_file[48] = 0x11;
    CHECK_EQ(run(f, request(0x57, 8, {0, 0, 1}), r), 1);
    check_header(r, 0x57, 8, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 60, 0, 48, 0xAB});
    CHECK_EQ(run(f, request(0x57, 9, {48, 0, 1}), r), 1);
    check_header(r, 0x57, 9, Status::Ok, 5 + 12);
    check_bytes(r, kRspHeader, {48, 0, 60, 0, 12, 0x11});
    CHECK_EQ(run(f, request(0x57, 10, {0, 0, 0}), r), 1);      // selector 0 = the loop probe file
    check_header(r, 0x57, 10, Status::Ok, 5 + 48);
    check_bytes(r, kRspHeader, {0, 0, 0x97, 0x01, 48, 0, 7});
    CHECK_EQ(run(f, request(0x57, 11, {61, 0, 1}), r), 1);     // past the Host report file
    check_header(r, 0x57, 11, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x57, 12, {0, 0, 2}), r), 1);      // no such file
    check_header(r, 0x57, 12, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x57, 13, {0, 0, 1, 0}), r), 1);
    check_header(r, 0x57, 13, Status::BadLength, 0);
    f.hr_file.clear();
    CHECK_EQ(run(f, request(0x57, 14, {0, 0, 1}), r), 1);      // none stored (or K2_HOST_REPORT=0): total 0
    check_bytes(r, kRspHeader, {0, 0, 0, 0, 0});
}

// MEMORY (0x36): the memstat snapshot on the wire, 58 bytes little endian; a payload is BadLength.
static void test_memory() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x36, 1, {}), r), 1);
    check_header(r, 0x36, 1, Status::Ok, 58);
    check_bytes(r, kRspHeader, {
        0x00, 0x80, 0x01, 0x00,       // ram_total 98304
        0x00, 0x10, 0x01, 0x00,       // ram_static 0x11000
        0xC0, 0x2A, 0x00, 0x00,       // psp_size 10944
        0x10, 0x2A, 0x00, 0x00,       // psp_now 0x2A10
        0xC0, 0x14, 0x00, 0x00,       // psp_low 5312
        0x40, 0x05, 0x00, 0x00,       // msp_size 1344
        0x01, 0x02, 0x00, 0x00,       // msp_low 0x0201
        0x92, 0x00, 0x00, 0x00,       // fs_blocks 146
        0x02, 0x01, 0x00, 0x00,       // fs_used 0x0102
        0x00, 0x50, 0x0A, 0x00,       // image_bytes 0xA5000
        0x34, 0x12, 0x0B, 0x00,       // flash_bytes 0xB1234
        0x00, 0x08,                   // fs_block_bytes 2048
        0x03,                         // flags: fs_valid + ok
        0x01,                         // rings: off, run not free
        0x00, 0x50, 0x0E, 0x08,       // at 0x080E5000
        0x2C, 0x01,                   // slowest save 300 ms
        0x03,                         // 3 erases
        0x01,                         // in the card store
        0x00, 0x30});                 // 12288 bytes
    CHECK_EQ(run(f, request(0x36, 2, {0}), r), 1);
    check_header(r, 0x36, 2, Status::BadLength, 0);
}

// POWER (0x37): no payload reads the 18-byte state; a mask byte plus its fields changes it and replies with the state after.
// 0x38 SETTINGS: read all rows, write one by id (the dispatcher checks the id and the value against setwire::kDefs).
static void test_settings_command() {
    Fake f; Frame r;
    f.set_values.usb_now = 1;
    f.set_values.v[size_t(setwire::Id::UsbLink)] = 9;          // HID + WebUSB stored
    f.set_values.v[size_t(setwire::Id::Brightness)] = 0x0164;  // 356: two bytes, low first
    CHECK_EQ(run(f, request(0x38, 1, {}), r), 1);
    check_header(r, 0x38, 1, Status::Ok, uint8_t(setwire::kReplyLen));
    check_bytes(r, kRspHeader, {uint8_t(setwire::kCount), setwire::kBuild, 1, 9, 0});
    check_bytes(r, kRspHeader + setwire::kHead + 2 * size_t(setwire::Id::Brightness), {0x64, 0x01});
    CHECK_EQ(run(f, request(0x38, 2, {0}), r), 1);
    check_header(r, 0x38, 2, Status::Ok, uint8_t(setwire::kReplyLen));
    CHECK_EQ(f.settings_writes, 0);
    // a write: Test level Deep, then the reply carries the new value
    CHECK_EQ(run(f, request(0x38, 3, {1, uint8_t(setwire::Id::TestLevel), 2, 0, 0}), r), 1);
    check_header(r, 0x38, 3, Status::Ok, uint8_t(setwire::kReplyLen));
    CHECK_EQ(f.settings_writes, 1);
    CHECK_EQ(int(f.set_id), int(setwire::Id::TestLevel));
    CHECK_EQ(int(f.set_value), 2);
    CHECK_EQ(f.last_confirm ? 1 : 0, 0);
    check_bytes(r, kRspHeader + setwire::kHead + 2 * size_t(setwire::Id::TestLevel), {2, 0});
    // confirm flag reaches the backend
    CHECK_EQ(run(f, request(0x38, 4, {1, uint8_t(setwire::Id::UsbLink), 8, 0, 1}), r), 1);
    check_header(r, 0x38, 4, Status::Ok, uint8_t(setwire::kReplyLen));
    CHECK_EQ(f.last_confirm ? 1 : 0, 1);
    // refused before the backend: unknown id, values out of range or off the list, a mode normalize would change, flags
    const int before = f.settings_writes;
    const std::initializer_list<uint8_t> bad[] = {
        {1, uint8_t(setwire::kCount), 0, 0, 0},
        {1, uint8_t(setwire::Id::TestLevel), 3, 0, 0},
        {1, uint8_t(setwire::Id::SweepRes), 4, 0, 0},
        {1, uint8_t(setwire::Id::Autorotate), 5, 0, 0},
        {1, uint8_t(setwire::Id::RotateButtons), 2, 0, 0},
        {1, uint8_t(setwire::Id::LongBack), 10, 0, 0},
        {1, uint8_t(setwire::Id::HomeBox2), 10, 0, 0},
        {1, uint8_t(setwire::Id::Brightness), 5, 0, 0},
        {1, uint8_t(setwire::Id::Brightness), 101, 0, 0},
        {1, uint8_t(setwire::Id::DimAfter), 45, 0, 0},
        {1, uint8_t(setwire::Id::ScreenOff), 60, 0, 0},         // 60 s is a Dim value, not an Off one
        {1, uint8_t(setwire::Id::UsbLink), 2, 0, 0},            // the retired drive flag (removed in 1.4)
        {1, uint8_t(setwire::Id::UsbLink), 6, 0, 0},
        {1, uint8_t(setwire::Id::UsbLink), 11, 0, 0},
        {1, uint8_t(setwire::Id::UsbLink), 16, 0, 0},
        {1, uint8_t(setwire::Id::TestLevel), 0, 0, 2},          // unknown flag bit
    };
    uint8_t seq = 10;
    for (const auto &p : bad) {
        CHECK_EQ(run(f, request(0x38, seq, p), r), 1);
        check_header(r, 0x38, seq, Status::BadArg, 0);
        seq++;
    }
    CHECK_EQ(f.settings_writes, before);
    CHECK_EQ(run(f, request(0x38, 40, {1, 6, 0, 0}), r), 1);   // short write
    check_header(r, 0x38, 40, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x38, 41, {2}), r), 1);
    check_header(r, 0x38, 41, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x38, 42, {0, 0}), r), 1);
    check_header(r, 0x38, 42, Status::BadLength, 0);
    // the backend's refusals come back as they are, with no reply body
    f.set_status = Status::NeedConfirm;
    CHECK_EQ(run(f, request(0x38, 43, {1, uint8_t(setwire::Id::UsbLink), 8, 0, 0}), r), 1);
    check_header(r, 0x38, 43, Status::NeedConfirm, 0);
    f.set_status = Status::Busy;
    CHECK_EQ(run(f, request(0x38, 44, {1, uint8_t(setwire::Id::Smoothing), 1, 0, 0}), r), 1);
    check_header(r, 0x38, 44, Status::Busy, 0);
    // reads do not wake the screen or count as shell control; a write does both
    const uint8_t rd[1] = {0}, wr[5] = {1, 6, 0, 0, 0};
    CHECK_EQ(wakes_screen(Cmd::Settings, 0) ? 1 : 0, 0);
    CHECK_EQ(wakes_screen(Cmd::Settings, 1) ? 1 : 0, 0);
    CHECK_EQ(wakes_screen(Cmd::Settings, 5) ? 1 : 0, 1);
    CHECK_EQ(shell_control(Cmd::Settings, std::span<const uint8_t>(rd, 1)) ? 1 : 0, 0);
    CHECK_EQ(shell_control(Cmd::Settings, std::span<const uint8_t>(wr, 5)) ? 1 : 0, 1);
    CHECK_EQ(int(detail::lookup_cmd_group(0x38)), int(detail::CmdGroup::State));
}

// ACTION 8 (Reset & re-read): the result byte is Ui::LinkResetResult; NeedConfirm (an inline Hard Reset) has no payload.
static void test_action_link_reset() {
    Fake f; Frame r;
    f.link_reset_answer = 1;   // HardReset
    CHECK_EQ(run(f, request(0x06, 1, {kActionLinkReset}), r), 1);
    check_header(r, 0x06, 1, Status::Ok, 1);
    check_bytes(r, kRspHeader, {1});
    CHECK_EQ(f.last_confirm ? 1 : 0, 0);
    CHECK_EQ(f.link_resets, 1);
    f.link_reset_answer = kLinkResetNeedConfirm;
    CHECK_EQ(run(f, request(0x06, 2, {kActionLinkReset}), r), 1);
    check_header(r, 0x06, 2, Status::NeedConfirm, 0);
    f.link_reset_answer = 0;   // Cycled
    CHECK_EQ(run(f, request(0x06, 3, {kActionLinkReset, 1}), r), 1);
    check_header(r, 0x06, 3, Status::Ok, 1);
    check_bytes(r, kRspHeader, {0});
    CHECK_EQ(f.last_confirm ? 1 : 0, 1);
    CHECK_EQ(f.calls > 0 && f.last_action != kActionLinkReset ? 1 : 0, 1);   // never the generic action path
}

// ACTION 9 (Ask for 5A/EPR offers): the result byte is Ui::PresentResult, never the generic action path.
static void test_action_epr_read() {
    Fake f; Frame r;
    f.epr_read_answer = 2;   // Inline
    CHECK_EQ(run(f, request(0x06, 1, {kActionEprRead}), r), 1);
    check_header(r, 0x06, 1, Status::Ok, 1);
    check_bytes(r, kRspHeader, {2});
    CHECK_EQ(f.epr_reads, 1);
    CHECK_EQ(f.last_action != kActionEprRead ? 1 : 0, 1);
}

static void test_power() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x37, 1, {}), r), 1);
    check_header(r, 0x37, 1, Status::Ok, 21);
    check_bytes(r, kRspHeader, {
        1, 2, 30, 100, 30,            // state dim, force dim, bright_now 30, bright 100, dim_bright 30
        0x3C, 0x00, 0x2C, 0x01,       // dim_after 60, off_after 300
        4, 0, 0x21, 1, 1,             // hclk_div 4, force_div 0, blocked 0x21, panel asleep, wake_remote
        0x04, 0x03, 0x02, 0x01,       // idle_s
        2, 0x00, 0x30});              // clock_src HICK fallback, hext_wait 0x3000
    CHECK_EQ(f.power_sets, 0);
    // set: brightness + off_after + force + force_div, fields in mask order
    CHECK_EQ(run(f, request(0x37, 2, {0x01 | 0x08 | 0x10 | 0x20, 70, 0x10, 0x0E, 3, 8}), r), 1);
    check_header(r, 0x37, 2, Status::Ok, 21);
    CHECK_EQ(f.power_sets, 1);
    CHECK_EQ(int(f.last_power_set.mask), 0x39);
    CHECK_EQ(int(f.last_power_set.bright), 70);
    CHECK_EQ(int(f.last_power_set.off_after_s), 0x0E10);
    CHECK_EQ(int(f.last_power_set.force), 3);
    CHECK_EQ(int(f.last_power_set.force_div), 8);
    // all fields at once
    CHECK_EQ(run(f, request(0x37, 3, {0x7F, 10, 20, 0x1E, 0x00, 0x58, 0x02, 0, 0, 0}), r), 1);
    check_header(r, 0x37, 3, Status::Ok, 21);
    CHECK_EQ(int(f.last_power_set.dim_bright), 20);
    CHECK_EQ(int(f.last_power_set.dim_after_s), 30);
    CHECK_EQ(int(f.last_power_set.off_after_s), 600);
    CHECK_EQ(int(f.last_power_set.wake_remote), 0);
    // refused: length does not match the mask, unknown mask bit, value out of range
    const int before = f.power_sets;
    CHECK_EQ(run(f, request(0x37, 4, {0x01}), r), 1);
    check_header(r, 0x37, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x37, 5, {0x01, 70, 70}), r), 1);
    check_header(r, 0x37, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x37, 6, {0x80}), r), 1);
    check_header(r, 0x37, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x37, 7, {0x01, 101}), r), 1);
    check_header(r, 0x37, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x37, 8, {0x10, 4}), r), 1);
    check_header(r, 0x37, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x37, 9, {0x20, 3}), r), 1);
    check_header(r, 0x37, 9, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x37, 10, {0x40, 2}), r), 1);
    check_header(r, 0x37, 10, Status::BadArg, 0);
    CHECK_EQ(f.power_sets, before);
    // the idle machine hears about every request: reads are quiet, changes and unlisted commands wake
    Fake g;
    CHECK_EQ(run(g, request(0x37, 1, {}), r), 1);
    CHECK_EQ(run(g, request(0x36, 2, {}), r), 1);
    CHECK_EQ(g.seen_quiet, 2); CHECK_EQ(g.seen_wake, 0);
    CHECK_EQ(run(g, request(0x37, 3, {0x01, 50}), r), 1);
    CHECK_EQ(run(g, request(0x02, 4, {2}), r), 1);   // a button press
    CHECK_EQ(g.seen_quiet, 2); CHECK_EQ(g.seen_wake, 2);
    CHECK(!wakes_screen(Cmd::Power, 0)); CHECK(wakes_screen(Cmd::Power, 2));
    CHECK(!wakes_screen(Cmd::Ping, 0)); CHECK(wakes_screen(Cmd::Screenshot, 0)); CHECK(wakes_screen(Cmd::Button, 1));
}

static void test_boot_info() {
    Fake f; Frame r;
    f.boot_line.assign(100, 'x');
    for (size_t i = 0; i < f.boot_line.size(); i++) f.boot_line[i] = char('a' + i % 26);
    // chunk 0: the text is rendered, header part off total n
    CHECK_EQ(run(f, request(0x35, 1, {0, 0, 0}), r), 1);
    check_header(r, 0x35, 1, Status::Ok, 6 + 48);
    check_bytes(r, kRspHeader, {0, 0, 0, 100, 0, 48});
    for (int i = 0; i < 48; i++) CHECK_EQ(r[kRspHeader + 6 + i], uint8_t('a' + i % 26));
    CHECK_EQ(f.boot_renders, 1);
    // chunk 2 is the short tail and does not re-render the text
    CHECK_EQ(run(f, request(0x35, 2, {0, 96, 0}), r), 1);
    check_header(r, 0x35, 2, Status::Ok, 6 + 4);
    check_bytes(r, kRspHeader, {0, 96, 0, 100, 0, 4});
    CHECK_EQ(r[kRspHeader + 6], uint8_t('a' + 96 % 26));
    CHECK_EQ(f.boot_renders, 1);
    // the end offset is an empty chunk; past it is BadArg
    CHECK_EQ(run(f, request(0x35, 3, {0, 100, 0}), r), 1);
    check_header(r, 0x35, 3, Status::Ok, 6);
    CHECK_EQ(run(f, request(0x35, 4, {0, 101, 0}), r), 1);
    check_header(r, 0x35, 4, Status::BadArg, 0);
    // samples: 7 kept, 5 in the first reply (9 bytes each: vbus cc1 cc2 aux u16 le, flags), 2 in the second
    for (unsigned i = 0; i < 7; i++) f.boot_samples.push_back({0, std::uint16_t(5000 + i), std::uint16_t(3300 + i), std::uint16_t(i), std::uint16_t(9000 + i), i == 3});
    CHECK_EQ(run(f, request(0x35, 5, {1, 0, 0}), r), 1);
    check_header(r, 0x35, 5, Status::Ok, 6 + 5 * 9);
    check_bytes(r, kRspHeader, {1, 0, 0, 7, 0, 5});
    check_bytes(r, kRspHeader + 6, {uint8_t(5000 & 255), uint8_t(5000 >> 8), uint8_t(3300 & 255), uint8_t(3300 >> 8), 0, 0,
                                    uint8_t(9000 & 255), uint8_t(9000 >> 8), 0});
    CHECK_EQ(r[kRspHeader + 6 + 3 * 9 + 8], 1);   // sample 3 had PLUS held
    CHECK_EQ(run(f, request(0x35, 6, {1, 5, 0}), r), 1);
    check_header(r, 0x35, 6, Status::Ok, 6 + 2 * 9);
    check_bytes(r, kRspHeader, {1, 5, 0, 7, 0, 2});
    CHECK_EQ(run(f, request(0x35, 7, {1, 8, 0}), r), 1);
    check_header(r, 0x35, 7, Status::BadArg, 0);
    // unknown part, wrong sizes
    CHECK_EQ(run(f, request(0x35, 8, {2, 0, 0}), r), 1);
    check_header(r, 0x35, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x35, 9, {0, 0}), r), 1);
    check_header(r, 0x35, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x35, 10, {0, 0, 0, 0}), r), 1);
    check_header(r, 0x35, 10, Status::BadLength, 0);
    // a full 240-byte text is read in five chunks
    f.boot_line.assign(240, 'q');
    size_t got = 0;
    for (unsigned off = 0; off < 240; off += 48) {
        CHECK_EQ(run(f, request(0x35, uint8_t(20 + off / 48), {0, uint8_t(off), uint8_t(off >> 8)}), r), 1);
        check_header(r, 0x35, uint8_t(20 + off / 48), Status::Ok, 6 + 48);
        got += r[kRspHeader + 5];
    }
    CHECK_EQ(got, 240u);
}

// DEBUG_FAULT (0x31): magic "BOOM" + kind(1), exactly 5 bytes; kinds 0 and 1 only.
static void test_debug_fault() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x31, 1, {'B', 'O', 'O', 'M', 0}), r), 1);
    check_header(r, 0x31, 1, Status::Ok, 0);
    CHECK_EQ(f.faults, 1);
    CHECK_EQ(f.fault_kind, 0);
    CHECK_EQ(run(f, request(0x31, 2, {'B', 'O', 'O', 'M', 1}), r), 1);
    check_header(r, 0x31, 2, Status::Ok, 0);
    CHECK_EQ(f.fault_kind, 1);
    CHECK_EQ(run(f, request(0x31, 3, {'B', 'O', 'O', 'M'}), r), 1);
    check_header(r, 0x31, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x31, 4, {'B', 'O', 'O', 'X', 0}), r), 1);
    check_header(r, 0x31, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x31, 5, {'B', 'O', 'O', 'M', 3}), r), 1);
    check_header(r, 0x31, 5, Status::BadArg, 0);
    CHECK_EQ(f.faults, 2);
    CHECK_EQ(run(f, request(0x31, 6, {'B', 'O', 'O', 'M', 2}), r), 1);   // 2 = stack overflow into the MPU guard
    check_header(r, 0x31, 6, Status::Ok, 0);
    CHECK_EQ(f.fault_kind, 2);
    CHECK_EQ(f.faults, 3);
}

static void test_action_page_reboot_log() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x06, 1, {2}), r), 1);
    check_header(r, 0x06, 1, Status::Ok, 1);
    CHECK_EQ(r[kRspHeader], 2);
    CHECK_EQ(f.last_action, 2);
    // A declined action (ports busy, negotiation in flight) is Busy, never NeedConfirm; the dispatcher passes
    // the backend's Busy through with no payload.
    CHECK_EQ(int(k2::remote::action_start_status(true)), int(Status::Ok));
    CHECK_EQ(int(k2::remote::action_start_status(false)), int(Status::Busy));
    CHECK_EQ(run(f, request(0x06, 2, {}), r), 1);
    check_header(r, 0x06, 2, Status::BadLength, 0);
    CHECK_EQ(f.last_confirm, 0);
    CHECK_EQ(run(f, request(0x06, 5, {2, 1}), r), 1);   // optional second byte: confirm
    check_header(r, 0x06, 5, Status::Ok, 1);
    CHECK_EQ(f.last_confirm, 1);

    // Actions that can raise the output above 5 V or drive D+/D- need the confirm byte: FcScan (4) is the one. Without it
    // the dispatcher answers NeedConfirm and the backend never sees the call (the screen asks for Review + two OK presses).
    for (uint8_t id = 1; id <= 6; ++id) CHECK_EQ(k2::remote::action_needs_confirm(id), id == 4);
    CHECK_EQ(k2::remote::action_needs_confirm(0), false);
    CHECK_EQ(k2::remote::action_needs_confirm(7), false);
    f.last_action = 0; f.last_confirm = false;
    const int calls_before = f.calls;
    CHECK_EQ(run(f, request(0x06, 20, {4}), r), 1);                 // FcScan, no confirm byte
    check_header(r, 0x06, 20, Status::NeedConfirm, 0);
    CHECK_EQ(f.calls, calls_before); CHECK_EQ(f.last_action, 0);
    CHECK_EQ(run(f, request(0x06, 21, {4, 0}), r), 1);               // an explicit zero is no confirm either
    check_header(r, 0x06, 21, Status::NeedConfirm, 0);
    CHECK_EQ(f.last_action, 0);
    CHECK_EQ(run(f, request(0x06, 22, {4, 1}), r), 1);               // with the confirm byte it reaches the backend
    check_header(r, 0x06, 22, Status::Ok, 1);
    CHECK_EQ(f.last_action, 4); CHECK_EQ(f.last_confirm, true);
    f.last_action = 0;
    for (const uint8_t id : {1, 2, 3, 5, 6}) {                       // the others run unconfirmed as before
        CHECK_EQ(run(f, request(0x06, 30, {id}), r), 1);
        check_header(r, 0x06, 30, Status::Ok, 1);
        CHECK_EQ(f.last_action, id);
    }

    CHECK_EQ(run(f, request(0x07, 3, {3}), r), 1);
    check_header(r, 0x07, 3, Status::Ok, 1);
    CHECK_EQ(f.last_page, 3);
    f.page_status = Status::BadArg;
    CHECK_EQ(run(f, request(0x07, 4, {9}), r), 1);
    check_header(r, 0x07, 4, Status::BadArg, 0);

    CHECK_EQ(run(f, request(0x08, 5, {}), r), 1);
    check_header(r, 0x08, 5, Status::Ok, 0);
    CHECK_EQ(f.reboots, 1);

    CHECK_EQ(run(f, request(0x09, 6, {}), r), 1);                // query only
    check_header(r, 0x09, 6, Status::Ok, 1);
    CHECK_EQ(r[kRspHeader], 1);
    CHECK_EQ(run(f, request(0x09, 7, {0}), r), 1);
    CHECK_EQ(r[kRspHeader], 0);
    CHECK_EQ(f.log_on, 0);
}

static void test_build_response_pads_and_cuts() {
    Frame r; r.fill(0xEE);
    std::array<uint8_t, 70> big{};
    big.fill(0x55);
    size_t n = build_response(r, 1, 2, Status::Ok, big);
    CHECK_EQ(n, kFrameSize);                                     // 58 payload bytes survive
    CHECK_EQ(r[5], 58);
    CHECK_EQ(r[63], 0x55);
    n = build_response(r, 1, 2, Status::Ok);
    CHECK_EQ(n, kRspHeader);
    check_header(r, 1, 2, Status::Ok, 0);
}

static void test_screenshot() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x0A, 5, {}), r), 1);
    check_header(r, 0x0A, 5, Status::Ok, 8);
    const uint8_t want[8] = {240, 0, 240, 0, 4, 60, 1, 0};   // ... format RLE565, transport HID
    CHECK_EQ(memcmp(&r[6], want, 8), 0);
    CHECK_EQ(f.shots, 1);
    f.shot_status = Status::Busy;
    CHECK_EQ(run(f, request(0x0A, 6, {}), r), 1);
    check_header(r, 0x0A, 6, Status::Busy, 0);
    f.shot_status = Status::Ok;
    CHECK_EQ(run(f, request(0x0A, 7, {1}), r), 1);        // the optional CDC-transport byte
    check_header(r, 0x0A, 7, Status::Ok, 8);
    CHECK_EQ(run(f, request(0x0A, 8, {kShotOptCdc | kShotOptCdcPacked}), r), 1);
    check_header(r, 0x0A, 8, Status::Ok, 8);
    CHECK_EQ(run(f, request(0x0A, 9, {1, 0}), r), 1);
    check_header(r, 0x0A, 9, Status::BadLength, 0);
    f.shots = 0; f.shot_busy_value = true;                // a PD timing run: refused with the reason byte, nothing captured
    CHECK_EQ(run(f, request(0x0A, 10, {kShotOptCdc}), r), 1);
    check_header(r, 0x0A, 10, Status::Busy, 1);
    CHECK_EQ(int(r[kRspHeader]), int(kShotRefusedTiming));
    CHECK_EQ(f.shots, 0);
    f.shot_busy_value = false;
    CHECK_EQ(run(f, request(0x0A, 11, {}), r), 1);
    check_header(r, 0x0A, 11, Status::Ok, 8);
    CHECK_EQ(f.shots, 1);
    uint8_t bh[kShotBulkHeader] = {};
    build_bulk_header(bh, 4, 19, kShotFlagLast, 0x0134);
    const uint8_t want_bh[8] = {0xA6, 0x4B, 0x8A, 4, 19, kShotFlagLast, 0x34, 0x01};
    CHECK_EQ(memcmp(bh, want_bh, 8), 0);
}

static void test_debug_pd_msg() {
    Fake f; Frame r;
    // SOP', header 0x4F | PD 3.0 | 1 object (0x104F), one VDO
    CHECK_EQ(run(f, request(0x23, 1, {1, 0x4F, 0x10, 0x01, 0x80, 0x00, 0xFF}), r), 1);
    check_header(r, 0x23, 1, Status::Ok, 0);
    CHECK_EQ(f.msg_sop, 1);
    CHECK_EQ(f.msg_header, 0x104F);
    CHECK_EQ(f.msg_len, 4);
    CHECK_EQ(f.msg_body[2], 0x00);
    CHECK_EQ(f.msg_body[3], 0xFF);
    // control message, no objects
    CHECK_EQ(run(f, request(0x23, 2, {0, 0x41, 0x00}), r), 1);
    check_header(r, 0x23, 2, Status::Ok, 0);
    CHECK_EQ(f.msg_len, 0);
    // body length must match the header's object count
    CHECK_EQ(run(f, request(0x23, 3, {0, 0x4F, 0x10, 1, 2, 3}), r), 1);
    check_header(r, 0x23, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x23, 4, {0, 0x4F}), r), 1);
    check_header(r, 0x23, 4, Status::BadLength, 0);
    // unknown SOP kind
    CHECK_EQ(run(f, request(0x23, 5, {3, 0x41, 0x00}), r), 1);
    check_header(r, 0x23, 5, Status::BadArg, 0);
    f.msg_status = Status::Busy;
    CHECK_EQ(run(f, request(0x23, 6, {0, 0x41, 0x00}), r), 1);
    check_header(r, 0x23, 6, Status::Busy, 0);
}

static void test_debug_link() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x25, 3, {0}), r), 1);
    check_header(r, 0x25, 3, Status::Ok, 1);
    CHECK_EQ(f.link_arg, 0);
    CHECK_EQ(run(f, request(0x25, 4, {1}), r), 1);
    CHECK_EQ(f.link_arg, 1);
    CHECK_EQ(run(f, request(0x25, 5, {2}), r), 1);   // op 2: the charger test's one-shot VBUS glitch
    check_header(r, 0x25, 5, Status::Ok, 1);
    CHECK_EQ(f.glitches, 1);
    CHECK_EQ(run(f, request(0x25, 5, {4}), r), 1);
    check_header(r, 0x25, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x25, 6, {}), r), 1);
    check_header(r, 0x25, 6, Status::BadLength, 0);
    // op 3: the "K2 is hot" warning's lab reading, deci-C i16; -32768 = off; the sensor's range otherwise
    CHECK_EQ(run(f, request(0x25, 7, {3, 0x20, 0x03}), r), 1);
    check_header(r, 0x25, 7, Status::Ok, 1);
    CHECK_EQ(f.mcu_inject, 800);
    CHECK_EQ(run(f, request(0x25, 8, {3, 0x00, 0x80}), r), 1);
    CHECK_EQ(f.mcu_inject, -32768);
    CHECK_EQ(run(f, request(0x25, 9, {3, 0x70, 0xFE}), r), 1);   // -40.0 C, the lowest
    CHECK_EQ(f.mcu_inject, -400);
    CHECK_EQ(run(f, request(0x25, 10, {3, 0xDD, 0x05}), r), 1);  // 150.1 C
    check_header(r, 0x25, 10, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x25, 11, {3, 0x6F, 0xFE}), r), 1);  // -40.1 C
    check_header(r, 0x25, 11, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x25, 12, {3}), r), 1);
    check_header(r, 0x25, 12, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x25, 13, {1, 0x20, 0x03}), r), 1);  // ops 0..2 are one byte
    check_header(r, 0x25, 13, Status::BadLength, 0);
    CHECK_EQ(f.mcu_inject, -400);
}

// The warning's two bits ride the analog flags byte beside the four older ones; the measured temperature is untouched.
static void test_state_heat_flags() {
    static_assert(k2::remote::kStateMcuHot == 0x10 && k2::remote::kStateMcuInjected == 0x20);
    k2::remote::StateInfo s;
    s.adc_flags = 1u | 8u | k2::remote::kStateMcuHot | k2::remote::kStateMcuInjected;
    s.mcu_temp_deci_c = 415;
    std::array<std::uint8_t, 64> out{};
    CHECK_EQ(k2::remote::encode_state(out, s), 57u);
    CHECK_EQ(out[37], 0x39);
    CHECK_EQ(out[38] | out[39] << 8, 415);
}

static void test_debug_epr_info() {
    Fake f; Frame r;
    f.epr_info_snap.ok = 1; f.epr_info_snap.err = 0; f.epr_info_snap.state = 2; f.epr_info_snap.num_pdos = 9;
    f.epr_info_snap.pdos[7] = 0xA0000000u; f.epr_info_snap.pdos[8] = 0xCAFEF00Du;
    CHECK_EQ(run(f, request(0x28, 1, {2}), r), 1);
    check_header(r, 0x28, 1, Status::Ok, 4 + 9 * 4 + 1);
    CHECK_EQ(f.epr_info_op, 2);
    check_bytes(r, kRspHeader, {1, 0, 2, 9});
    check_bytes(r, kRspHeader + 4 + 7 * 4, {0x00, 0x00, 0x00, 0xA0, 0x0D, 0xF0, 0xFE, 0xCA, 0});
    // a held list (no live one): the same words, the held byte after them
    f.epr_info_snap.state = 0; f.epr_info_snap.held = 1;
    CHECK_EQ(run(f, request(0x28, 5, {0}), r), 1);
    check_header(r, 0x28, 5, Status::Ok, 4 + 9 * 4 + 1);
    check_bytes(r, kRspHeader + 4 + 9 * 4, {1});
    f.epr_info_snap.held = 0;
    // no list: the header only, whatever the PDO array holds
    f.epr_info_snap.num_pdos = 0; f.epr_info_snap.state = 4; f.epr_info_snap.err = 6;
    CHECK_EQ(run(f, request(0x28, 2, {0}), r), 1);
    check_header(r, 0x28, 2, Status::Ok, 5);
    check_bytes(r, kRspHeader, {1, 6, 4, 0, 0});
    CHECK_EQ(run(f, request(0x28, 3, {3}), r), 1);
    check_header(r, 0x28, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x28, 4, {}), r), 1);
    check_header(r, 0x28, 4, Status::BadLength, 0);
}

static void test_debug_lcd() {
    Fake f; Frame r;
    f.lcd_snap.flags = 3; f.lcd_snap.transfers = 0x01020304; f.lcd_snap.stalls = 7;
    // The paint totals since boot ride behind the DMA state: pixels sent to the panel, ms inside the stream calls, ms inside fs flash writes.
    f.lcd_snap.paint_px = 0x0A0B0C0D; f.lcd_snap.paint_ms = 1500; f.lcd_snap.fs_ms = 42;
    CHECK_EQ(run(f, request(0x29, 1, {}), r), 1);
    // Behind the paint totals: the SPI3 divider (4 by default), then the run's worst blocked-paint window as u16 ms (0 = none).
    check_header(r, 0x29, 1, Status::Ok, 58);
    check_bytes(r, kRspHeader, {3, 0x04, 0x03, 0x02, 0x01, 7, 0, 0, 0,
                                0x0D, 0x0C, 0x0B, 0x0A, 0xDC, 0x05, 0, 0, 42, 0, 0, 0, 4, 0, 0});
    // Behind them the flash store totals (k2::flash::stats): erases, erase ms, slowest erase us, half-words, program ms, slowest
    // program call us (u32 each), then the interrupts-during-wait switch, the store register set and the ms SysTick missed.
    f.lcd_snap.erases = 3; f.lcd_snap.erase_ms = 180; f.lcd_snap.erase_max_us = 0x010203; f.lcd_snap.prog_hw = 700;
    f.lcd_snap.prog_ms = 21; f.lcd_snap.prog_max_us = 9000; f.lcd_snap.irq_wait = 3; f.lcd_snap.bank = 2;
    f.lcd_snap.lost_ms = 0x0102; f.lcd_snap.prog_words = 0x0304;   // then the half-words that went out as word programs
    CHECK_EQ(run(f, request(0x29, 4, {}), r), 1);
    check_header(r, 0x29, 4, Status::Ok, 58);
    check_bytes(r, kRspHeader + 24, {3, 0, 0, 0, 180, 0, 0, 0, 0x03, 0x02, 0x01, 0, 0xBC, 0x02, 0, 0, 21, 0, 0, 0,
                                     0x28, 0x23, 0, 0, 3, 2, 0x02, 0x01, 0, 0, 0x04, 0x03, 0, 0});
    f.lcd_snap = {};
    f.lcd_snap.spi_div = 8;
    f.lcd_snap.blocked_ms = 3100;
    CHECK_EQ(run(f, request(0x29, 3, {}), r), 1);
    check_header(r, 0x29, 3, Status::Ok, 58);
    check_bytes(r, kRspHeader + 21, {8, 0x1C, 0x0C});
    CHECK_EQ(run(f, request(0x29, 2, {1}), r), 1);
    check_header(r, 0x29, 2, Status::BadLength, 0);
}

// A backend without the bench experiments, as the shipping image's (K2_DIAG_CMDS=0): both answer UnknownCmd, and the rest of
// DebugLcd still answers.
struct NoDiagFake : Fake {
    void debug_cc_probe() = delete;
    void debug_flash() = delete;
};
static void test_debug_without_diag_cmds() {
    NoDiagFake f; Frame r;
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x2A, 1, {0x28, 0, 0xF4, 0x01}), r), 1);
    check_header(r, 0x2A, 1, Status::UnknownCmd, 0);
    CHECK_EQ(run(f, request(0x29, 2, {3, 2, 1}), r), 1);
    check_header(r, 0x29, 2, Status::UnknownCmd, 0);
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x29, 3, {}), r), 1);
    check_header(r, 0x29, 3, Status::Ok, 58);
}

// DebugLcd op 3 [3, op, flags]: the flash stats reset (op 0), the interrupts-during-wait switch (op 1) and the flash bench (op 2 half-words, op 3 words). The bench writes
// flash, so it needs flags bit0 (NeedConfirm, no backend call, without it); Busy when the bench is refused for a test. 25 bytes:
// op, err, flash status, sector, irq_wait, prog_us u32, erase_us u32, lost_ms u32, units u16, bad u16, wait_spins u32.
static void test_debug_flash() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x29, 1, {3, 0, 0}), r), 1);
    check_header(r, 0x29, 1, Status::Ok, 25);
    CHECK_EQ(int(f.flash_op), 0);
    f.flash_op = 255;
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x29, 2, {3, 2, 0}), r), 1);   // a bench without its confirm
    check_header(r, 0x29, 2, Status::NeedConfirm, 0);
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x29, 7, {3, 1, 3}), r), 1);   // op 1: the interrupts-during-wait switch, bits 0..1, no confirm
    check_header(r, 0x29, 7, Status::Ok, 25);
    CHECK_EQ(int(f.flash_op), 1);
    CHECK_EQ(int(f.flash_flags), 3);
    CHECK_EQ(run(f, request(0x29, 8, {3, 1, 4}), r), 1);
    check_header(r, 0x29, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 3, {3, 4, 1}), r), 1);   // an unknown op
    check_header(r, 0x29, 3, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 4, {3, 2, 3}), r), 1);   // an unknown flag bit
    check_header(r, 0x29, 4, Status::BadArg, 0);
    f.flash_snap.sector = 5; f.flash_snap.prog_us = 15000; f.flash_snap.erase_us = 0x0000F0E1; f.flash_snap.lost_ms = 1;
    f.flash_snap.units = 256; f.flash_snap.irq_wait = 1; f.flash_snap.wait_spins = 0x01020304;
    CHECK_EQ(run(f, request(0x29, 5, {3, 2, 1}), r), 1);
    check_header(r, 0x29, 5, Status::Ok, 25);
    CHECK_EQ(int(f.flash_op), 2);
    CHECK_EQ(int(f.flash_flags), 1);
    check_bytes(r, kRspHeader, {2, 0, 0, 5, 1, 0x98, 0x3A, 0, 0, 0xE1, 0xF0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0x04, 0x03, 0x02, 0x01});
    f.flash_snap.err = 2;   // refused: a test or a stepped write
    CHECK_EQ(run(f, request(0x29, 6, {3, 3, 1}), r), 1);
    check_header(r, 0x29, 6, Status::Busy, 0);
}

// DebugLcd op 1 [1, page, flags]: the main-loop stall counters (k2/core/loop_stats.hpp) instead of the DMA state. 58 bytes:
// elapsed_ms u32, the pass gap max u16 + 8 buckets u16, the PD service gap max u16 + 8 buckets u16, the asked page's longest pass
// (page u8, us u32, px u32), then the longest pass on any page (page u8, us u32, px u32). flags bit0 resets the counters after the
// read; other bits and other ops are BadArg.
static void test_debug_loop() {
    Fake f; Frame r;
    f.loop_snap.elapsed_ms = 0x00010203;
    f.loop_snap.loop_max_ms = 151;
    for (unsigned i = 0; i < 8; i++) f.loop_snap.loop_hist[i] = uint16_t(0x100 + i);
    f.loop_snap.svc_max_ms = 30;
    for (unsigned i = 0; i < 8; i++) f.loop_snap.svc_hist[i] = uint16_t(i);
    f.loop_snap.page = 1; f.loop_snap.page_us = 47000; f.loop_snap.page_px = 87024;
    f.loop_snap.worst_page = 0; f.loop_snap.worst_us = 214500; f.loop_snap.worst_px = 115200;
    CHECK_EQ(run(f, request(0x29, 5, {1, 1, 0}), r), 1);
    check_header(r, 0x29, 5, Status::Ok, 58);
    CHECK_EQ(f.loop_page, 1u);
    CHECK_EQ(f.loop_reset, false);
    check_bytes(r, kRspHeader, {0x03, 0x02, 0x01, 0x00, 151, 0, 0x00, 0x01, 0x01, 0x01});   // elapsed, loop max, bucket 0, 1
    check_bytes(r, kRspHeader + 20, {0x07, 0x01, 30, 0, 0, 0, 1, 0});                       // bucket 7, svc max, svc 0, 1
    // The asked page: 1, 47000 us, 87024 px; the worst: Home, 214500 us, 115200 px.
    check_bytes(r, kRspHeader + 40, {1, 0x98, 0xB7, 0, 0, 0xF0, 0x53, 0x01, 0,
                                     0, 0xE4, 0x45, 0x03, 0, 0x00, 0xC2, 0x01, 0});
    CHECK_EQ(run(f, request(0x29, 6, {1, 20, 1}), r), 1);   // the read that resets
    check_header(r, 0x29, 6, Status::Ok, 58);
    CHECK_EQ(f.loop_page, 20u);
    CHECK_EQ(f.loop_reset, true);
    const unsigned calls = f.calls;
    CHECK_EQ(run(f, request(0x29, 7, {4, 0, 0}), r), 1);   // no other op (3 is the flash op, test_debug_flash)
    check_header(r, 0x29, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 7, {2, 1, 0}), r), 1);   // the stage read has no page
    check_header(r, 0x29, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 7, {2, 0, 2}), r), 1);
    check_header(r, 0x29, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 8, {1, 0, 2}), r), 1);   // no other flag
    check_header(r, 0x29, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x29, 9, {1, 0}), r), 1);
    check_header(r, 0x29, 9, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);   // nothing refused reached the backend
}

// Op 2: the stage that stalled. Remote (id 5) ran 42 ms, 216 passes over 20 ms; 3 stalls since boot; then one byte per stage.
static void test_debug_stages() {
    Fake f; Frame r;
    f.stage_snap.peak_id = 5; f.stage_snap.peak_us = 42000; f.stage_snap.stalls = 3; f.stage_snap.n = 33;
    f.stage_snap.over20[5] = 216; f.stage_snap.over20[30] = 1; f.stage_snap.idle_ms = 0x01020304;
    CHECK_EQ(run(f, request(0x29, 1, {2, 0, 0}), r), 1);
    check_header(r, 0x29, 1, Status::Ok, 10 + 33 + 4);
    CHECK_EQ(f.stage_reset, false);
    check_bytes(r, kRspHeader, {5, 0x10, 0xA4, 0, 0, 3, 0, 0, 0, 33, 0, 0, 0, 0, 0, 216});
    check_bytes(r, kRspHeader + 10 + 30, {1, 0, 0, 0x04, 0x03, 0x02, 0x01});   // the last two stages, then the sleep
    CHECK_EQ(run(f, request(0x29, 2, {2, 0, 1}), r), 1);   // the read that resets the window
    check_header(r, 0x29, 2, Status::Ok, 10 + 33 + 4);
    CHECK_EQ(f.stage_reset, true);
}

static void test_debug_cc_probe() {
    Fake f; Frame r;
    // The experiment: sw0 0x28 (VCONN_CC2 + MEAS_CC2), PC13 low (pc 0), 500 ms, modes kept: a 4 byte payload.
    f.probe_res.flags = 2; f.probe_res.n = 2; f.probe_res.sw0 = 0x00; f.probe_res.sw1 = 0x20; f.probe_res.pc = 6; f.probe_res.modes = 0x333;
    f.probe_res.s[0] = {1234, 0x0102, 0x0304, 0x0506, 0x21, 0x22};
    f.probe_res.s[1] = {500001, 0xFFFF, 0x0010, 0xFFFF, 0x00, 0x03};
    CHECK_EQ(run(f, request(0x2A, 1, {0x28, 0, 0xF4, 0x01}), r), 1);
    check_header(r, 0x2A, 1, Status::Ok, 7 + 2 * 12);
    check_bytes(r, kRspHeader, {2, 2, 0x00, 0x20, 6, 0x33, 0x03});
    check_bytes(r, kRspHeader + 7, {0xD2, 0x04, 0, 0, 0x02, 0x01, 0x04, 0x03, 0x06, 0x05, 0x21, 0x22});
    check_bytes(r, kRspHeader + 19, {0x21, 0xA1, 0x07, 0x00, 0xFF, 0xFF, 0x10, 0x00, 0xFF, 0xFF, 0x00, 0x03});
    CHECK_EQ(f.probe_sw0, 0x28); CHECK_EQ(f.probe_pc, 0); CHECK_EQ(f.probe_ms, 500); CHECK_EQ(f.probe_modes, 0xFFFF);
    // A 6 byte payload carries the pin modes.
    CHECK_EQ(run(f, request(0x2A, 2, {0x08, 5, 0x0A, 0x00, 0x88, 0x03}), r), 1);
    check_header(r, 0x2A, 2, Status::Ok, 7 + 2 * 12);
    CHECK_EQ(f.probe_sw0, 0x08); CHECK_EQ(f.probe_pc, 5); CHECK_EQ(f.probe_ms, 10); CHECK_EQ(f.probe_modes, 0x388);
    // Four samples fit one frame.
    f.probe_res.n = 4;
    CHECK_EQ(run(f, request(0x2A, 3, {0x28, 0, 0xF4, 0x01}), r), 1);
    check_header(r, 0x2A, 3, Status::Ok, 7 + 4 * 12);
    f.probe_res.n = 2;
    // The pure rules refuse before the backend is called.
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x2A, 4, {0x20, 1, 0xF4, 0x01}), r), 1);      // VCONN_CC2 with PC13 high
    check_header(r, 0x2A, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2A, 5, {0x22, 0, 0xF4, 0x01}), r), 1);      // VCONN_CC2 + PDWN2
    check_header(r, 0x2A, 5, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2A, 6, {0x28, 0, 0x09, 0x00}), r), 1);      // 9 ms
    check_header(r, 0x2A, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2A, 7, {0x28, 8, 0xF4, 0x01}), r), 1);      // PC level above 7
    check_header(r, 0x2A, 7, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x2A, 8, {0x28, 0, 0xF4}), r), 1);            // length 3 or 5 or 0
    check_header(r, 0x2A, 8, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2A, 9, {0x28, 0, 0xF4, 0x01, 0x33}), r), 1);
    check_header(r, 0x2A, 9, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2A, 10, {}), r), 1);
    check_header(r, 0x2A, 10, Status::BadLength, 0);
    // The backend's refusal comes back as its status, with no payload.
    f.probe_status = Status::Busy;
    CHECK_EQ(run(f, request(0x2A, 11, {0x28, 0, 0xF4, 0x01}), r), 1);
    check_header(r, 0x2A, 11, Status::Busy, 0);
}

// DebugEeprom (0x2B), read-only 24Cxx dump. Probe [0, bus] -> [bus, ack_mask, dev7, 16 sample bytes]; read
// [1, bus, abytes, sel, off u16, len] -> [err, off u16, n, n bytes] (err 1 = NACK: n 0, no data). The pure rules refuse first.
static void test_debug_eeprom() {
    Fake f; Frame r;
    f.ee_probe.ack_mask = 0x03; f.ee_probe.dev7 = 0x50;
    for (size_t i = 0; i < sizeof f.ee_probe.sample; i++) f.ee_probe.sample[i] = uint8_t(0xA0 + i);
    CHECK_EQ(run(f, request(0x2B, 1, {0, 1}), r), 1);
    check_header(r, 0x2B, 1, Status::Ok, 19);
    check_bytes(r, kRspHeader, {1, 0x03, 0x50, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4});
    check_bytes(r, kRspHeader + 15, {0xAC, 0xAD, 0xAE, 0xAF});
    CHECK_EQ(f.ee_bus, 1);
    // One-byte addressing: offset 0x0420 is block 4 (device 0x54), word address 0x20.
    CHECK_EQ(run(f, request(0x2B, 2, {1, 0, 1, 0, 0x20, 0x04, 32}), r), 1);
    check_header(r, 0x2B, 2, Status::Ok, 4 + 32);
    check_bytes(r, kRspHeader, {0, 0x20, 0x04, 32, 0x10, 0x11, 0x12});
    check_bytes(r, kRspHeader + 4 + 29, {0x2D, 0x2E, 0x2F});
    CHECK_EQ(f.ee_bus, 0); CHECK_EQ(f.ee_addr.dev7, 0x54); CHECK_EQ(f.ee_addr.nword, 1); CHECK_EQ(f.ee_addr.word[0], 0x20);
    CHECK_EQ(int(f.ee_len), 32);
    // Two-byte addressing with the chip's A0 pin high: device 0x51, word address 0x12 0x34.
    CHECK_EQ(run(f, request(0x2B, 3, {1, 1, 2, 1, 0x34, 0x12, 8}), r), 1);
    check_header(r, 0x2B, 3, Status::Ok, 4 + 8);
    check_bytes(r, kRspHeader, {0, 0x34, 0x12, 8, 0x10});
    CHECK_EQ(f.ee_bus, 1); CHECK_EQ(f.ee_addr.dev7, 0x51); CHECK_EQ(f.ee_addr.nword, 2);
    CHECK_EQ(f.ee_addr.word[0], 0x12); CHECK_EQ(f.ee_addr.word[1], 0x34);
    // A device that does not answer: err 1, no data.
    f.ee_err = k2::eeprom::Err::Nack;
    CHECK_EQ(run(f, request(0x2B, 4, {1, 0, 1, 0, 0, 0, 16}), r), 1);
    check_header(r, 0x2B, 4, Status::Ok, 4);
    check_bytes(r, kRspHeader, {1, 0, 0, 0});
    // A busy K2 (charger test running) is the Busy status for both ops.
    f.ee_err = k2::eeprom::Err::Busy;
    CHECK_EQ(run(f, request(0x2B, 5, {1, 0, 1, 0, 0, 0, 16}), r), 1);
    check_header(r, 0x2B, 5, Status::Busy, 0);
    CHECK_EQ(run(f, request(0x2B, 6, {0, 0}), r), 1);
    check_header(r, 0x2B, 6, Status::Busy, 0);
    f.ee_err = k2::eeprom::Err::Ok;
    // Refusals never reach the backend.
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x2B, 7, {4, 0}), r), 1);                       // unknown op
    check_header(r, 0x2B, 7, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 8, {0, 2}), r), 1);                       // bus 2
    check_header(r, 0x2B, 8, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 9, {1, 0, 3, 0, 0, 0, 8}), r), 1);        // 3 address bytes
    check_header(r, 0x2B, 9, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 10, {1, 0, 1, 0, 0, 0, 0}), r), 1);       // length 0
    check_header(r, 0x2B, 10, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 11, {1, 0, 1, 0, 0, 0, 33}), r), 1);      // longer than a chunk
    check_header(r, 0x2B, 11, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 12, {1, 0, 1, 0, 0xF0, 0x00, 32}), r), 1);   // crosses a 256 byte block
    check_header(r, 0x2B, 12, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 13, {1, 0, 1, 0, 0x00, 0x08, 8}), r), 1);    // past 2 KB
    check_header(r, 0x2B, 13, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x2B, 14, {1, 0, 2, 0, 0xE1, 0xFF, 32}), r), 1);   // past 64 KB
    check_header(r, 0x2B, 14, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x2B, 15, {0}), r), 1);                         // lengths: probe 2, read 7
    check_header(r, 0x2B, 15, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2B, 16, {1, 0, 1, 0, 0, 0}), r), 1);
    check_header(r, 0x2B, 16, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x2B, 17, {}), r), 1);
    check_header(r, 0x2B, 17, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
}

// DebugEeprom op 2, the one write: [2, 12 expected old bytes] -> [err, flags, before[12], after[12]]. The payload carries nothing
// but the expected bytes (no bus, address, length or value); any other length is refused before the backend is called.
static std::vector<uint8_t> request_v(uint8_t cmd, uint8_t seq, const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, cmd, seq, static_cast<uint8_t>(payload.size())};
    v.insert(v.end(), payload.begin(), payload.end());
    v.resize(kFrameSize, 0);
    return v;
}

static void test_debug_eeprom_page_cas() {
    Fake f; Frame r;
    std::vector<uint8_t> pl = {3, 0x10, 0x05};                                      // op 3, offset 0x510 LE
    for (int i = 0; i < 16; i++) pl.push_back(0xFF);                               // expected: blank
    for (int i = 0; i < 16; i++) pl.push_back(uint8_t(i));                         // new bytes
    f.page_res.err = k2::eeprom::PageErr::Ok; f.page_res.before_valid = true; f.page_res.after_valid = true;
    f.page_res.before.fill(0xFF);
    for (int i = 0; i < 16; i++) f.page_res.after[i] = uint8_t(i);
    CHECK_EQ(run(f, request_v(0x2B, 1, pl), r), 1);
    check_header(r, 0x2B, 1, Status::Ok, 34);
    check_bytes(r, kRspHeader, {0, 3, 0xFF, 0xFF});                                // err, flags, before[]
    check_bytes(r, kRspHeader + 2 + 16, {0, 1, 2, 3});                             // after[]
    CHECK_EQ(f.page_off, 0x510);
    CHECK_EQ(int(f.page_exp[15]), 0xFF); CHECK_EQ(int(f.page_next[15]), 15);
    // Busy is the Busy status; a mismatch is an OK reply carrying err 2.
    f.page_res.err = k2::eeprom::PageErr::Busy;
    CHECK_EQ(run(f, request_v(0x2B, 2, pl), r), 1);
    check_header(r, 0x2B, 2, Status::Busy, 0);
    f.page_res.err = k2::eeprom::PageErr::Mismatch; f.page_res.after_valid = false;
    CHECK_EQ(run(f, request_v(0x2B, 3, pl), r), 1);
    check_header(r, 0x2B, 3, Status::Ok, 34);
    check_bytes(r, kRspHeader, {2, 1});
    // Never reaches the backend: an unaligned page, an offset past the 24C16, a wrong length.
    const int calls = f.calls;
    auto bad = pl; bad[1] = 0x18;
    CHECK_EQ(run(f, request_v(0x2B, 4, bad), r), 1);
    check_header(r, 0x2B, 4, Status::BadArg, 0);
    bad = pl; bad[1] = 0x00; bad[2] = 0x08;
    CHECK_EQ(run(f, request_v(0x2B, 5, bad), r), 1);
    check_header(r, 0x2B, 5, Status::BadArg, 0);
    bad = pl; bad.pop_back();
    CHECK_EQ(run(f, request_v(0x2B, 6, bad), r), 1);
    check_header(r, 0x2B, 6, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
}

static void test_debug_eeprom_cal_clear() {
    Fake f; Frame r;
    const uint8_t exp[12] = {0x00, 0x60, 0xF0, 0xFF, 0xCF, 0xFE, 0xFF, 0xFF, 0xA2, 0x4E, 0xFB, 0xFF};
    std::vector<uint8_t> pl = {2};
    pl.insert(pl.end(), exp, exp + 12);
    f.cal_res.err = k2::eeprom::CalErr::Ok; f.cal_res.before_valid = true; f.cal_res.after_valid = true;
    for (int i = 0; i < 12; i++) f.cal_res.before[i] = exp[i];
    CHECK_EQ(run(f, request_v(0x2B, 1, pl), r), 1);
    check_header(r, 0x2B, 1, Status::Ok, 26);
    check_bytes(r, kRspHeader, {0, 3, 0x00, 0x60, 0xF0, 0xFF, 0xCF});             // err, flags, before[]
    check_bytes(r, kRspHeader + 2 + 11, {0xFF, 0, 0, 0});                          // last before byte, first after bytes
    for (int i = 0; i < 12; i++) CHECK_EQ(int(f.cal_expect[i]), int(exp[i]));      // handed over unchanged
    CHECK_EQ(f.calls, 1);
    // A refusal by the firmware (the chip holds something else) is still an OK reply carrying err 1 and what was read.
    f.cal_res.err = k2::eeprom::CalErr::Mismatch; f.cal_res.after_valid = false;
    CHECK_EQ(run(f, request_v(0x2B, 2, pl), r), 1);
    check_header(r, 0x2B, 2, Status::Ok, 26);
    check_bytes(r, kRspHeader, {1, 1, 0x00, 0x60});
    // Busy (a charger test runs) is the Busy status.
    f.cal_res.err = k2::eeprom::CalErr::Busy;
    CHECK_EQ(run(f, request_v(0x2B, 3, pl), r), 1);
    check_header(r, 0x2B, 3, Status::Busy, 0);
    // Wrong lengths never reach the backend: no expectation, a short one, a long one, one extra byte (a would-be offset or length).
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x2B, 4, {2}), r), 1);
    check_header(r, 0x2B, 4, Status::BadLength, 0);
    for (size_t n : {size_t(1), size_t(11), size_t(13), size_t(14), size_t(32)}) {
        std::vector<uint8_t> bad(1 + n, 0xAA); bad[0] = 2;
        CHECK_EQ(run(f, request_v(0x2B, 5, bad), r), 1);
        check_header(r, 0x2B, 5, Status::BadLength, 0);
    }
    CHECK_EQ(f.calls, calls);
}

static void test_emarker_probe() {
    Fake f; Frame r;
    // The probe: no payload = the default VCONN levels (PC13/14/15 low); three raw samples are enough to show the layout.
    f.ra_res.refusal = 0; f.ra_res.flags = 2; f.ra_res.n = 3; f.ra_res.sw0 = 0x00; f.ra_res.sw1 = 0x20; f.ra_res.pc = 6;
    f.ra_res.vconn_pc = 0; f.ra_res.vbus_max_mv = 0x0102;
    f.ra_res.s[0] = {0x0008, 0x083A}; f.ra_res.s[1] = {0x0100, 0xFFFF}; f.ra_res.s[2] = {0x0FFF, 0x0000};
    CHECK_EQ(run(f, request(0x56, 1, {}), r), 1);
    check_header(r, 0x56, 1, Status::Ok, 9 + 3 * 4);
    check_bytes(r, kRspHeader, {0, 2, 3, 0x00, 0x20, 6, 0, 0x02, 0x01});
    check_bytes(r, kRspHeader + 9, {0x08, 0x00, 0x3A, 0x08, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0x0F, 0x00, 0x00});
    CHECK_EQ(f.ra_pc, 0);
    // The full nine samples fit one frame (9 + 36 = 45).
    f.ra_res.n = 9;
    CHECK_EQ(run(f, request(0x56, 2, {6}), r), 1);
    check_header(r, 0x56, 2, Status::Ok, 9 + 9 * 4);
    CHECK_EQ(f.ra_pc, 6);                                    // PC14 and PC15 closed for the VCONN phases
    f.ra_res.n = 3;
    // The pure argument rules refuse before the backend is called, and name the rule.
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x56, 3, {1}), r), 1);          // PC13 high is an Ra on CC1: never with VCONN
    check_header(r, 0x56, 3, Status::BadArg, 1);
    CHECK_EQ(r[6], 2);                                       // ArgError::VconnRail
    CHECK_EQ(run(f, request(0x56, 4, {8}), r), 1);
    check_header(r, 0x56, 4, Status::BadArg, 1);
    CHECK_EQ(r[6], 1);                                       // ArgError::Pc
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x56, 5, {0, 0}), r), 1);
    check_header(r, 0x56, 5, Status::BadLength, 0);
    // A refusal is Busy with its reason as the one-byte payload; nothing else rides with it.
    f.ra_status = Status::Busy; f.ra_res.refusal = 6;       // Refusal::VbusHigh
    CHECK_EQ(run(f, request(0x56, 6, {}), r), 1);
    check_header(r, 0x56, 6, Status::Busy, 1);
    CHECK_EQ(r[6], 6);
}

static void test_debug_fake_pdos() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x20, 3, {7}), r), 1);
    check_header(r, 0x20, 3, Status::Ok, 1);
    CHECK_EQ(r[6], 7);
    CHECK_EQ(f.fake_n, 7);
    CHECK_EQ(run(f, request(0x20, 4, {0}), r), 1);          // 0 clears the override
    check_header(r, 0x20, 4, Status::Ok, 1);
    CHECK_EQ(f.fake_n, 0);
    f.fake_n = -1;
    CHECK_EQ(run(f, request(0x20, 5, {12}), r), 1);         // more than MAX_PDOS
    check_header(r, 0x20, 5, Status::BadArg, 0);
    CHECK_EQ(f.fake_n, -1);
    CHECK_EQ(run(f, request(0x20, 6, {}), r), 1);
    check_header(r, 0x20, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x20, 7, {1, 2}), r), 1);
    check_header(r, 0x20, 7, Status::BadLength, 0);
    f.fake_status = Status::Busy;
    CHECK_EQ(run(f, request(0x20, 8, {2}), r), 1);
    check_header(r, 0x20, 8, Status::Busy, 0);
}

static void test_stream_frame() {
    Frame r; r.fill(0xEE);
    const uint8_t rle[3] = {0x01, 0x34, 0x12};
    size_t n = build_stream_frame(r, 9, 4, kShotFlagLast, rle);
    CHECK_EQ(n, 11);
    const uint8_t want[11] = {0xA6, 0x4B, 0x8A, 9, 0, 5, 4, 1, 0x01, 0x34, 0x12};
    CHECK_EQ(memcmp(r.data(), want, 11), 0);
    CHECK_EQ(r[11], 0);                      // zero padded
    // Oversize chunks are cut to kShotChunk (56) bytes: the frame never exceeds 64 bytes.
    std::array<uint8_t, 80> big{};
    n = build_stream_frame(r, 1, 0, 0, big);
    CHECK_EQ(n, 64);
    CHECK_EQ(r[5], 58);
}

// Ui::IdResult -> wire: the inline refusal gets its own answer (BadArg + pd::Err::Inline, like the
// PD ops), a running charger test stays Busy. ROADMAP row "Inline Identify refusal answers busy".
static void test_identify_refusal_wire_mapping() {
    using R = k2::Ui::IdResult;
    const auto w_start = k2::identify_refusal_wire(R::Started);
    CHECK_EQ(int(w_start.status), int(Status::Ok));
    CHECK_EQ(w_start.err, 0);
    const auto w_busy = k2::identify_refusal_wire(R::Refused);
    CHECK_EQ(int(w_busy.status), int(Status::Busy));   // a running charger test stays "busy"
    CHECK_EQ(w_busy.err, 0);
    const auto w_nodev = k2::identify_refusal_wire(R::NoDevice);
    CHECK_EQ(int(w_nodev.status), int(Status::BadArg));
    CHECK_EQ(w_nodev.err, 0);
    const auto w_inline = k2::identify_refusal_wire(R::Inline);
    CHECK_EQ(int(w_inline.status), int(Status::BadArg));
    CHECK_EQ(w_inline.err, static_cast<uint8_t>(k2::pd::Err::Inline));
}

// PD_ATTACH (0x48): [mv u16] | [mv u16, ma u16] | [mv u16, ma u16, flags]; flags bit0 = confirm (the PD_REQUEST bit), nothing
// else. A target above 5 V is refused by the backend without it (NeedConfirm); the refusals ride the reply like PD_REQUEST's:
// status + one err byte (BadArg + Inline for an inline link, Busy for a run that owns the ports), no snapshot.
static void test_pd_detach_wire() {
    Fake f; Frame r;
    f.detach_result = {0, 0x01020304, 20010};
    CHECK_EQ(run(f, request(0x4F, 1, {}), r), 1);
    check_header(r, 0x4F, 1, Status::Ok, 7);
    check_bytes(r, kRspHeader, {0, 4, 3, 2, 1, 0x2A, 0x4E});
    f.detach_result = {1, 500, 0};                                                // already: ok, the old time
    run(f, request(0x4F, 2, {}), r);
    check_header(r, 0x4F, 2, Status::Ok, 7);
    check_bytes(r, kRspHeader, {1, 0xF4, 1, 0, 0, 0, 0});
    for (uint8_t why = 2; why <= 5; why++) {                                      // a refusal: Busy and the reason alone
        f.detach_result = {why, 0, 0};
        run(f, request(0x4F, 3, {}), r);
        check_header(r, 0x4F, 3, Status::Busy, 1);
        check_bytes(r, kRspHeader, {why});
    }
    run(f, request(0x4F, 4, {0}), r);                                             // no payload
    check_header(r, 0x4F, 4, Status::BadLength, 0);
    CHECK_EQ(f.detaches, 6);
    f.trig_detached = 1;                                                          // `pd status` says it in byte 33
    run(f, request(0x43, 5, {}), r);
    check_header(r, 0x43, 5, Status::Ok, 44);
    check_bytes(r, kRspHeader + 33, {1, 0, 0});
    f.trig_cable = 2; f.trig_asked = 1;                                           // the port's cable and `asked`: bytes 34, 35
    run(f, request(0x43, 6, {}), r);
    check_bytes(r, kRspHeader + 33, {1, 2, 1});
}

static void test_pd_attach_wire() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x48, 1, {0x88, 0x13}), r), 1);                       // 5000 mV
    check_header(r, 0x48, 1, Status::Ok, 44);   // the pd status payload: 18 + trial_line, trial_moves, auto_hold, observed contract (6), contract (5), cut_line, detached, cable, cable_asked, asked_mv/ma, offered_ma (6)
    CHECK_EQ(f.attach_mv, 5000); CHECK_EQ(f.attach_ma, 0); CHECK_EQ(f.attach_confirm, false); CHECK_EQ(f.attaches, 1);
    run(f, request(0x48, 2, {0x28, 0x23, 0xB8, 0x0B}), r);                        // 9000 mV, 3000 mA, no flags byte
    check_header(r, 0x48, 2, Status::Ok, 44);   // the pd status payload: 18 + trial_line, trial_moves, auto_hold, observed contract (6), contract (5), cut_line, detached, cable, cable_asked, asked_mv/ma, offered_ma (6)
    CHECK_EQ(f.attach_mv, 9000); CHECK_EQ(f.attach_ma, 3000); CHECK_EQ(f.attach_confirm, false);
    run(f, request(0x48, 3, {0x28, 0x23, 0xB8, 0x0B, 1}), r);                     // + flags 1: confirm
    check_header(r, 0x48, 3, Status::Ok, 44);   // the pd status payload: 18 + trial_line, trial_moves, auto_hold, observed contract (6), contract (5), cut_line, detached, cable, cable_asked, asked_mv/ma, offered_ma (6)
    CHECK_EQ(f.attach_mv, 9000); CHECK_EQ(f.attach_confirm, true); CHECK_EQ(f.attaches, 3);
    run(f, request(0x48, 4, {0x28, 0x23, 0, 0, 0}), r);                           // flags 0: no confirm
    check_header(r, 0x48, 4, Status::Ok, 44);   // the pd status payload: 18 + trial_line, trial_moves, auto_hold, observed contract (6), contract (5), cut_line, detached, cable, cable_asked, asked_mv/ma, offered_ma (6)
    CHECK_EQ(f.attach_confirm, false); CHECK_EQ(f.attaches, 4);
    run(f, request(0x48, 5, {0x28, 0x23, 0, 0, 2}), r);                           // unknown flag bits (bit1 is over-load: not for attach)
    check_header(r, 0x48, 5, Status::BadArg, 0);
    run(f, request(0x48, 6, {0x28, 0x23, 0, 0, 0x80}), r);
    check_header(r, 0x48, 6, Status::BadArg, 0);
    CHECK_EQ(f.attaches, 4);                                                      // refused before the backend
    // the optional sixth byte is the port's cable: absent = keep, 0 = none, n = built-in identity n - 1
    CHECK_EQ(f.attach_cable, k2::port_cable::kKeep);
    run(f, request(0x48, 11, {0x88, 0x13, 0, 0, 0, 2}), r);
    check_header(r, 0x48, 11, Status::Ok, 44);
    CHECK_EQ(f.attach_cable, 2); CHECK_EQ(f.attach_confirm, false);
    run(f, request(0x48, 12, {0x28, 0x23, 0, 0, 1, 0}), r);
    CHECK_EQ(f.attach_cable, 0); CHECK_EQ(f.attach_confirm, true);
    run(f, request(0x48, 13, {0x88, 0x13, 0, 0, 0, k2::port_cable::kLast}), r);
    CHECK_EQ(f.attach_cable, k2::port_cable::kLast); CHECK_EQ(f.attaches, 7);
    run(f, request(0x48, 14, {0x88, 0x13, 0, 0, 0, k2::port_cable::kLast + 1}), r);
    check_header(r, 0x48, 14, Status::BadArg, 0);
    run(f, request(0x48, 15, {0x88, 0x13, 0, 0, 0, k2::port_cable::kKeep}), r);
    check_header(r, 0x48, 15, Status::BadArg, 0);
    CHECK_EQ(f.attaches, 7);
    // a saved cable: [.. flags, kSaved, seq u16]; every shorter frame above reads as before
    run(f, request(0x48, 16, {0x88, 0x13, 0, 0, 0, k2::port_cable::kSaved, 0x02, 0x01}), r);
    check_header(r, 0x48, 16, Status::Ok, 44);
    CHECK_EQ(f.attach_cable, k2::port_cable::kSaved); CHECK_EQ(f.attach_seq, 0x0102); CHECK_EQ(f.attaches, 8);
    run(f, request(0x48, 17, {0x88, 0x13, 0, 0, 0, k2::port_cable::kSaved, 0, 0}), r);
    check_header(r, 0x48, 17, Status::BadArg, 0);                                 // a saved cable needs its id
    run(f, request(0x48, 18, {0x88, 0x13, 0, 0, 0, 2, 1, 0}), r);
    check_header(r, 0x48, 18, Status::BadArg, 0);                                 // only kSaved carries an id
    run(f, request(0x48, 19, {0x88, 0x13, 0, 0, 0, k2::port_cable::kSaved}), r);
    check_header(r, 0x48, 19, Status::BadArg, 0);                                 // and never goes without one
    CHECK_EQ(f.attaches, 8);
    f.attaches = 7;
    // only 2, 4, 5, 6 or 8 bytes
    run(f, request(0x48, 7, {}), r);                         check_header(r, 0x48, 7, Status::BadLength, 0);
    run(f, request(0x48, 7, {0}), r);                        check_header(r, 0x48, 7, Status::BadLength, 0);
    run(f, request(0x48, 7, {0, 0, 0}), r);                  check_header(r, 0x48, 7, Status::BadLength, 0);
    run(f, request(0x48, 7, {0, 0, 0, 0, 0, 0, 0}), r);      check_header(r, 0x48, 7, Status::BadLength, 0);
    run(f, request(0x48, 7, {0, 0, 0, 0, 0, 0, 0, 0, 0}), r); check_header(r, 0x48, 7, Status::BadLength, 0);
    CHECK_EQ(f.attaches, 7);
    f.attach_verdict = {Status::BadArg, 5};                                       // inline: the status the other inline refusals use
    run(f, request(0x48, 8, {0x88, 0x13}), r);
    check_header(r, 0x48, 8, Status::BadArg, 1);
    check_bytes(r, kRspHeader, {5});
    f.attach_verdict = {Status::Busy, 6};                                         // a charger test / FC release owns the ports
    run(f, request(0x48, 9, {0x88, 0x13}), r);
    check_header(r, 0x48, 9, Status::Busy, 1);
    check_bytes(r, kRspHeader, {6});
    f.attach_verdict = {Status::Busy, 6, 3};                                      // the driver's gate is named (pd::BusyWhy)
    run(f, request(0x48, 9, {0x88, 0x13}), r);
    check_header(r, 0x48, 9, Status::Busy, 2);
    check_bytes(r, kRspHeader, {6, 3});
    f.attach_verdict = {Status::NeedConfirm, 0};                                  // above 5 V without the flag
    run(f, request(0x48, 10, {0x28, 0x23}), r);
    check_header(r, 0x48, 10, Status::NeedConfirm, 1);
    check_bytes(r, kRspHeader, {0});
}

static void test_active_pd_commands() {
    Fake f; Frame r;
    // PD_REQUEST: [pos, flags, mv u16, ma u16] -> [err]
    CHECK_EQ(run(f, request(0x41, 1, {4, 1, 0x20, 0x4E, 0xB8, 0x0B}), r), 1);
    check_header(r, 0x41, 1, Status::Ok, 1);
    check_bytes(r, kRspHeader, {0});
    CHECK_EQ(f.rq_pos, 4); CHECK_EQ(f.rq_mv, 0x4E20); CHECK_EQ(f.rq_ma, 0x0BB8); CHECK_EQ(f.rq_confirm, true);
    CHECK_EQ(run(f, request(0x41, 2, {2, 0, 0, 0, 0, 0}), r), 1);
    CHECK_EQ(f.rq_confirm, false);                       // flag bit 0 only
    CHECK_EQ(f.rq_over_load, false);
    CHECK_EQ(run(f, request(0x41, 6, {6, 3, 0x7C, 0x15, 0xD0, 0x07}), r), 1);
    CHECK_EQ(f.rq_pos, 6); CHECK_EQ(f.rq_confirm, true); CHECK_EQ(f.rq_over_load, true);   // bits 0 + 1
    CHECK_EQ(run(f, request(0x41, 7, {6, 2, 0x7C, 0x15, 0xD0, 0x07}), r), 1);
    CHECK_EQ(f.rq_confirm, false); CHECK_EQ(f.rq_over_load, true);   // over-load alone: bit 1 only
    f.rq_result = {Status::NeedConfirm, 0};
    run(f, request(0x41, 3, {2, 0, 0, 0, 0, 0}), r);
    check_header(r, 0x41, 3, Status::NeedConfirm, 1);
    f.rq_result = {Status::BadArg, 3};
    run(f, request(0x41, 4, {9, 1, 0, 0, 0, 0}), r);
    check_header(r, 0x41, 4, Status::BadArg, 1);
    check_bytes(r, kRspHeader, {3});
    f.rq_result = {Status::Busy, 6, 6};                  // a refusal that names its gate: the err byte, then pd::BusyWhy
    run(f, request(0x41, 4, {9, 1, 0, 0, 0, 0}), r);
    check_header(r, 0x41, 4, Status::Busy, 2);
    check_bytes(r, kRspHeader, {6, 6});
    f.rq_result = {Status::Busy, 6};                     // no reason known: the one-byte reply of before
    run(f, request(0x41, 4, {9, 1, 0, 0, 0, 0}), r);
    check_header(r, 0x41, 4, Status::Busy, 1);
    f.rq_result = {};
    run(f, request(0x41, 5, {1, 0}), r);                 // short payload
    check_header(r, 0x41, 5, Status::BadLength, 0);
    // PD_RESET takes an optional flag byte (bit0 confirm, bit1 inline lab-only, kPdFlagResetInline); PD_RELEASE takes none
    run(f, request(0x42, 6, {}), r);
    check_header(r, 0x42, 6, Status::Ok, 1);
    CHECK_EQ(f.resets, 1); CHECK_EQ(f.reset_flags, 0);        // empty payload: flags 0, as an older client sends
    run(f, request(0x44, 7, {}), r);
    check_header(r, 0x44, 7, Status::Ok, 1);
    CHECK_EQ(f.releases, 1);
    run(f, request(0x42, 8, {3}), r);                        // --inline --confirm -> flags 0x03, one reset
    check_header(r, 0x42, 8, Status::Ok, 1);
    CHECK_EQ(f.resets, 2); CHECK_EQ(f.reset_flags, 3);
    run(f, request(0x42, 10, {2}), r);                       // --inline alone -> flags 0x02 reaches the backend
    check_header(r, 0x42, 10, Status::Ok, 1);
    CHECK_EQ(f.resets, 3); CHECK_EQ(f.reset_flags, 2);
    run(f, request(0x42, 11, {0xFC}), r);                    // unknown bits refused
    check_header(r, 0x42, 11, Status::BadArg, 0);
    CHECK_EQ(f.resets, 3);
    run(f, request(0x42, 12, {1, 0}), r);                    // two bytes refused
    check_header(r, 0x42, 12, Status::BadLength, 0);
    CHECK_EQ(f.resets, 3);
    run(f, request(0x44, 13, {0}), r);                       // PD_RELEASE still takes no payload
    check_header(r, 0x44, 13, Status::BadLength, 0);
    CHECK_EQ(f.releases, 1);
    // PD_HANDBACK (0x49, phase-1 lab op): optional [flags] with bit0 confirm only; the reply carries the verdict byte
    run(f, request(0x49, 14, {}), r);
    check_header(r, 0x49, 14, Status::Ok, 1);
    CHECK_EQ(f.hb_calls, 1); CHECK_EQ(f.hb_flags, 0);         // empty payload: flags 0, as an older client sends
    check_bytes(r, kRspHeader, {0});                          // verdict Allowed = 0
    run(f, request(0x49, 15, {1}), r);                         // --confirm -> flags 0x01
    check_header(r, 0x49, 15, Status::Ok, 1);
    CHECK_EQ(f.hb_calls, 2); CHECK_EQ(f.hb_flags, 1);
    f.hb_result = {Status::Ok, 4};                             // a refusal verdict rides the payload too
    run(f, request(0x49, 16, {1}), r);
    check_header(r, 0x49, 16, Status::Ok, 1);
    check_bytes(r, kRspHeader, {4});
    run(f, request(0x49, 17, {2}), r);                         // unknown flag bits refused
    check_header(r, 0x49, 17, Status::BadArg, 0);
    CHECK_EQ(f.hb_calls, 3);
    run(f, request(0x49, 18, {1, 0}), r);                      // two bytes refused
    check_header(r, 0x49, 18, Status::BadLength, 0);
    CHECK_EQ(f.hb_calls, 3);
    // PD_TRIGGER_STATUS
    f.trig_pin = 2;   // an Rd pinned on CC2 (pd-reread --pin): the appended pin byte carries it
    f.trig_line = 2; f.trig_moves = 1; f.trig_auto = 1;   // auto_hold: the driver's own PDO 1 answer; the direct-plug schedule is live on CC2 after one move: the two bytes appended after pin
    run(f, request(0x43, 9, {}), r);
    check_header(r, 0x43, 9, Status::Ok, 13 + 4 + 1 + 2 + 1 + 6 + 5 + 1 + 1 + 2 + 6 + 2);   // [..., hard_resets u32], then appended source_hard_resets u32, pin u8, trial_line u8, trial_moves u8, auto_hold u8, observed contract (6), contract (5), cut_line u8, detached u8, cable u8, cable_asked u8, asked_mv u16, asked_ma u16, offered_ma u16, cable_seq u16 (older clients read the first 13/17/18/20/21/27/32/33/34 bytes)
    check_bytes(r, kRspHeader, {5, 1, 1, 0, 4, 0x20, 0x4E, 0xB8, 0x0B, 4, 3, 2, 1, 8, 7, 6, 5, 2, 2, 1, 1});
    f.trig_pin = 0; f.trig_line = 0; f.trig_moves = 0; f.trig_auto = 0;
    // USB_LINK
    run(f, request(0x46, 11, {}), r);
    check_header(r, 0x46, 11, Status::Ok, 9 + 19);
    check_bytes(r, kRspHeader, {5, 2, 3, 4, 1, 0x40, 0x9C, 0, 0, 'U', 'S', 'B', '4', ' ', '4', '0', 'G', ' ', 'T', 'B', 'T', '4', ' ', '(', 'n', 'e', 'g', ')'});
    run(f, request(0x46, 14, {1}), r);   // the detail block: tbt_seen, dp_seen, cable, adv, then five u32 words
    check_header(r, 0x46, 14, Status::Ok, 24);
    check_bytes(r, kRspHeader, {5, 6, 0x11, 3, 1, 0, 0, 0, 0x46, 0x3C, 0, 0, 0x01, 0x00, 0x08, 0x00,
                                0x04, 0x03, 0x02, 0x01, 0x14, 0x13, 0x12, 0x11});
    run(f, request(0x46, 15, {2}), r);
    check_header(r, 0x46, 15, Status::BadArg, 0);
    run(f, request(0x46, 16, {1, 0}), r);
    check_header(r, 0x46, 16, Status::BadLength, 0);
    // PD_MATCH
    run(f, request(0x45, 12, {}), r);
    check_header(r, 0x45, 12, Status::Ok, 21);
    check_bytes(r, kRspHeader, {1, 1, 0, 2, 3, 2, 2, 0xE0, 0x2E, 0xB8, 0x0B, 0xB8, 0x0B, 0x84, 0x03, 0x98, 0x3A, 0x64, 0x00, 3, 1});
    run(f, request(0x45, 13, {1}), r);
    check_header(r, 0x45, 13, Status::BadLength, 0);
    // IDENTIFY_DEVICE: [op] -> progress
    f.id_result.progress.state = 2; f.id_result.progress.step = 6; f.id_result.progress.ok_mask = 0x0B;
    f.id_result.progress.num_sink_pdos = 1; f.id_result.progress.revision = 0x31200000;
    f.id_result.progress.sink_pdos[0] = 0x0001912C;
    run(f, request(0x40, 10, {1}), r);
    check_header(r, 0x40, 10, Status::Ok, 14);
    CHECK_EQ(f.id_op, 1);
    check_bytes(r, kRspHeader, {2, 6, 0x0B, 0, 0, 1, 0x00, 0x00, 0x20, 0x31, 0x2C, 0x91, 0x01, 0x00});
    f.id_result.status = Status::NeedConfirm;
    run(f, request(0x40, 11, {1}), r);
    check_header(r, 0x40, 11, Status::NeedConfirm, 1);   // a refusal carries one err byte (0 = none)
    check_bytes(r, kRspHeader, {0});
    // an inline refusal: BadArg + pd::Err::Inline in the payload, like the PD ops' inline refusals
    f.id_result.status = Status::BadArg; f.id_result.err = static_cast<uint8_t>(k2::pd::Err::Inline);
    run(f, request(0x40, 12, {1}), r);
    check_header(r, 0x40, 12, Status::BadArg, 1);
    check_bytes(r, kRspHeader, {static_cast<uint8_t>(k2::pd::Err::Inline)});
    run(f, request(0x40, 13, {4}), r);
    check_header(r, 0x40, 13, Status::BadArg, 0);   // op > 3 is refused before the backend: no payload
    // op 3: the second status part (full masks, dual-role reasons, Sink_Capabilities_Extended); never starts anything
    f.id_result.status = Status::Ok; f.id_result.err = 0;
    f.id_result.progress.ok_full = 0x0438; f.id_result.progress.skipped_full = 0x0007; f.id_result.progress.dual_role = 3;
    f.id_result.progress.sink_ext_len = 3; f.id_result.progress.sink_ext[0] = 0x16; f.id_result.progress.sink_ext[2] = 0x60;
    run(f, request(0x40, 15, {3}), r);
    check_header(r, 0x40, 15, Status::Ok, 9);
    CHECK_EQ(f.id_op, 0);
    check_bytes(r, kRspHeader, {0x38, 0x04, 0x07, 0x00, 3, 3, 0x16, 0x00, 0x60});
    f.id_result.progress.sink_ext_len = 24;
    run(f, request(0x40, 16, {3}), r);
    check_header(r, 0x40, 16, Status::Ok, 30);
    run(f, request(0x40, 14, {}), r);
    check_header(r, 0x40, 14, Status::BadLength, 0);
    // PD_REREAD: [op (0 status, 1 start + mask, 2 abort), mask] -> state step mask ok skipped pdos_before pdos_last caps_rx flags
    f.rr_result.info = {2, 5, 15, 8, 3, 6, 7, 1, 1};
    run(f, request(0x47, 20, {1, 15}), r);
    check_header(r, 0x47, 20, Status::Ok, 9);
    check_bytes(r, kRspHeader, {2, 5, 15, 8, 3, 6, 7, 1, 1});
    CHECK_EQ(f.rr_op, 1); CHECK_EQ(f.rr_mask, 15);
    run(f, request(0x47, 21, {0}), r);
    check_header(r, 0x47, 21, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 0);
    run(f, request(0x47, 22, {2}), r);
    check_header(r, 0x47, 22, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 2);
    f.rr_result.status = Status::Busy;   // refused: not in PD mode, no CC, inline or the sink is busy
    run(f, request(0x47, 23, {1, 8}), r);
    check_header(r, 0x47, 23, Status::Busy, 0);
    f.rr_result.status = Status::Ok;
    f.rr_calls = 0;
    run(f, request(0x47, 24, {1}), r);           // start without a mask
    check_header(r, 0x47, 24, Status::BadLength, 0);
    run(f, request(0x47, 25, {1, 0}), r);        // nothing to do
    check_header(r, 0x47, 25, Status::BadArg, 0);
    run(f, request(0x47, 26, {1, 32}), r);       // only five steps
    check_header(r, 0x47, 26, Status::BadArg, 0);
    run(f, request(0x47, 27, {11}), r);          // unknown op
    check_header(r, 0x47, 27, Status::BadArg, 0);
    // op 9 [9, part]: the source's answers, 58 bytes a part; op 10 [10, mask]: a start that asks every question
    uint8_t rec[84];
    for (unsigned i = 0; i < sizeof rec; i++) rec[i] = uint8_t(i);
    f.rr_result.read = rec;
    run(f, request(0x47, 60, {9, 0}), r);
    check_header(r, 0x47, 60, Status::Ok, 58);
    check_bytes(r, kRspHeader, {0, 1, 2, 3});
    run(f, request(0x47, 61, {9, 1}), r);
    check_header(r, 0x47, 61, Status::Ok, 26);
    check_bytes(r, kRspHeader, {58, 59});
    run(f, request(0x47, 62, {9, 2}), r);
    check_header(r, 0x47, 62, Status::BadArg, 0);
    run(f, request(0x47, 63, {9}), r);
    check_header(r, 0x47, 63, Status::BadLength, 0);
    run(f, request(0x47, 64, {10, 15}), r);
    check_header(r, 0x47, 64, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 10);
    run(f, request(0x47, 65, {10, 0}), r);
    check_header(r, 0x47, 65, Status::BadArg, 0);
    // op 8 [8, ms/10] (lab): the Rd off for that many 10 ms steps (Ra kept), then back: the source sees a detach and a fresh attach
    run(f, request(0x47, 70, {8, 3}), r);
    check_header(r, 0x47, 70, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 8); CHECK_EQ(f.rr_mask, 3);
    run(f, request(0x47, 71, {8, 255}), r);
    check_header(r, 0x47, 71, Status::Ok, 9);
    CHECK_EQ(f.rr_mask, 255);
    run(f, request(0x47, 72, {8, 0}), r);        // no gap
    check_header(r, 0x47, 72, Status::BadArg, 0);
    run(f, request(0x47, 73, {8}), r);           // the gap is required
    check_header(r, 0x47, 73, Status::BadLength, 0);
    run(f, request(0x47, 74, {8, 1, 1}), r);
    check_header(r, 0x47, 74, Status::BadLength, 0);
    // op 6 [6, line] (lab): pin the Rd on CC1 / CC2 as a key-mode boot does, 0 releases; op 7 (lab): a Soft_Reset with the Rd kept
    run(f, request(0x47, 60, {6, 2}), r);
    check_header(r, 0x47, 60, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 6); CHECK_EQ(f.rr_mask, 2);
    run(f, request(0x47, 61, {6, 0}), r);
    check_header(r, 0x47, 61, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 6); CHECK_EQ(f.rr_mask, 0);
    run(f, request(0x47, 62, {6, 3}), r);        // only two lines
    check_header(r, 0x47, 62, Status::BadArg, 0);
    run(f, request(0x47, 63, {6}), r);           // the line is required
    check_header(r, 0x47, 63, Status::BadLength, 0);
    run(f, request(0x47, 64, {7}), r);
    check_header(r, 0x47, 64, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 7);
    run(f, request(0x47, 65, {7, 1}), r);        // no argument
    check_header(r, 0x47, 65, Status::BadLength, 0);
    // op 5 [5, on]: the Ra mode (PC13 high, Rd on CC2 alone); on is 0 or 1
    run(f, request(0x47, 50, {5, 1}), r);
    check_header(r, 0x47, 50, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 5); CHECK_EQ(f.rr_mask, 1);
    run(f, request(0x47, 51, {5, 0}), r);
    check_header(r, 0x47, 51, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 5); CHECK_EQ(f.rr_mask, 0);
    f.rr_result.status = Status::Busy;   // refused: sink inline, contract running, ...
    run(f, request(0x47, 52, {5, 1}), r);
    check_header(r, 0x47, 52, Status::Busy, 0);
    f.rr_result.status = Status::Ok;
    f.rr_calls = 0;
    run(f, request(0x47, 53, {5, 2}), r);        // on is a flag
    check_header(r, 0x47, 53, Status::BadArg, 0);
    run(f, request(0x47, 54, {5}), r);           // the flag is required
    check_header(r, 0x47, 54, Status::BadLength, 0);
    CHECK_EQ(f.rr_calls, 0);
    // op 4 [4, line]: the next run's attach scan may take only that CC line (0 = normal, 1, 2)
    run(f, request(0x47, 40, {4, 1}), r);
    check_header(r, 0x47, 40, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 4); CHECK_EQ(f.rr_mask, 1);
    run(f, request(0x47, 41, {4, 0}), r);
    check_header(r, 0x47, 41, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 4); CHECK_EQ(f.rr_mask, 0);
    f.rr_calls = 0;
    run(f, request(0x47, 42, {4, 3}), r);        // only two lines
    check_header(r, 0x47, 42, Status::BadArg, 0);
    run(f, request(0x47, 43, {4}), r);           // the line is required
    check_header(r, 0x47, 43, Status::BadLength, 0);
    CHECK_EQ(f.rr_calls, 0);
    // op 3 [3, mode]: the Get_Sink_Cap_Extended answer (0 silent, 1 Sink_Capabilities_Extended, 2 Not_Supported)
    f.rr_result.status = Status::Ok;
    run(f, request(0x47, 30, {3, 1}), r);
    check_header(r, 0x47, 30, Status::Ok, 9);
    CHECK_EQ(f.rr_op, 3); CHECK_EQ(f.rr_mask, 1);
    f.rr_calls = 0;
    run(f, request(0x47, 31, {3, 3}), r);        // only three modes
    check_header(r, 0x47, 31, Status::BadArg, 0);
    run(f, request(0x47, 32, {3}), r);           // the mode is required
    check_header(r, 0x47, 32, Status::BadLength, 0);
    run(f, request(0x47, 28, {0, 1}), r);        // status takes no mask
    check_header(r, 0x47, 28, Status::BadLength, 0);
    run(f, request(0x47, 29, {}), r);
    check_header(r, 0x47, 29, Status::BadLength, 0);
    CHECK_EQ(f.rr_calls, 0);                     // the backend is never reached by a bad request
    // APPLE_READ (0x4A), lab-only, chunked (one frame holds 58 B): [1] arms -> header; [0, part] reads
    // back part 0 = [armed, why, reads, ok, nfields] or part 1..6 = [part] + one NUL-terminated field
    f.ar_result.info = {1, 1, 16, 16, "Apple Inc.", "30W USB-C Power Adapter", "01030054", "1.0", "0x7003", "TESTSERIAL0000000"};
    run(f, request(0x4A, 60, {1}), r);
    check_header(r, 0x4A, 60, Status::Ok, 5);
    check_bytes(r, kRspHeader, {1, 1, 16, 16, 6});
    CHECK_EQ(f.ar_op, 1);
    run(f, request(0x4A, 61, {0, 0}), r);
    check_header(r, 0x4A, 61, Status::Ok, 5);
    check_bytes(r, kRspHeader, {1, 1, 16, 16, 6});
    CHECK_EQ(f.ar_op, 0);
    run(f, request(0x4A, 62, {0, 2}), r);        // part 2 = the product
    check_header(r, 0x4A, 62, Status::Ok, 1 + 23 + 1);
    check_bytes(r, kRspHeader, {2, '3', '0', 'W', ' ', 'U', 'S', 'B'});
    run(f, request(0x4A, 65, {0, 6}), r);        // part 6 = the serial (a made-up one in tests)
    check_header(r, 0x4A, 65, Status::Ok, 1 + 17 + 1);
    check_bytes(r, kRspHeader, {6, 'T', 'E', 'S', 'T', 'S', 'E', 'R'});
    f.ar_result.status = Status::BadArg; f.ar_result.refusal = 2;   // refused, e.g. inline: the reason is the one-byte payload
    run(f, request(0x4A, 63, {1}), r);
    check_header(r, 0x4A, 63, Status::BadArg, 1);
    check_bytes(r, kRspHeader, {2});
    f.ar_result.status = Status::Ok; f.ar_result.refusal = 0;
    f.ar_calls = 0;
    run(f, request(0x4A, 64, {2}), r);           // op > 1 is refused before the backend
    check_header(r, 0x4A, 64, Status::BadArg, 0);
    run(f, request(0x4A, 66, {}), r);
    check_header(r, 0x4A, 66, Status::BadLength, 0);
    run(f, request(0x4A, 67, {0}), r);           // status needs its part
    check_header(r, 0x4A, 67, Status::BadLength, 0);
    run(f, request(0x4A, 68, {1, 0}), r);        // arm takes no part
    check_header(r, 0x4A, 68, Status::BadLength, 0);
    run(f, request(0x4A, 69, {0, 7}), r);        // only six fields
    check_header(r, 0x4A, 69, Status::BadArg, 0);
    CHECK_EQ(f.ar_calls, 0);
}

// PD_LIMIT (0x4E): [0] status, [1, limit_mw u32 LE] arm, [2] off; every answer is the 48-byte status (see encode_pd_limit).
static void test_pd_limit_wire() {
    Fake f;
    Frame r;
    f.pl_status.state = k2::pd::LimState::Limited;
    f.pl_status.limit_mw = 30000;
    f.pl_status.injections = 2;
    f.pl_status.forged_n = 2;
    f.pl_status.forged[0] = 0x0001912C;
    f.pl_status.forged[1] = 0x0002D12C;
    f.pl_status.req_pos = 2;
    f.pl_status.req_mw = 27000;
    f.pl_status.req_rdo = 0x20000010;
    run(f, request(0x4E, 1, {0}), r);
    check_header(r, 0x4E, 1, Status::Ok, kLimitRspBytes);
    check_bytes(r, kRspHeader, {1, 5, 0, 2, 0, 0, 2, 2, 0x30, 0x75, 0, 0, 0x78, 0x69, 0, 0, 0x10, 0, 0, 0x20, 0x2C, 0x91, 0x01, 0x00});
    check_bytes(r, kRspHeader + 24, {0x2C, 0xD1, 0x02, 0x00, 0, 0, 0, 0});   // the second forged slot, then an empty one
    CHECK_EQ(f.pl_op, 0);
    run(f, request(0x4E, 2, {1, 0x30, 0x75, 0, 0}), r);
    check_header(r, 0x4E, 2, Status::Ok, kLimitRspBytes);
    CHECK_EQ(f.pl_op, 1);
    CHECK_EQ(f.pl_mw, 30000u);
    run(f, request(0x4E, 3, {2}), r);
    check_header(r, 0x4E, 3, Status::Ok, kLimitRspBytes);
    CHECK_EQ(f.pl_op, 2);
    f.pl_state = Status::Busy; f.pl_refusal = 2;   // refused: the pd::LimRefusal is the one-byte payload
    run(f, request(0x4E, 4, {1, 0x30, 0x75, 0, 0}), r);
    check_header(r, 0x4E, 4, Status::Busy, 1);
    check_bytes(r, kRspHeader, {2});
    f.pl_state = Status::Ok; f.pl_refusal = 0;
    f.pl_calls = 0;
    run(f, request(0x4E, 5, {5}), r);                    // unknown op
    check_header(r, 0x4E, 5, Status::BadArg, 0);
    // kLimitConfig (op 4): the armed config in lim_pack's form, read through the status op
    f.pl_status.cfg.fixed = {true, 9000, 2500};
    f.pl_status.cfg.pps = {false, 0, 0};
    run(f, request(0x4E, 20, {4}), r);
    check_header(r, 0x4E, 20, Status::Ok, k2::pd::kLimPackBytes);
    check_bytes(r, kRspHeader, {0x05, 0x28, 0x23, 0xC4, 0x09, 0, 0, 0, 0});
    CHECK_EQ(f.pl_op, 0);
    f.pl_status.state = k2::pd::LimState::Off;           // off: the no-limit default
    run(f, request(0x4E, 21, {4}), r);
    check_bytes(r, kRspHeader, {0x07, 0, 0, 0, 0});
    f.pl_status.state = k2::pd::LimState::Limited;
    run(f, request(0x4E, 22, {4, 0}), r);
    check_header(r, 0x4E, 22, Status::BadLength, 0);
    f.pl_calls = 0;
    run(f, request(0x4E, 6, {}), r);
    check_header(r, 0x4E, 6, Status::BadLength, 0);
    run(f, request(0x4E, 7, {1, 0x30, 0x75}), r);        // arm needs the limit
    check_header(r, 0x4E, 7, Status::BadLength, 0);
    run(f, request(0x4E, 8, {0, 0}), r);                 // status takes nothing
    check_header(r, 0x4E, 8, Status::BadLength, 0);
    run(f, request(0x4E, 9, {1, 0x87, 0x13, 0, 0}), r);  // 4999 mW: below the SPR floor
    check_header(r, 0x4E, 9, Status::BadArg, 0);
    run(f, request(0x4E, 10, {1, 0xA1, 0x86, 1, 0}), r); // 100001 mW: above the SPR ceiling
    check_header(r, 0x4E, 10, Status::BadArg, 0);
    CHECK_EQ(f.pl_calls, 0);
    // kLimitArmCfg (op 3): Fixed 9 V / 2.5 A, PPS 11 V / 3.0 A, AVS off
    run(f, request(0x4E, 11, {3, 0x03,
                              0x28, 0x23, 0xC4, 0x09,    // Fixed 9000 mV, 2500 mA
                              0xF8, 0x2A, 0xB8, 0x0B,    // PPS 11000 mV, 3000 mA
                              0x00, 0x00, 0x00, 0x00,    // AVS disabled
                              0x00, 0x00, 0x00, 0x00}), r);
    check_header(r, 0x4E, 11, Status::Ok, kLimitRspBytes);
    CHECK_EQ(f.pl_op, 3);
    CHECK_EQ(f.pl_cfg.fixed.enabled, true);
    CHECK_EQ(f.pl_cfg.fixed.max_mv, 9000u);
    CHECK_EQ(f.pl_cfg.fixed.max_ma, 2500u);
    CHECK_EQ(f.pl_cfg.pps.enabled, true);
    CHECK_EQ(f.pl_cfg.pps.max_mv, 11000u);
    CHECK_EQ(f.pl_cfg.avs.enabled, false);
    CHECK_EQ(f.pl_cfg.keep_cut, false);
    run(f, request(0x4E, 14, {3, 0x0B, 0x98, 0x3A, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);   // Fixed 15 V, keep_cut
    check_header(r, 0x4E, 14, Status::Ok, kLimitRspBytes);
    CHECK_EQ(f.pl_cfg.keep_cut, true);
    CHECK_EQ(f.pl_cfg.fixed.max_mv, 15000u);
    f.pl_calls = 0;
    run(f, request(0x4E, 12, {3, 0x07}), r);             // bad len
    check_header(r, 0x4E, 12, Status::BadLength, 0);
    run(f, request(0x4E, 13, {3, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);   // all disabled = BadArg
    check_header(r, 0x4E, 13, Status::BadArg, 0);
    CHECK_EQ(f.pl_calls, 0);
}

#if K2_OPPO_PROBE
// OPPO_PROBE (0x4D), lab-only, chunked like APPLE_READ: [1, flags, steps, 4 x u32] starts -> part 0, [0, part] reads back,
// [2] stops; [3, flags, mv, ma] asks an advertised point -> [err, why, pos, mv, ma] and arms the lease above 5 V.
static void test_oppo_probe_wire() {
    Fake f;
    Frame r;
    f.op_res.out = {k2::pd::oppo::Outcome::Accept, k2::pd::oppo::Outcome::Ack, k2::pd::oppo::Outcome::Reply, k2::pd::oppo::Outcome::Reply,
                    k2::pd::oppo::Outcome::Accept, k2::pd::oppo::Outcome::Reply};
    f.op_res.end = k2::pd::oppo::End::Done;
    f.op_res.steps = 0x0F;
    f.op_res.diff = 0x04;
    f.op_res.swap_waits = 1;
    const uint32_t power[2] = {0x22D90001, 0x0BB8003C};
    f.op_res.vdm[1] = k2::pd::oppo::words_of(power);
    f.op_running = true;
    run(f, request(0x4D, 1, {1, 1, 0x0F, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0x78, 0x56, 0x34, 0x12}), r);
    check_header(r, 0x4D, 1, Status::Ok, 14);
    check_bytes(r, kRspHeader, {0, 1, 1, 0x0F, 0, 0, 1, 0x04, 5, 1, 4, 4, 5, 4});
    CHECK_EQ(f.op_op, 1);
    CHECK(f.op_cfg.skip_swap);
    CHECK_EQ(f.op_cfg.steps, 0x0F);
    CHECK_EQ(f.op_cfg.challenge[0], 1u);
    CHECK_EQ(f.op_cfg.challenge[3], 0x12345678u);
    run(f, request(0x4D, 2, {0, 2}), r);                     // part 2 = the POWER answer
    check_header(r, 0x4D, 2, Status::Ok, 2 + 8);
    check_bytes(r, kRspHeader, {2, 2, 0x01, 0x00, 0xD9, 0x22, 0x3C, 0x00, 0xB8, 0x0B});
    CHECK_EQ(f.op_op, 0);
    run(f, request(0x4D, 3, {0, 5}), r);                     // part 5 = the caps after (none came)
    check_header(r, 0x4D, 3, Status::Ok, 2);
    run(f, request(0x4D, 4, {2}), r);
    check_header(r, 0x4D, 4, Status::Ok, 14);
    CHECK_EQ(f.op_op, 2);
    f.op_status = Status::BadArg; f.op_refusal = 5;          // refused (not at 5 V): the reason is the one-byte payload
    run(f, request(0x4D, 5, {1, 0, 0x0F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);
    check_header(r, 0x4D, 5, Status::BadArg, 1);
    check_bytes(r, kRspHeader, {5});
    f.op_status = Status::Ok; f.op_refusal = 0;
    f.op_calls = 0;
    run(f, request(0x4D, 6, {4}), r);                        // unknown op
    check_header(r, 0x4D, 6, Status::BadArg, 0);
    run(f, request(0x4D, 7, {}), r);
    check_header(r, 0x4D, 7, Status::BadLength, 0);
    run(f, request(0x4D, 8, {0}), r);                        // status needs its part
    check_header(r, 0x4D, 8, Status::BadLength, 0);
    run(f, request(0x4D, 9, {0, 6}), r);                     // six parts
    check_header(r, 0x4D, 9, Status::BadArg, 0);
    run(f, request(0x4D, 10, {1, 0, 0x0F}), r);              // start needs the challenge
    check_header(r, 0x4D, 10, Status::BadLength, 0);
    run(f, request(0x4D, 11, {1, 2, 0x0F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);   // unknown flag
    check_header(r, 0x4D, 11, Status::BadArg, 0);
    run(f, request(0x4D, 12, {1, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);   // unknown step
    check_header(r, 0x4D, 12, Status::BadArg, 0);
    run(f, request(0x4D, 13, {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), r);      // no step at all
    check_header(r, 0x4D, 13, Status::BadArg, 0);
    run(f, request(0x4D, 14, {2, 0}), r);
    check_header(r, 0x4D, 14, Status::BadLength, 0);
    CHECK_EQ(f.op_calls, 0);                                 // the backend is never reached by a bad request

    // oppo-power: 9 V 3 A on PDO 2, confirmed -> the lease arms; 5 V does not; a refusal arms nothing
    const int arms = f.lease_arms;
    f.opw_result = {Status::Ok, 0, 0, 2, 9000, 3000};
    run(f, request(0x4D, 20, {3, 1, 0x28, 0x23, 0xB8, 0x0B}), r);
    check_header(r, 0x4D, 20, Status::Ok, 7);
    check_bytes(r, kRspHeader, {0, 0, 2, 0x28, 0x23, 0xB8, 0x0B});
    CHECK_EQ(f.opw_mv, 9000);
    CHECK_EQ(f.opw_ma, 3000);
    CHECK(f.opw_confirm);
    CHECK_EQ(f.lease_arms, arms + 1);
    f.opw_result = {Status::Ok, 0, 0, 1, 5000, 3000};
    run(f, request(0x4D, 21, {3, 0, 0x88, 0x13, 0, 0}), r);
    CHECK_EQ(f.lease_arms, arms + 1);
    f.opw_result = {Status::BadArg, 0, 7, 0, 0, 0};          // nothing advertised serves the point
    run(f, request(0x4D, 22, {3, 1, 0x10, 0x27, 0, 0}), r);
    check_header(r, 0x4D, 22, Status::BadArg, 7);
    check_bytes(r, kRspHeader, {0, 7, 0});
    CHECK_EQ(f.lease_arms, arms + 1);
    run(f, request(0x4D, 23, {3, 2, 0x88, 0x13, 0, 0}), r);  // unknown flag
    check_header(r, 0x4D, 23, Status::BadArg, 0);
    run(f, request(0x4D, 24, {3, 1, 0x88, 0x13}), r);
    check_header(r, 0x4D, 24, Status::BadLength, 0);
}
#else
// Without K2_OPPO_PROBE the id stays reserved (command-id uniqueness) but every request answers UnknownCmd and never reaches the
// backend, whatever the payload looks like.
static void test_oppo_probe_absent() {
    Fake f;
    Frame r;
    run(f, request(0x4D, 1, {1, 1, 0x0F, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0x78, 0x56, 0x34, 0x12}), r);
    check_header(r, 0x4D, 1, Status::UnknownCmd, 0);
    run(f, request(0x4D, 2, {3, 1, 0x28, 0x23, 0xB8, 0x0B}), r);
    check_header(r, 0x4D, 2, Status::UnknownCmd, 0);
    run(f, request(0x4D, 3, {}), r);
    check_header(r, 0x4D, 3, Status::UnknownCmd, 0);
    CHECK_EQ(f.calls, 0);
}
#endif

static void test_store() {
    Fake f; Frame r;
    // list, save-emarker, save-log: bare op byte
    for (uint8_t op : {0, 1, 3}) {
        f.store_calls = 0;
        CHECK_EQ(run(f, request(0x60, 1, {op}), r), 1);
        check_header(r, 0x60, 1, Status::Ok, 8);
        check_bytes(r, kRspHeader, {0, 3, 5, 2, 0x02, 0x01, 2, 4});
        CHECK_EQ(f.store_calls, 1); CHECK_EQ(f.store_op, op);
    }
    // op 2 (erase of the native pages) is retired: BadArg, the backend is never called
    f.store_calls = 0;
    CHECK_EQ(run(f, request(0x60, 2, {2, 4, 1}), r), 1);
    check_header(r, 0x60, 2, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x60, 3, {2}), r), 1);
    check_header(r, 0x60, 3, Status::BadArg, 0);
    CHECK_EQ(f.store_calls, 0);
    // unknown op, bare list with a stray byte, empty payload
    CHECK_EQ(run(f, request(0x60, 9, {9}), r), 1);
    check_header(r, 0x60, 9, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x60, 10, {0, 0}), r), 1);
    check_header(r, 0x60, 10, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x60, 11, {}), r), 1);
    check_header(r, 0x60, 11, Status::BadLength, 0);
    CHECK_EQ(f.store_calls, 0);
    // op 4 (reclaim of the old grow) is retired: BadArg in every shape, the backend is never called
    CHECK_EQ(run(f, request(0x60, 12, {4}), r), 1);
    check_header(r, 0x60, 12, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x60, 13, {4, 1}), r), 1);
    check_header(r, 0x60, 13, Status::BadArg, 0);
    CHECK_EQ(f.store_calls, 0);
    f.ports_busy_value = true;
    // check: [6] read-only, also while the ports are busy; [ok, floor_ok, used u16, total u16, card x5, emk x5]
    CHECK_EQ(run(f, request(0x60, 17, {6}), r), 1);
    check_header(r, 0x60, 17, Status::Ok, 16);
    check_bytes(r, kRspHeader, {1, 1, 40, 0, 105, 0, 3, 30, 0, 0, 1, 2, 12, 0, 0, 1});   // per store: files, records u16, bad, blocks
    CHECK_EQ(run(f, request(0x60, 18, {6, 0}), r), 1);
    check_header(r, 0x60, 18, Status::BadLength, 0);
    // scrub: [5] writes flash, Busy while the ports are busy; [ok, erased u16, merged, dups, tmps, used u16, total u16]
    CHECK_EQ(f.scrub_calls, 0);
    CHECK_EQ(run(f, request(0x60, 19, {5}), r), 1);
    check_header(r, 0x60, 19, Status::Busy, 0);
    CHECK_EQ(f.scrub_calls, 0);
    f.ports_busy_value = false;
    CHECK_EQ(run(f, request(0x60, 20, {5}), r), 1);
    check_header(r, 0x60, 20, Status::Ok, 10);
    check_bytes(r, kRspHeader, {1, 4, 0, 2, 1, 0, 38, 0, 105, 0});
    CHECK_EQ(f.scrub_calls, 1);
    CHECK_EQ(run(f, request(0x60, 21, {5, 1}), r), 1);
    check_header(r, 0x60, 21, Status::BadLength, 0);
    // the scratch arena leased (a stream between two passes): both answer Busy, the backend is never called
    f.fs_busy_value = true;
    CHECK_EQ(run(f, request(0x60, 22, {6}), r), 1);
    check_header(r, 0x60, 22, Status::Busy, 0);
    CHECK_EQ(run(f, request(0x60, 23, {5}), r), 1);
    check_header(r, 0x60, 23, Status::Busy, 0);
    CHECK_EQ(f.scrub_calls, 1);
    f.fs_busy_value = false;
    // put (op 7): [7, 0] begin, [7, 1, off u32, data] chunk, [7, 2, total u32, path] commit; rsp [fsput::Err]
    CHECK_EQ(run(f, request(0x60, 24, {7, 0}), r), 1);
    check_header(r, 0x60, 24, Status::Ok, 1);
    check_bytes(r, kRspHeader, {0});
    CHECK_EQ(run(f, request(0x60, 25, {7, 2, 3, 0, 0, 0, '/', 'r', 'd', '.', 'r', 'e', 'c'}), r), 1);
    check_header(r, 0x60, 25, Status::Ok, 1);
    CHECK_EQ(f.put_calls, 2);
    CHECK_EQ(f.put_last, 2);
    CHECK_EQ(run(f, request(0x60, 26, {7, 1, 0, 0}), r), 1);   // a chunk without its offset
    check_header(r, 0x60, 26, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x60, 27, {7, 3, 0, 0, 0, 0}), r), 1);
    check_header(r, 0x60, 27, Status::BadArg, 0);
    f.ports_busy_value = true;   // a run owns the link: refused, the volume untouched
    CHECK_EQ(run(f, request(0x60, 28, {7, 0}), r), 1);
    check_header(r, 0x60, 28, Status::Busy, 0);
    f.ports_busy_value = false;
    f.fs_busy_value = true;
    CHECK_EQ(run(f, request(0x60, 29, {7, 1, 0, 0, 0, 0, 9}), r), 1);
    check_header(r, 0x60, 29, Status::Busy, 0);
    f.fs_busy_value = false;
    CHECK_EQ(f.put_calls, 2);
}

static void test_charger_test_wire() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    std::array<ct::Step, 3> steps{};
    steps[0] = {.group = ct::Group::Qc3, .algorithm = ct::Algorithm::Qc3, .mv = 20000, .measured_mv = 19800,
                .verdict = ct::Verdict::Pass, .continuous = true};
    steps[1] = {.algorithm = ct::Algorithm::Pps, .pos = 6, .mv = 9000, .ma = 1000, .verdict = ct::Verdict::Running,
                .continuous = true, .pdo = 0xC0DC3240};
    steps[2] = {.group = ct::Group::Afc, .algorithm = ct::Algorithm::Afc, .mv = 12000, .verdict = ct::Verdict::Fail,
                .reason = ct::Reason::Request, .detail = 7};
    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    CHECK_EQ(run(f, request(0x0B, 9, {}), r), 1);
    check_header(r, 0x0B, 9, Status::Ok, 15);
    check_bytes(r, 6, {1, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0});
    CHECK_EQ(run(f, request(0x0B, 9, {0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 9, Status::Ok, 47);
    check_bytes(r, 6, {1, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 2,
                      2, 0, 1, 0x20, 0x4E, 0, 0, 0x58, 0x4D, 2, 0, 0, 0, 0, 0, 0,
                      0, 6, 1, 0x28, 0x23, 0xE8, 3, 0, 0, 1, 0, 0, 0x40, 0x32, 0xDC, 0xC0});
    CHECK_EQ(run(f, request(0x0B, 10, {2, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 10, Status::Ok, 31);
    check_bytes(r, 19, {2, 1, 4, 0, 0, 0xE0, 0x2E, 0, 0, 0, 0, 3, 11, 7, 0, 0, 0, 0});
    CHECK_EQ(run(f, request(0x0B, 11, {3, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 11, Status::Ok, 15);
    CHECK_EQ(r[19], 3); CHECK_EQ(r[20], 0);
    CHECK_EQ(run(f, request(0x0B, 12, {4, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 12, Status::BadArg, 0);
    for (auto payload : {std::initializer_list<uint8_t>{}, {0, 0, 0, 0, 0, 8, 7, 6, 5},
                         {0, 4, 3, 2, 1, 9, 7, 6, 5}}) {
        if (payload.size() == 0) continue;
        CHECK_EQ(run(f, request(0x0B, 13, payload), r), 1);
        check_header(r, 0x0B, 13, Status::Busy, 0);
    }
    const int calls = f.calls;
    for (unsigned n = 1; n <= kMaxReqPayload; ++n) {
        if (n == 1 || n == 9 || n == 10) continue;
        auto req = request(0x0B, 14, {}); req[4] = n;
        CHECK_EQ(run(f, req, r), 1);
        check_header(r, 0x0B, 14, Status::BadLength, 0);
    }
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(f.fc_calls + f.releases + f.resets + f.store_calls + f.reboots + f.shots, 0);
    f.test_results = {};
    CHECK_EQ(run(f, request(0x0B, 15, {}), r), 1);
    check_header(r, 0x0B, 15, Status::Ok, 15);
    check_bytes(r, 6, {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    std::array<uint8_t, 30> small{};
    f.test_results.steps = steps;
    CHECK_EQ(encode_charger_test(small, f.test_results, 0, true), 15);
    CHECK_EQ(small[14], 0); // never emit a partial row

    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    f.test_results.evidence = {.selected = ct::kAllAlgorithms, .session = 0x11223344,
        .monitor_mv = 36000, .cable_mv = 50000, .cable_ma = 5000, .raw_header = 0x7181,
        .wire_rev = 2, .flags = 255, .num_pdos = 7, .timing = 5, .ps_rdy_max = 35,
        .reported = {.valid = true, .rev_major = 3, .rev_minor = 2, .ver_major = 1, .ver_minor = 7}};
    f.test_results.configured = ct::bit(ct::Algorithm::Pps) | ct::bit(ct::Algorithm::Pd32Revision);
    f.test_results.stage = 4;
    f.test_results.cursor = 9;     // high nibble of the PDO-count byte
    CHECK_EQ(run(f, request(0x0B, 16, {2}), r), 1);
    check_header(r, 0x0B, 16, Status::Ok, 42);
    check_bytes(r, 6, {2, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0,
                      0xFF, 0xFF, 63, 0, 0x10, 0, 4, 0, 0x12, 0x32, 0xFF,
                      0xA0, 0x8C, 0x50, 0xC3, 0x88, 0x13, 0x17, 0x44, 0x33, 0x22, 0x11, 0x81, 0x71, 0x97,
                      5, 35});   // item G: ps_rdy_timing, ps_rdy_max
    for (unsigned i = 0; i < steps.size(); ++i) {
        CHECK_EQ(run(f, request(0x0B, 17, {2, uint8_t(i), 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
        check_header(r, 0x0B, 17, Status::Ok, 58);
        CHECK_EQ(r[19], i); CHECK_EQ(r[20], 1);
        CHECK_EQ(r[48], static_cast<uint8_t>(steps[i].algorithm));
    }
    // (one-byte 4 and 5 are START / CANCEL now: test_charger_test_start_cancel_wire)
    for (auto p : {std::initializer_list<uint8_t>{0}, {1}, {6}, {3, 0, 4, 3, 2, 1, 8, 7, 6, 5},
                   {2, 4, 4, 3, 2, 1, 8, 7, 6, 5}}) {
        CHECK_EQ(run(f, request(0x0B, 18, p), r), 1);
        check_header(r, 0x0B, 18, Status::BadArg, 0);
    }
    CHECK_EQ(run(f, request(0x0B, 19, {2, 0, 5, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 19, Status::Busy, 0);
    std::array<uint8_t, 57> short2{};
    CHECK_EQ(encode_charger_test(short2, f.test_results, 0, true, 2), 42);
    CHECK_EQ(short2[14], 0); CHECK_EQ(encode_charger_test(short2, f.test_results, 0, true, 3), 0);
    // timing byte bits 3..7: the run's port-cut retries (the header is full at 42 bytes, so they ride in unused bits)
    std::array<uint8_t, 58> cutbuf{};
    f.test_results.evidence.cut_retries = 3;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(cutbuf[40], 5 | (3 << 3)); CHECK_EQ(cutbuf[41], 35);
    f.test_results.evidence.cut_retries = 200;   // saturates at 31, never spills into the timing flags
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(cutbuf[40], 5 | (31 << 3));
    // the D+/D- check rides bits 30..31 of the run-selected word (older firmware sends 0 there), beside the level; the retries stay whole
    const auto run_word = [&] { return uint32_t(cutbuf[15]) | uint32_t(cutbuf[16]) << 8 | uint32_t(cutbuf[17]) << 16 | uint32_t(cutbuf[18]) << 24; };
    f.test_results.evidence.selected = 0x7; f.test_results.level = ct::Level::Deep;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(run_word() >> 30, 0u);
    f.test_results.evidence.dpdm = ct::Lines::Open;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(run_word() >> 30, 1u); CHECK_EQ(run_word() >> 28 & 3, unsigned(ct::Level::Deep)); CHECK_EQ(run_word() & 0x0FFFFFFFu, 0x7u);
    CHECK_EQ(cutbuf[40], 5 | (31 << 3));
    f.test_results.evidence.dpdm = ct::Lines::Short;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(run_word() >> 30, 2u);
    // bit 27 of the same word: the run's charger went dark (handover outcome Dark); the selection stays whole
    f.test_results.dark = true;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(run_word() >> 27 & 1, 1u); CHECK_EQ(run_word() & 0x07FFFFFFu, 0x7u);
    f.test_results.dark = false;
    CHECK_EQ(encode_charger_test(cutbuf, f.test_results, 0, false, 2), 42);
    CHECK_EQ(run_word() >> 27 & 1, 0u);
    f.test_results.evidence.dpdm = ct::Lines::Unknown; f.test_results.evidence.selected = 0; f.test_results.level = ct::Level::Medium;
    f.test_results.evidence.cut_retries = 0;

    const ct::Step revision{.algorithm = ct::Algorithm::Pd30Revision,
        .verdict = ct::Verdict::Skip, .reason = ct::Reason::RevisionUntestable};
    const ct::Step ufcs{.group = ct::Group::Ufcs, .algorithm = ct::Algorithm::Ufcs,
        .verdict = ct::Verdict::Skip, .reason = ct::Reason::NotImplemented};
    const ct::Step cable{.group = ct::Group::Scp, .algorithm = ct::Algorithm::Scp, .mv = 5000, .ma = 3500,
        .verdict = ct::Verdict::Skip, .reason = ct::Reason::CableLimit};
    const std::array projection{steps[0], revision, steps[1], ufcs, cable};
    f.test_results.steps = projection; f.test_results.current = 2; f.test_results.evidence.cable_ma = 3000;
    CHECK_EQ(charger_test_count(f.test_results, 1), 3); CHECK_EQ(charger_test_count(f.test_results, 2), 5);
    CHECK_EQ(run(f, request(0x0B, 20, {}), r), 1);
    CHECK_EQ(r[17], 3); CHECK_EQ(r[18], 1);
    CHECK_EQ(run(f, request(0x0B, 21, {1, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 21, Status::Ok, 47);
    CHECK_EQ(r[21], 0); CHECK_EQ(r[37], 6); CHECK_EQ(r[47], static_cast<uint8_t>(ct::Reason::NoOffer));
    CHECK_EQ(run(f, request(0x0B, 22, {2, 1, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    CHECK_EQ(r[17], 5); CHECK_EQ(r[18], 2); CHECK_EQ(r[48], static_cast<uint8_t>(ct::Algorithm::Pd30Revision));
    CHECK_EQ(r[57], static_cast<uint8_t>(ct::Verdict::Skip));
    CHECK_EQ(r[58], static_cast<uint8_t>(ct::Reason::RevisionUntestable));
    CHECK_EQ(f.fc_calls + f.releases + f.resets + f.store_calls + f.reboots + f.shots, 0);
}

// Shell parity batch 1 (red): the charger-test view, `0x0B req [3]`, one read-only reply of the wizard / run chrome the
// screens show. The schema-2 reply is full (42 + 16 = 58), so this is a request form of its own; an old firmware answers
// BadArg to it and the host tool reads that as "no view here".
// 0x0B req [10]: the name the Running screen shows inside an interlude, which index() (the next unit's row) does not give.
static void test_charger_test_now_wire() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x0B, 40, {10}), r), 1);   // a row is running: the interlude and the point are empty, no name
    check_header(r, 0x0B, 40, Status::Ok, 5);
    check_bytes(r, 6, {0, 0, 0, 0, 0});

    using IL = k2::charger_test::Interlude;
    f.test_results.interlude = uint8_t(IL::Ceiling);
    CHECK_EQ(run(f, request(0x0B, 43, {10}), r), 1);
    check_header(r, 0x0B, 43, Status::Ok, 5 + 9);
    check_bytes(r, 6, {uint8_t(IL::Ceiling), 0, 0, 0, 0});   // interlude, then the retired what / pos / mv (the wire keeps their bytes: zero)
    const std::string_view cap = "OPPO test";
    for (size_t i = 0; i < cap.size(); ++i) CHECK_EQ(r[11 + i], uint8_t(cap[i]));

    f.test_results.interlude = uint8_t(IL::Probe);
    CHECK_EQ(run(f, request(0x0B, 44, {10}), r), 1);
    check_header(r, 0x0B, 44, Status::Ok, 5 + 10);   // "Charger ID"

    // A sweep row in flight: pos = the K2's "Sweep n%" (sweep_pct), mv = the setpoint whose Request is out; what stays 0 so an old
    // decoder still reads the record. Only for a row (no interlude), and only once a setpoint is out.
    f.test_results.sweep_live = {.active = true, .lo_mv = 3300, .hi_mv = 11000, .set_mv = 7400};
    CHECK_EQ(run(f, request(0x0B, 46, {10}), r), 1);
    check_header(r, 0x0B, 46, Status::Ok, 5 + 10);   // still the probe: the interlude wins, no point
    check_bytes(r, 6, {uint8_t(IL::Probe), 0, 0, 0, 0});
    f.test_results.interlude = 0;
    CHECK_EQ(run(f, request(0x0B, 47, {10}), r), 1);
    check_header(r, 0x0B, 47, Status::Ok, 5);
    check_bytes(r, 6, {0, 0, 53, 0xE8, 0x1C});   // 53 %, 7400 mV
    f.test_results.sweep_live.set_mv = 3300;
    CHECK_EQ(run(f, request(0x0B, 48, {10}), r), 1);
    check_bytes(r, 6, {0, 0, 0, 0xE4, 0x0C});    // 0 % at the low end: mv > 0 tells it from "no sweep"
    f.test_results.sweep_live.set_mv = 0;
    CHECK_EQ(run(f, request(0x0B, 49, {10}), r), 1);
    check_bytes(r, 6, {0, 0, 0, 0, 0});          // no Request out yet: the K2 shows "Sweep" alone
    f.test_results.sweep_live = {};
    f.test_results.interlude = uint8_t(IL::Probe);

    std::array<uint8_t, 8> small{};
    CHECK_EQ(encode_charger_test_now(small, f.test_results), 0);   // nothing half-written when the name does not fit

    // Only the one-byte form: the other forms of 0x0B keep their answers.
    CHECK_EQ(run(f, request(0x0B, 45, {10, 0}), r), 1);
    check_header(r, 0x0B, 45, Status::BadLength, 0);
}

static void test_charger_test_view_wire() {
    Fake f; Frame r;
    f.view.stage = 4; f.view.cursor = 2; f.view.rows = 1;
    f.view.flags = kCtViewOnScreen | kCtViewConfirming | kCtViewWaitRetry | kCtViewArmedIsPick | kCtViewRmdoValid | kCtViewLegacyShown;
    f.view.confirm_left_ms = 0x0FA0; f.view.wait_elapsed_ms = 0x1234; f.view.wait_total_ms = 10000; f.view.run_elapsed_s = 0x0102;
    f.view.card_no = 0x0304; f.view.delta_n = 5; f.view.delta_runs = 0x0607;
    f.view.runnable = 9; f.view.skipped = 3; f.view.refusal = 7; f.view.refusal_mv = 0x2710;
    f.view.pps_points = 0x0102; f.view.avs_points = 0x0304; f.view.topology = 2; f.view.run_guard = 1; f.view.rmdo = 0x32;
    const std::string_view text = "Press again to start";
    std::copy(text.begin(), text.end(), f.view.message.begin()); f.view.message_len = uint8_t(text.size());

    CHECK_EQ(run(f, request(0x0B, 31, {3}), r), 1);
    check_header(r, 0x0B, 31, Status::Ok, uint8_t(30 + text.size()));
    check_bytes(r, 6, {4, 2, 1,                     // stage cursor rows
                       0x03, 0xB8,                  // flags: on_screen confirming wait_retry armed_is_pick rmdo_valid legacy_shown
                       0xA0, 0x0F, 0x34, 0x12, 0x10, 0x27, 0x02, 0x01,   // confirm_left wait_elapsed wait_total run_elapsed
                       0x04, 0x03, 5, 0x07, 0x06,   // card_no delta_n delta_runs
                       9, 3, 7, 0x10, 0x27,         // runnable skipped refusal refusal_mv
                       0x02, 0x01, 0x04, 0x03,      // pps_points avs_points
                       2, 1, 0x32});                // topology run_guard rmdo
    for (size_t i = 0; i < text.size(); ++i) CHECK_EQ(r[36 + i], uint8_t(text[i]));   // the footer words, no padding byte

    // A full 27-cell footer fills the frame to 57 of 58 payload bytes; an empty message is the 30-byte block.
    f.view.message.fill('x'); f.view.message_len = 27;
    CHECK_EQ(run(f, request(0x0B, 32, {3}), r), 1);
    check_header(r, 0x0B, 32, Status::Ok, 57);
    f.view.message_len = 0;
    CHECK_EQ(run(f, request(0x0B, 33, {3}), r), 1);
    check_header(r, 0x0B, 33, Status::Ok, 30);
    std::array<uint8_t, 20> small{};
    CHECK_EQ(encode_charger_test_view(small, f.view), 0);   // never more than the buffer holds: nothing is half-written

    // The other request forms of 0x0B keep their answers: the view form is a one-byte payload 3 and nothing else.
    CHECK_EQ(run(f, request(0x0B, 34, {3, 0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 34, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x0B, 35, {3, 0}), r), 1);
    check_header(r, 0x0B, 35, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0B, 36, {}), r), 1);
    check_header(r, 0x0B, 36, Status::Ok, 15);
}

// The PD spec section left the charger test (Tools > PD Spec, Cmd 0x5A): `0x0B req [6|7|11, off]` keeps its layout and answers
// run_id(4) total(1) off(1) n(1) with total 0 (no section) for every run; the ranges form [9, off_lo, off_hi] and, on a K2_SPECROWS build,
// the rows form [8, ...] answer total 0 the same way. An offset past 0 is BadArg, a wrong length BadLength; the view form is untouched.
static void test_charger_test_spec_forms_retired() {
    Fake f; Frame r;
    f.test_results.run_id = 0x01020304;
    for (const uint8_t form : {uint8_t(6), uint8_t(7), uint8_t(11)}) {
        CHECK_EQ(run(f, request(0x0B, 40, {form, 0}), r), 1);
        check_header(r, 0x0B, 40, Status::Ok, 7);
        check_bytes(r, 6, {4, 3, 2, 1, 0, 0, 0});   // run_id, total 0, off 0, n 0
        CHECK_EQ(run(f, request(0x0B, 41, {form, 1}), r), 1);
        check_header(r, 0x0B, 41, Status::BadArg, 0);
    }
    CHECK_EQ(run(f, request(0x0B, 44, {6}), r), 1);
    check_header(r, 0x0B, 44, Status::BadArg, 0);   // one byte: an unknown form, as any other
    CHECK_EQ(run(f, request(0x0B, 45, {3}), r), 1);   // the view form is untouched
    check_header(r, 0x0B, 45, Status::Ok, 30);
    CHECK_EQ(run(f, request(0x0B, 60, {9, 0, 0}), r), 1);
    check_header(r, 0x0B, 60, Status::Ok, 9);
    check_bytes(r, 6, {4, 3, 2, 1, 0, 0, 0, 0, 0});
    CHECK_EQ(run(f, request(0x0B, 61, {9, 1, 0}), r), 1);
    check_header(r, 0x0B, 61, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x0B, 63, {9, 0}), r), 1);      // two bytes: not this request
    check_header(r, 0x0B, 63, Status::BadLength, 0);
#if K2_SPECROWS
    CHECK_EQ(run(f, request(0x0B, 50, {8, 0, 0}), r), 1);
    check_header(r, 0x0B, 50, Status::Ok, 9);
    check_bytes(r, 6, {4, 3, 2, 1, 0, 0, 0, 0, 0});
#else
    CHECK_EQ(run(f, request(0x0B, 50, {8, 0, 0}), r), 1);   // a build without K2_SPECROWS has no rows form: the older answer
    check_header(r, 0x0B, 50, Status::BadLength, 0);
#endif
}

// QA 2026-11-10 row B item 2 (red): a deep-sweep row goes over the wire with the sweep flag set (row flags bit 5)
// and its detail byte carrying the recorded point count - the in-RAM marker kDetailSweep (161) stays on the step,
// but the host must read the 61 points the sweep logged, not the marker 161.
static void test_sweep_row_wire_carries_points() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    std::array<ct::Step, 1> steps{};
    steps[0] = {.group = ct::Group::Pd, .algorithm = ct::Algorithm::Pps, .pos = 6, .mv = 5000, .ma = 1000,
                .verdict = ct::Verdict::Pass, .detail = ct::kDetailSweep, .pdo = 0xC0DC3240};
    std::array<k2::ctsweep::RowView, 1> rows{};
    rows[0] = {.pos = 6, .alg = uint8_t(ct::Algorithm::Pps), .lo_mv = 5000, .hi_mv = 11000, .first = 0, .n = 61};
    rows[0].sum.points = 61; rows[0].sum.peak_mv = 10850; rows[0].sum.peak_at_mv = 11000;
    const k2::ctsweep::View view{rows, {}};
    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    f.test_results.sweep = view;
    CHECK_EQ(run(f, request(0x0B, 30, {}), r), 1);
    check_header(r, 0x0B, 30, Status::Ok, 15);
    CHECK_EQ(run(f, request(0x0B, 31, {0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 31, Status::Ok, 31);          // header 15 + one 16-byte row
    CHECK_EQ(r[21], uint8_t(ct::Group::Pd));             // row byte 0: group (schema 1)
    CHECK_EQ(r[22], 6);                                  // byte 1: PDO slot
    CHECK_EQ(r[23], 0x20);                               // byte 2: flags bit 5 = a deep-sweep row
    CHECK_EQ(r[32], 61);                                 // detail byte: the 61 recorded points, not 161
}

// A fold is a pass with the reason "output folds back" (the caution of the Results grid): schema 2 carries the reason, schema 1 has no
// such word and reads the row as the plain pass it is.
// A dip ("output dips", the sweep's one-point caution) maps the same way.
static void test_folded_pass_reason_over_both_schemas() {
    namespace ct = k2::charger_test;
    for (const ct::Reason why : {ct::Reason::Folded, ct::Reason::Dips}) {
    Fake f; Frame r;
    std::array<ct::Step, 1> steps{};
    steps[0] = {.group = ct::Group::Pd, .algorithm = ct::Algorithm::Pps, .pos = 6, .mv = 20000,
                .verdict = ct::Verdict::Pass, .reason = why, .detail = 0, .pdo = 0xC0DC3240};
    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    CHECK_EQ(run(f, request(0x0B, 40, {0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 40, Status::Ok, 31);
    CHECK_EQ(r[30], uint8_t(ct::Verdict::Pass));
    CHECK_EQ(r[31], uint8_t(ct::Reason::None));          // schema 1: no word for it, the row is a pass
    CHECK_EQ(run(f, request(0x0B, 41, {2, 0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 41, Status::Ok, 58);           // the schema-2 header 42 + one 16-byte row
    CHECK_EQ(r[57], uint8_t(ct::Verdict::Pass));
    CHECK_EQ(r[58], uint8_t(why));                       // schema 2: the reason itself
    }
}

// Schema 1 knows none of the later reasons: each reads as the older word nearest to it, and schema 2 carries it as it is.
static void test_later_reasons_read_as_older_words_in_schema_1() {
    namespace ct = k2::charger_test;
    using R = ct::Reason;
    const struct { R now, old; } map[] = {
        {R::RevisionUntestable, R::NotImplemented}, {R::UnsupportedOffer, R::NotImplemented}, {R::EmptySelection, R::NoOffer},
        {R::NoQc3Plus, R::NoOffer}, {R::ClassAOnly, R::NoOffer}, {R::PdGaveUp, R::NoOffer}, {R::NotUnlocked, R::NoOffer},
        {R::MiChain, R::NoOffer}, {R::NotBbk, R::NoOffer}, {R::NoQc2Level, R::NoOffer}, {R::NeedsExternalPower, R::Disabled},
        {R::Qc3Only20V, R::Voltage}, {R::PdOnly, R::PdActive}, {R::StayedPd, R::PdActive}, {R::BlockedByPd, R::PdActive},
        {R::Capped, R::Timeout}, {R::ProgCheck, R::None}, {R::QcFloor, R::None}, {R::ScpFloor, R::None}, {R::MaxRefused, R::None},
        {R::NoVbusOppo, R::NoSource}, {R::NoContract, R::NoSource}, {R::LinesOpen, R::Request}, {R::EprRefused, R::Request},
        {R::RebootRequest, R::Lost}, {R::RebootHandover, R::Lost}, {R::RebootLimit, R::Lost}, {R::ShutOff, R::Lost},
        {R::NoReattach, R::Lost}, {R::CutRecovered, R::Lost}, {R::NeedsLoad, R::Lost}, {R::Voltage, R::Voltage}};
    std::array<ct::Step, 1> steps{};
    steps[0] = {.group = ct::Group::Pd, .algorithm = ct::Algorithm::Pd2Fixed, .pos = 2, .mv = 9000, .verdict = ct::Verdict::Skip};
    k2::remote::ChargerTestSnapshot s{0x01020304, 0x05060708, 3, 0, 1, steps};
    std::array<std::uint8_t, 64> one{}, two{};
    for (const auto& m : map) {
        steps[0].reason = m.now;
        const std::size_t n1 = encode_charger_test(one, s, 0, true, 1), n2 = encode_charger_test(two, s, 0, true, 2);
        CHECK_COND(n1 > 6 && n2 > 6);
        CHECK_EQ(one[n1 - 6], std::uint8_t(m.old));          // a row ends with the reason, the detail byte and the PDO word
        CHECK_EQ(two[n2 - 6], std::uint8_t(m.now));
    }
}

// A cut row whose retry got no reply ("VBUS lost, no handshake"): schema 1 reads the "no reply" skip it replaces, the engine word kept.
static void test_cut_no_reply_over_both_schemas() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    std::array<ct::Step, 1> steps{};
    steps[0] = {.group = ct::Group::Qc2, .algorithm = ct::Algorithm::Qc2, .pos = 0, .mv = 5000,
                .verdict = ct::Verdict::Skip, .reason = ct::Reason::CutNoReply, .detail = uint8_t(k2::fc::Fail::NoHandshake)};
    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    CHECK_EQ(run(f, request(0x0B, 42, {0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 42, Status::Ok, 31);
    CHECK_EQ(r[30], uint8_t(ct::Verdict::Skip));
    CHECK_EQ(r[31], uint8_t(ct::Reason::Request));       // schema 1: the no-reply skip
    CHECK_EQ(r[32], uint8_t(k2::fc::Fail::NoHandshake));
    CHECK_EQ(run(f, request(0x0B, 43, {2, 0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 43, Status::Ok, 58);
    CHECK_EQ(r[58], uint8_t(ct::Reason::CutNoReply));    // schema 2: the reason itself
}

// Review finding (red): a sweep row that never ran (skipped/withdrawn, no RowView) must not ship the in-RAM marker
// 161 in its detail byte - the wire would read "161 points" for a zero-point sweep. Detail must be 0.
static void test_sweep_row_that_never_ran_carries_zero_points() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    std::array<ct::Step, 1> steps{};
    steps[0] = {.group = ct::Group::Pd, .algorithm = ct::Algorithm::Pps, .pos = 6, .mv = 5000,
                .verdict = ct::Verdict::Skip, .reason = ct::Reason::NoOffer, .detail = ct::kDetailSweep, .pdo = 0xC0DC3240};
    f.test_results = {0x01020304, 0x05060708, 3, 0, 1, steps};
    // no sweep view set: the row never ran, nothing was recorded
    CHECK_EQ(run(f, request(0x0B, 30, {}), r), 1);
    check_header(r, 0x0B, 30, Status::Ok, 15);
    CHECK_EQ(run(f, request(0x0B, 31, {0, 4, 3, 2, 1, 8, 7, 6, 5}), r), 1);
    check_header(r, 0x0B, 31, Status::Ok, 31);          // header 15 + one 16-byte row
    CHECK_EQ(r[23], 0x20);                               // still marked a sweep row
    CHECK_EQ(r[32], 0);                                  // red today: 161 leaks; must be 0 recorded points
}

// Cmd::ChargerTest START [4, flags] and CANCEL [5] (k2_remote charger-test start / cancel, the web Charger test page): START is
// the device's own START after its confirmation, so it needs the confirm bit like every command that raises the output; the
// reply says whether the START was accepted (the guard, the identity, the Rd and the wait follow on the device) or refused at
// once, with the preflight's reason and the VBUS it read. CANCEL is the device's own stop and says what it stopped.
static void test_charger_test_start_cancel_wire() {
    Fake f; Frame r;
    const int calls = f.calls;
    // no flags byte, or a flags byte without the confirm bit: NeedConfirm; an unknown flag bit is BadArg; nothing reaches the backend
    CHECK_EQ(run(f, request(0x0B, 1, {4}), r), 1); check_header(r, 0x0B, 1, Status::NeedConfirm, 0);
    CHECK_EQ(run(f, request(0x0B, 2, {4, 0}), r), 1); check_header(r, 0x0B, 2, Status::NeedConfirm, 0);
    CHECK_EQ(run(f, request(0x0B, 3, {4, 2}), r), 1); check_header(r, 0x0B, 3, Status::NeedConfirm, 0);
    CHECK_EQ(run(f, request(0x0B, 4, {4, 9}), r), 1); check_header(r, 0x0B, 4, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x0B, 5, {4, 1, 0}), r), 1); check_header(r, 0x0B, 5, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls); CHECK_EQ(f.ct_starts, 0);
    // accepted: [result 0, reason 0, refusal_mv 0]; the flags reach the backend as sent (bit 1 = the "All tests" preset)
    CHECK_EQ(run(f, request(0x0B, 6, {4, kCtStartConfirm}), r), 1);
    check_header(r, 0x0B, 6, Status::Ok, 4); check_bytes(r, kRspHeader, {0, 0, 0, 0});
    CHECK_EQ(f.ct_starts, 1); CHECK_EQ(f.ct_start_flags, kCtStartConfirm);
    CHECK_EQ(run(f, request(0x0B, 7, {4, kCtStartConfirm | kCtStartAllTests}), r), 1);
    CHECK_EQ(f.ct_start_flags, 3);
    const int starts = f.ct_starts;
    CHECK_EQ(run(f, request(0x0B, 9, {4, kCtStartConfirm | 4}), r), 1);   // bit 2 is retired (was any-list): BadArg, never reaches the backend
    check_header(r, 0x0B, 9, Status::BadArg, 0); CHECK_EQ(f.ct_starts, starts);
    // refused at once (the preflight): result 1, the charger_test::Reason and the VBUS behind it
    f.ct_start_reply = {Status::Ok, kCtStartRefused, 5, 0x1234};
    CHECK_EQ(run(f, request(0x0B, 8, {4, 1}), r), 1);
    check_header(r, 0x0B, 8, Status::Ok, 4); check_bytes(r, kRspHeader, {1, 5, 0x34, 0x12});
    // a run, a wait or a resume holds the session: Busy, no payload
    f.ct_start_reply = {Status::Busy, 0, 0, 0};
    CHECK_EQ(run(f, request(0x0B, 9, {4, 1}), r), 1); check_header(r, 0x0B, 9, Status::Busy, 0);
    // CANCEL: [what it stopped]; with an argument it is malformed
    f.ct_cancel_what = 2;
    CHECK_EQ(run(f, request(0x0B, 10, {5}), r), 1);
    check_header(r, 0x0B, 10, Status::Ok, 1); check_bytes(r, kRspHeader, {2});
    CHECK_EQ(f.ct_cancels, 1);
    CHECK_EQ(run(f, request(0x0B, 11, {5, 0}), r), 1); check_header(r, 0x0B, 11, Status::BadLength, 0);
    CHECK_EQ(f.ct_cancels, 1);
    // the read forms keep their answers
    CHECK_EQ(run(f, request(0x0B, 12, {6}), r), 1); check_header(r, 0x0B, 12, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x0B, 13, {}), r), 1); check_header(r, 0x0B, 13, Status::Ok, 15);
    // START never arms the dead-man lease: the run is the device's own, bounded, and goes on without a host
    CHECK_EQ(f.lease_arms, 0);
}

static void test_charger_units() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    // [n, unit...]: the order is passed through, the answer is [n]
    CHECK_EQ(run(f, request(0x0C, 1, {2, 1, 2}), r), 1);
    check_header(r, 0x0C, 1, Status::Ok, 1); check_bytes(r, kRspHeader, {2});
    CHECK_EQ(f.units_set.size(), 2u); CHECK_EQ(f.units_set[0], 1); CHECK_EQ(f.units_set[1], 2);
    // n = 0 clears the list (the default order)
    CHECK_EQ(run(f, request(0x0C, 2, {0}), r), 1);
    check_header(r, 0x0C, 2, Status::Ok, 1); CHECK_EQ(f.units_set.size(), 0u);
    // the full list is accepted
    CHECK_EQ(unsigned(ct::Unit::Count), 13u);
    CHECK_EQ(run(f, request(0x0C, 3, {13, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0}), r), 1);
    check_header(r, 0x0C, 3, Status::Ok, 1); CHECK_EQ(f.units_set.size(), 13u);
    const int calls = f.calls;
    // length must match the count; an unknown or repeated unit is a bad argument; nothing reaches the backend
    CHECK_EQ(run(f, request(0x0C, 4, {}), r), 1); check_header(r, 0x0C, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0C, 5, {2, 1}), r), 1); check_header(r, 0x0C, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0C, 6, {1, 13}), r), 1); check_header(r, 0x0C, 6, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x0C, 7, {2, 1, 1}), r), 1); check_header(r, 0x0C, 7, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
    // a run is active: the backend answers Busy and the reply carries it
    f.units_status = Status::Busy;
    CHECK_EQ(run(f, request(0x0C, 8, {1, 1}), r), 1); check_header(r, 0x0C, 8, Status::Busy, 0);
}

// Cmd::ChargerAvsSweep (0x54): [on(1)] toggles the AVS deep sweep of the next run, rsp [on(1)]; Busy while a run is active.
static void test_charger_avs_sweep() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x54, 1, {1}), r), 1);
    check_header(r, 0x54, 1, Status::Ok, 1); check_bytes(r, kRspHeader, {1});
    CHECK_EQ(f.avs_sweep_set, true); CHECK_EQ(f.avs_sweep_sets, 1);
    CHECK_EQ(run(f, request(0x54, 2, {0}), r), 1);
    check_header(r, 0x54, 2, Status::Ok, 1); check_bytes(r, kRspHeader, {0});
    CHECK_EQ(f.avs_sweep_set, false); CHECK_EQ(f.avs_sweep_sets, 2);
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x54, 3, {}), r), 1); check_header(r, 0x54, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x54, 4, {2}), r), 1); check_header(r, 0x54, 4, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
    f.avs_sweep_status = Status::Busy;
    CHECK_EQ(run(f, request(0x54, 5, {1}), r), 1); check_header(r, 0x54, 5, Status::Busy, 0);
}

// Cmd::ChargerScpSweep (0x5E): [on(1)] toggles the SCP deep sweep of the next run, rsp [on(1)]; Busy while a run is active.
static void test_charger_scp_sweep() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x5E, 1, {1}), r), 1);
    check_header(r, 0x5E, 1, Status::Ok, 1); check_bytes(r, kRspHeader, {1});
    CHECK_EQ(f.scp_sweep_set, true); CHECK_EQ(f.scp_sweep_sets, 1);
    CHECK_EQ(run(f, request(0x5E, 2, {0}), r), 1);
    check_header(r, 0x5E, 2, Status::Ok, 1); check_bytes(r, kRspHeader, {0});
    CHECK_EQ(f.scp_sweep_set, false);
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x5E, 3, {}), r), 1); check_header(r, 0x5E, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5E, 4, {2}), r), 1); check_header(r, 0x5E, 4, Status::BadLength, 0);
    CHECK_EQ(f.calls, calls);
    f.scp_sweep_status = Status::Busy;
    CHECK_EQ(run(f, request(0x5E, 5, {1}), r), 1); check_header(r, 0x5E, 5, Status::Busy, 0);
}

// Cmd::ChargerLevel (0x5B): [level(1)] the level of the next run (0 Medium, 1 Light, 2 Deep), rsp [level(1)]; BadArg past Deep;
// Busy while a run is active.
static void test_charger_level() {
    Fake f; Frame r;
    for (uint8_t l = 0; l < 3; ++l) {
        CHECK_EQ(run(f, request(0x5B, uint8_t(1 + l), {l}), r), 1);
        check_header(r, 0x5B, uint8_t(1 + l), Status::Ok, 1); check_bytes(r, kRspHeader, {l});
        CHECK_EQ(f.level_set, int(l));
    }
    CHECK_EQ(f.level_sets, 3);
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x5B, 4, {}), r), 1); check_header(r, 0x5B, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5B, 5, {1, 1}), r), 1); check_header(r, 0x5B, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5B, 6, {3}), r), 1); check_header(r, 0x5B, 6, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
    f.level_status = Status::Busy;
    CHECK_EQ(run(f, request(0x5B, 7, {1}), r), 1); check_header(r, 0x5B, 7, Status::Busy, 0);
}

// Cmd::ChargerSweepDepth (0x5D): [] reads, [depth(1)] sets the sweep step of the next run (0 100 mV, 1 200 mV, 3 20 mV),
// rsp [depth]; BadArg for 2 (Phone, retired 2026-12-19) and from 4 up, BadLength past one byte; Busy while a run is active.
static void test_charger_sweep_depth() {
    Fake f; Frame r;
    CHECK_EQ(run(f, request(0x5D, 1, {}), r), 1); check_header(r, 0x5D, 1, Status::Ok, 1); check_bytes(r, kRspHeader, {1});
    CHECK_EQ(f.depth_sets, 0);
    for (uint8_t d = 0; d < 4; ++d) {
        if (d == 2) continue;
        CHECK_EQ(run(f, request(0x5D, uint8_t(2 + d), {d}), r), 1);
        check_header(r, 0x5D, uint8_t(2 + d), Status::Ok, 1); check_bytes(r, kRspHeader, {d});
        CHECK_EQ(f.depth_set, d);
    }
    CHECK_EQ(f.depth_sets, 3);
    CHECK_EQ(run(f, request(0x5D, 4, {2}), r), 1); check_header(r, 0x5D, 4, Status::BadArg, 0);   // Phone
    CHECK_EQ(f.depth_sets, 3);
    CHECK_EQ(run(f, request(0x5D, 7, {}), r), 1); check_header(r, 0x5D, 7, Status::Ok, 1); check_bytes(r, kRspHeader, {3});
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x5D, 8, {1, 1}), r), 1); check_header(r, 0x5D, 8, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5D, 9, {4}), r), 1); check_header(r, 0x5D, 9, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
    f.depth_status = Status::Busy;
    CHECK_EQ(run(f, request(0x5D, 10, {1}), r), 1); check_header(r, 0x5D, 10, Status::Busy, 0);
}

// Cmd::ChargerSvoocCap (0x59): no payload reads, [mode(1)] sets the ceiling stage of the next run (0 off, 1 on, 2 USB-A); the
// reply is always [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2)] (the stage's result of the latest run; the last two
// appended for "stopped at": the highest VBUS the trigger saw and the adapter's last edge after the wake; then the VOOC family's
// ident byte of the run's detection row; then the OPPO test's cable flag and its unanswered-challenge count, u16 LE, 2026-11-29). Busy while a run is active.
static void test_charger_svooc_cap() {
    Fake f; Frame r;
    f.svooc_cap_info = {0, 5, 0, 4, 0x06D, 11120, 3300, 0xAC, 1, 0x0103};
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x59, 1, {}), r), 1);                    // a read moves nothing
    check_header(r, 0x59, 1, Status::Ok, 14); check_bytes(r, kRspHeader, {0, 5, 0, 4, 0x6D, 0x00, 0x70, 0x2B, 0xE4, 0x0C, 0xAC, 1, 0x03, 0x01});
    CHECK_EQ(f.svooc_cap_sets, 0); CHECK_EQ(f.calls, calls + 1);
    CHECK_EQ(run(f, request(0x59, 2, {2}), r), 1);
    check_header(r, 0x59, 2, Status::Ok, 14); check_bytes(r, kRspHeader, {2, 5, 0, 4, 0x6D, 0x00, 0x70, 0x2B, 0xE4, 0x0C, 0xAC, 1, 0x03, 0x01});
    CHECK_EQ(f.svooc_cap_set, 2); CHECK_EQ(f.svooc_cap_sets, 1);
    f.svooc_cap_info.word = 0x1FF;
    CHECK_EQ(run(f, request(0x59, 3, {}), r), 1); check_bytes(r, kRspHeader + 4, {0xFF, 0x01});   // the word is 16-bit little endian
    const int sets = f.svooc_cap_sets;
    CHECK_EQ(run(f, request(0x59, 4, {3}), r), 1); check_header(r, 0x59, 4, Status::BadArg, 0);   // an unknown mode never reaches the setter
    CHECK_EQ(run(f, request(0x59, 5, {1, 1}), r), 1); check_header(r, 0x59, 5, Status::BadLength, 0);
    CHECK_EQ(f.svooc_cap_sets, sets);
    f.svooc_cap_status = Status::Busy;
    CHECK_EQ(run(f, request(0x59, 6, {1}), r), 1); check_header(r, 0x59, 6, Status::Busy, 0);
}

static void test_charger_cable() {
    namespace cc = k2::ctcable;
    Fake f; Frame r;
    f.cable_info.choice = {cc::Kind::Saved, 0x0102};
    f.cable_info.run = {cc::Kind::Builtin, 0};
    std::snprintf(f.cable_info.run_name.data(), f.cable_info.run_name.size(), "EPR 50V 5A");
    // no payload reads: choice(3), run(3), name(24) and nothing reaches the setter
    CHECK_EQ(run(f, request(0x0D, 1, {}), r), 1);
    check_header(r, 0x0D, 1, Status::Ok, 30);
    check_bytes(r, kRspHeader, {2, 0x02, 0x01, 1, 0, 0, 'E', 'P', 'R', ' ', '5', '0', 'V', ' ', '5', 'A', 0});
    CHECK_EQ(r[kRspHeader + 29], 0);
    CHECK_EQ(f.cable_sets, 0);
    // [kind, seq(2)] sets the choice (little endian) and answers the same state
    CHECK_EQ(run(f, request(0x0D, 2, {2, 0x34, 0x12}), r), 1);
    check_header(r, 0x0D, 2, Status::Ok, 30);
    CHECK_EQ(f.cable_sets, 1); CHECK_EQ(f.cable_set.kind == cc::Kind::Saved, true); CHECK_EQ(f.cable_set.seq, 0x1234);
    CHECK_EQ(run(f, request(0x0D, 3, {1, 0, 0}), r), 1);
    check_header(r, 0x0D, 3, Status::Ok, 30);
    CHECK_EQ(f.cable_sets, 2); CHECK_EQ(f.cable_set.kind == cc::Kind::Builtin, true);
    CHECK_EQ(run(f, request(0x0D, 4, {0, 0, 0}), r), 1);
    CHECK_EQ(f.cable_sets, 3); CHECK_EQ(f.cable_set == cc::Choice{}, true);
    // the built-in id rides in seq: every id of the table is accepted (3 = the retired OnePlus mag id, kept as an alias of 4), the first past it is not
    CHECK_EQ(run(f, request(0x0D, 20, {1, 3, 0}), r), 1); check_header(r, 0x0D, 20, Status::Ok, 30);
    CHECK_EQ(f.cable_sets, 4); CHECK_EQ(f.cable_set.seq, 3);
    CHECK_EQ(run(f, request(0x0D, 21, {1, 4, 0}), r), 1); check_header(r, 0x0D, 21, Status::Ok, 30);
    CHECK_EQ(f.cable_sets, 5); CHECK_EQ(f.cable_set.seq, 4);
    CHECK_EQ(run(f, request(0x0D, 22, {1, 0, 0}), r), 1); check_header(r, 0x0D, 22, Status::Ok, 30);
    CHECK_EQ(f.cable_sets, 6); CHECK_EQ(f.cable_set.seq, 0);                     // 0 stays the default built-in (older clients)
    for (uint8_t id = 5; id < k2::emrec::kBuiltinIdEnd; ++id) {                 // 5..7 removed (read as 1); 8..11 Lenovo cables
        CHECK_EQ(run(f, request(0x0D, 23 + id, {1, id, 0}), r), 1); check_header(r, 0x0D, 23 + id, Status::Ok, 30);
    }
    // malformed requests never reach the backend
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x0D, 5, {1}), r), 1); check_header(r, 0x0D, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0D, 6, {1, 0, 0, 0}), r), 1); check_header(r, 0x0D, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0D, 7, {3, 0, 0}), r), 1); check_header(r, 0x0D, 7, Status::BadArg, 0);   // unknown kind
    CHECK_EQ(run(f, request(0x0D, 8, {2, 0, 0}), r), 1); check_header(r, 0x0D, 8, Status::BadArg, 0);   // a clone needs its id
    CHECK_EQ(run(f, request(0x0D, 9, {1, uint8_t(k2::emrec::kBuiltinIdEnd), 0}), r), 1);
    check_header(r, 0x0D, 9, Status::BadArg, 0);   // the first id past every id ever used is refused
    CHECK_EQ(f.calls, calls);
    // a run is active or the clone is gone: the backend's answer is the reply
    f.cable_status = Status::Busy;
    CHECK_EQ(run(f, request(0x0D, 10, {1, 0, 0}), r), 1); check_header(r, 0x0D, 10, Status::Busy, 0);
    f.cable_status = Status::BadArg;
    CHECK_EQ(run(f, request(0x0D, 11, {2, 9, 0}), r), 1); check_header(r, 0x0D, 11, Status::BadArg, 0);
}

static void test_charger_hunt() {
    namespace ct = k2::charger_test;
    Fake f; Frame r;
    f.hunt_reply.run_id = 0x01020304;
    f.hunt_reply.count = 2;
    auto& e = f.hunt_reply.slot;
    e.step = 7; e.cause = uint8_t(ct::HuntCause::RefusedDespiteOffer); e.answer = 2; e.last_step = 0x0A; e.caps = 5; e.pos = 3; e.type = 3;
    e.flags = 0x01CF; e.apdo_ma = 6000; e.req_mv = 11000; e.req_ma = 6000; e.cable_ma = 5000; e.authed_ms = 340; e.answer_ms = 12;
    e.apdo = 0xC0A8C8DC; e.rdo = 0x30001770;
    // slot 1 of 2: run id and count, then the slot field for field (little endian)
    CHECK_EQ(run(f, request(0x0E, 1, {1}), r), 1);
    check_header(r, 0x0E, 1, Status::Ok, 5 + 29);
    CHECK_EQ(f.hunt_asked, 1);
    check_bytes(r, kRspHeader, {4, 3, 2, 1, 2,   7, uint8_t(ct::HuntCause::RefusedDespiteOffer), 2, 0x0A, 5, 3, 3,
                                0xCF, 0x01, 0x70, 0x17, 0xF8, 0x2A, 0x70, 0x17, 0x88, 0x13, 0x54, 0x01, 0x0C, 0x00,
                                0xDC, 0xC8, 0xA8, 0xC0, 0x70, 0x17, 0x00, 0x30});
    // a slot at or past the count answers the header only
    CHECK_EQ(run(f, request(0x0E, 2, {2}), r), 1);
    check_header(r, 0x0E, 2, Status::Ok, 5);
    check_bytes(r, kRspHeader, {4, 3, 2, 1, 2});
    f.hunt_reply.count = 0;
    CHECK_EQ(run(f, request(0x0E, 3, {0}), r), 1);
    check_header(r, 0x0E, 3, Status::Ok, 5);
    // malformed requests never reach the backend
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x0E, 4, {}), r), 1); check_header(r, 0x0E, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0E, 5, {0, 0}), r), 1); check_header(r, 0x0E, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x0E, 6, {uint8_t(ct::kHuntSlots)}), r), 1); check_header(r, 0x0E, 6, Status::BadArg, 0);
    CHECK_EQ(f.calls, calls);
}

static void test_qrtest() {
    Fake f; Frame r;
    // list, no args: the first chunk of the fit table (off 0), header off(2) total(2) n(1).
    const std::size_t total = k2::qrtest::list_total();
    CHECK(total > 0);
    CHECK_EQ(run(f, request(0x53, 1, {kQrTestList}), r), 1);
    check_header(r, 0x53, 1, Status::Ok, 5 + std::min<std::size_t>(kQrTestChunk, total));
    CHECK_EQ(r[kRspHeader] | r[kRspHeader + 1] << 8, 0);
    CHECK_EQ(r[kRspHeader + 2] | r[kRspHeader + 3] << 8, total);
    CHECK_EQ(r[kRspHeader + 4], std::min<std::size_t>(kQrTestChunk, total));
    // The chunks from 0 reassemble the whole table (the same text list_line() builds).
    std::string all;
    {
        char line[48];
        for (int i = 0; i < k2::qrtest::kListLines; i++) {
            const int n = k2::qrtest::list_line(i, line);
            CHECK(n > 0);
            all.append(line, static_cast<std::size_t>(n));
        }
    }
    CHECK_EQ(all.size(), total);
    std::string got;
    for (std::size_t off = 0; off < total;) {
        CHECK_EQ(run(f, request(0x53, 2, {kQrTestList, uint8_t(off), uint8_t(off >> 8)}), r), 1);
        CHECK_EQ(r[kRspHeader] | r[kRspHeader + 1] << 8, off);
        CHECK_EQ(r[kRspHeader + 2] | r[kRspHeader + 3] << 8, total);
        const uint8_t n = r[kRspHeader + 4];
        CHECK_EQ(r[4], static_cast<uint8_t>(Status::Ok));
        CHECK_EQ(r[5], 5 + n);
        got.append(reinterpret_cast<const char*>(&r[kRspHeader + 5]), n);
        off += n;
        if (n == 0) break;
    }
    CHECK(got == all);
    // list with a bad length / an offset past the end.
    CHECK_EQ(run(f, request(0x53, 3, {kQrTestList, 0}), r), 1);
    check_header(r, 0x53, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x53, 4, {kQrTestList, uint8_t(total + 1), uint8_t((total + 1) >> 8)}), r), 1);
    check_header(r, 0x53, 4, Status::BadArg, 0);
    // show: ok echoes version px quiet and calls the backend once.
    CHECK_EQ(run(f, request(0x53, 5, {kQrTestShow, 13, 3, 4}), r), 1);
    check_header(r, 0x53, 5, Status::Ok, 3);
    check_bytes(r, kRspHeader, {13, 3, 4});
    CHECK(f.qrtest_show_called);
    CHECK_EQ(f.qrtest_shown[0], 13); CHECK_EQ(f.qrtest_shown[1], 3); CHECK_EQ(f.qrtest_shown[2], 4);
    // show: bad ranges answer BadArg with the reason as the payload, and the backend is not called.
    f.qrtest_show_called = false;
    auto show_bad = [&](std::initializer_list<uint8_t> p, const char* needle) {
        CHECK_EQ(run(f, request(0x53, 6, p), r), 1);
        CHECK_EQ(r[4], static_cast<uint8_t>(Status::BadArg));
        const std::string reason(reinterpret_cast<const char*>(&r[kRspHeader]), r[5]);
        CHECK(reason.find(needle) != std::string::npos);
        CHECK(!f.qrtest_show_called);
    };
    show_bad({kQrTestShow, 0, 3, 4}, "version 0");
    show_bad({kQrTestShow, 41, 3, 4}, "41");
    show_bad({kQrTestShow, 13, 1, 4}, "px 1");
    show_bad({kQrTestShow, 13, 4, 4}, "px 4");
    show_bad({kQrTestShow, 13, 3, 0}, "quiet 0");
    show_bad({kQrTestShow, 13, 3, 5}, "quiet 5");
    // show: the box does not fit the 240 px panel -> BadArg with the box size in the reason.
    show_bad({kQrTestShow, 25, 2, 2}, "242");
    show_bad({kQrTestShow, 14, 3, 4}, "243");
    show_bad({kQrTestShow, 26, 2, 1}, "246");
    // show: wrong lengths.
    CHECK_EQ(run(f, request(0x53, 7, {kQrTestShow, 13, 3}), r), 1);
    check_header(r, 0x53, 7, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x53, 8, {kQrTestShow, 13, 3, 4, 0}), r), 1);
    check_header(r, 0x53, 8, Status::BadLength, 0);
    // show: the backend's refusal is relayed.
    f.qrtest_status = Status::Busy;
    CHECK_EQ(run(f, request(0x53, 9, {kQrTestShow, 11, 3, 4}), r), 1);
    check_header(r, 0x53, 9, Status::Busy, 0);
    f.qrtest_status = Status::Ok;
    // stop: reports whether a test screen was showing; unknown op and empty payload.
    f.qrtest_stopped_value = true;
    CHECK_EQ(run(f, request(0x53, 10, {kQrTestStop}), r), 1);
    check_header(r, 0x53, 10, Status::Ok, 1);
    CHECK_EQ(r[kRspHeader], 1);
    CHECK(f.qrtest_stopped);
    f.qrtest_stopped_value = false;
    CHECK_EQ(run(f, request(0x53, 11, {kQrTestStop}), r), 1);
    check_header(r, 0x53, 11, Status::Ok, 1);
    CHECK_EQ(r[kRspHeader], 0);
    CHECK_EQ(run(f, request(0x53, 12, {kQrTestStop, 0}), r), 1);
    check_header(r, 0x53, 12, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x53, 13, {7}), r), 1);
    check_header(r, 0x53, 13, Status::BadArg, 0);
    CHECK_EQ(run(f, request(0x53, 14, {}), r), 1);
    check_header(r, 0x53, 14, Status::BadLength, 0);
}

// STOP (0x4B): no payload, no confirm (the safe direction); one backend call; reply = [active mask, vbus_mv i32 LE,
// fc_release_busy].
static void test_stop_wire() {
    Fake f;
    Frame r;
    f.stop_result = {0x0B, 9123, true};   // test + fc + spoof were active; 9123 mV; the FC release is still open
    CHECK_EQ(run(f, request(0x4B, 1, {}), r), 1);
    check_header(r, 0x4B, 1, Status::Ok, 6);
    check_bytes(r, kRspHeader, {0x0B, 0xA3, 0x23, 0x00, 0x00, 1});
    CHECK_EQ(f.stops, 1);
    f.stop_result = {0, 5004, false};
    run(f, request(0x4B, 2, {}), r);
    check_header(r, 0x4B, 2, Status::Ok, 6);
    check_bytes(r, kRspHeader, {0, 0x8C, 0x13, 0, 0, 0});
    CHECK_EQ(f.stops, 2);
    // a payload is refused and never reaches the backend
    run(f, request(0x4B, 3, {1}), r);
    check_header(r, 0x4B, 3, Status::BadLength, 0);
    CHECK_EQ(f.stops, 2);
    // a negative reading (the monitor not ready) is sent as a signed value
    f.stop_result = {0, -1, false};
    run(f, request(0x4B, 4, {}), r);
    check_bytes(r, kRspHeader, {0, 0xFF, 0xFF, 0xFF, 0xFF, 0});
}

static void test_lease_wire() {
    Fake f;
    Frame r;
    f.lease_result = {true, 17, 30, k2::lease::End::Expired};
    CHECK_EQ(run(f, request(0x4C, 1, {0}), r), 1);                      // status
    check_header(r, 0x4C, 1, Status::Ok, 6);
    check_bytes(r, kRspHeader, {1, 17, 0, 30, 0, 1});                   // armed, left_s u16, length_s u16, ended
    CHECK_EQ(f.lease_op, 0);
    f.lease_result = {false, 0, 600, k2::lease::End::None};
    run(f, request(0x4C, 2, {1, 0x58, 0x02}), r);                       // set 600 s (the maximum)
    check_header(r, 0x4C, 2, Status::Ok, 6);
    check_bytes(r, kRspHeader, {0, 0, 0, 0x58, 0x02, 0});
    CHECK_EQ(f.lease_op, 1);
    CHECK_EQ(f.lease_secs, 600);
    run(f, request(0x4C, 3, {1, 0, 0}), r);                             // 0 = the firmware default, passed through
    check_header(r, 0x4C, 3, Status::Ok, 6);
    CHECK_EQ(f.lease_secs, 0);
    CHECK_EQ(f.lease_calls, 3);
    // refusals never reach the backend
    run(f, request(0x4C, 4, {1, 0x59, 0x02}), r);                       // 601 s
    check_header(r, 0x4C, 4, Status::BadArg, 0);
    run(f, request(0x4C, 5, {}), r);
    check_header(r, 0x4C, 5, Status::BadLength, 0);
    run(f, request(0x4C, 6, {1}), r);
    check_header(r, 0x4C, 6, Status::BadLength, 0);
    run(f, request(0x4C, 7, {0, 5}), r);
    check_header(r, 0x4C, 7, Status::BadLength, 0);
    run(f, request(0x4C, 8, {2}), r);
    check_header(r, 0x4C, 8, Status::BadArg, 0);
    CHECK_EQ(f.lease_calls, 3);
}

static void test_every_valid_request_refreshes_the_lease() {
    Fake f;
    Frame r;
    run(f, request(0x01, 1, {}), r);                                    // ping
    CHECK_EQ(f.lease_touches, 1);
    run(f, request(0x03, 2, {}), r);                                    // state
    run(f, request(0x4B, 3, {}), r);                                    // stop
    run(f, request(0x4C, 4, {0}), r);                                   // lease status
    run(f, request(0x7E, 5, {}), r);                                    // an unknown command from a live host still counts
    run(f, request(0x44, 6, {1}), r);                                   // a malformed one too (BadLength)
    CHECK_EQ(f.lease_touches, 6);
    std::vector<uint8_t> bad = request(0x01, 7, {});
    bad[0] ^= 0xFF;                                                     // not our magic: not a request, no refresh
    CHECK_EQ(run(f, bad, r), 0);
    CHECK_EQ(f.lease_touches, 6);
    CHECK_EQ(f.lease_arms, 0);
}

static void test_arming_commands_arm_only_when_accepted_above_5v() {
    Fake f;
    Frame r;
    // pd request: position 1 is vSafe5V and arms nothing; any other position, or a voltage above 5 V, arms
    run(f, request(0x41, 1, {1, 1, 0, 0, 0, 0}), r);
    CHECK_EQ(f.lease_arms, 0);
    run(f, request(0x41, 2, {2, 1, 0, 0, 0, 0}), r);                    // pos 2, confirm
    CHECK_EQ(f.lease_arms, 1);
    run(f, request(0x41, 3, {1, 1, 0x28, 0x23, 0, 0}), r);              // pos 1 but 9000 mV (a PPS-style target), confirm
    CHECK_EQ(f.lease_arms, 2);
    f.rq_result = {Status::BadArg, 3};                                  // refused: nothing is held, nothing armed
    run(f, request(0x41, 4, {2, 1, 0, 0, 0, 0}), r);
    CHECK_EQ(f.lease_arms, 2);
    f.rq_result = {Status::NeedConfirm, 0};
    run(f, request(0x41, 5, {2, 0, 0, 0, 0, 0}), r);
    CHECK_EQ(f.lease_arms, 2);
    f.guard_res = 3;                                                    // GUARD supply on: refused (its result byte) arms nothing
    run(f, request(0x5F, 5, {6, 0, 0x28, 0x23, 0xE8, 3}), r);
    CHECK_EQ(f.lease_arms, 2);
    f.guard_res = 0;
    run(f, request(0x5F, 5, {0, 2}), r);                                // nor does a status
    CHECK_EQ(f.lease_arms, 2);
    run(f, request(0x5F, 5, {6, 0, 0x28, 0x23, 0xE8}), r);
    check_header(r, 0x5F, 5, Status::BadLength, 0);
    run(f, request(0x5F, 5, {6, 0, 0x88, 0x13, 0xE8, 3}), r);           // on, at 5 V too: a supply dies with its host
    CHECK_EQ(f.lease_arms, 3);
    f.lease_arms = 2;
    f.rq_result = {};

    // pd attach: the default target is 5 V (no arm); above 5 V arms when accepted
    run(f, request(0x48, 6, {0x88, 0x13}), r);                          // 5000 mV
    CHECK_EQ(f.lease_arms, 2);
    f.attach_raised = false;                                            // accepted, but only Rd was presented / no PDO / the request failed
    run(f, request(0x48, 7, {0x28, 0x23, 0, 0, 1}), r);                 // 9000 mV, confirm
    CHECK_EQ(f.lease_arms, 2);                                          // nothing was raised: no lease
    f.attach_raised = true;                                             // the sink engine took a request above 5 V
    run(f, request(0x48, 7, {0x28, 0x23, 0, 0, 1}), r);
    CHECK_EQ(f.lease_arms, 3);
    f.attach_verdict = {Status::Busy, 5};
    run(f, request(0x48, 8, {0x28, 0x23, 0, 0, 1}), r);                 // ports busy: refused
    CHECK_EQ(f.lease_arms, 3);
    f.attach_verdict = {Status::NeedConfirm, 0};
    run(f, request(0x48, 8, {0x28, 0x23, 0, 0, 0}), r);                 // not confirmed
    CHECK_EQ(f.lease_arms, 3);
    f.attach_verdict = {};
    f.attach_raised = false;

    // fc: a trigger above 5 V and any scan arm; status, reset and a 5 V trigger do not
    run(f, request(0x32, 9, {3, 1, 0x28, 0x23, 1}), r);                 // trigger qc3 at 9000 mV, confirm
    CHECK_EQ(f.lease_arms, 4);
    run(f, request(0x32, 10, {3, 1, 0x88, 0x13, 0}), r);                // 5000 mV
    run(f, request(0x32, 11, {0}), r);                                  // status
    run(f, request(0x32, 12, {1}), r);                                  // reset
    CHECK_EQ(f.lease_arms, 4);
    run(f, request(0x32, 13, {2, 1}), r);                               // scan, confirm
    CHECK_EQ(f.lease_arms, 5);
    f.fc_status = Status::Busy;
    run(f, request(0x32, 14, {2, 1}), r);                               // a scan the backend refused
    run(f, request(0x32, 15, {3, 1, 0x28, 0x23, 1}), r);
    CHECK_EQ(f.lease_arms, 5);
    f.fc_status = Status::Ok;
    run(f, request(0x32, 16, {3, 1, 0x28, 0x23, 0}), r);                // above 5 V without confirm: the dispatcher refuses
    CHECK_EQ(f.lease_arms, 5);

    // action: only the fc scan, with confirm
    run(f, request(0x06, 17, {4, 1}), r);
    CHECK_EQ(f.lease_arms, 6);
    run(f, request(0x06, 18, {4}), r);                                  // no confirm byte: NeedConfirm
    run(f, request(0x06, 19, {1}), r);                                  // pd-rescan
    CHECK_EQ(f.lease_arms, 6);

    // nothing else arms
    run(f, request(0x01, 20, {}), r);
    run(f, request(0x4B, 21, {}), r);
    run(f, request(0x44, 22, {}), r);
    run(f, request(0x42, 23, {}), r);
    CHECK_EQ(f.lease_arms, 6);
}

// The same dispatcher over a backend whose lease_arm() drives the real k2::lease::Lease (the firmware's model), so the
// tests read the lease's own `armed` flag, not a call counter. now_ms is the test clock.
struct LeaseFake : Fake {
    k2::lease::Lease model;
    uint32_t now_ms = 1000;
    void lease_arm() { model.arm(now_ms); }
    void lease_touch() { model.touch(now_ms); }
    bool armed() const { return model.info(now_ms).armed; }
};

static void test_lease_arms_only_for_what_was_raised() {
    LeaseFake f;
    Frame r;
    f.attach_raised = false;
    // a pd attach that only presented Rd (or found no PDO, or whose request failed) is accepted but raised nothing
    run(f, request(0x48, 1, {0x28, 0x23, 0, 0, 1}), r);                 // 9000 mV, confirm
    CHECK(!f.armed());
    // refused attaches (busy / inline / not confirmed) raise nothing either
    f.attach_verdict = {Status::Busy, 5};
    run(f, request(0x48, 2, {0x28, 0x23, 0, 0, 1}), r);
    CHECK(!f.armed());
    f.attach_verdict = {Status::NeedConfirm, 0};
    run(f, request(0x48, 3, {0x28, 0x23, 0, 0, 0}), r);
    CHECK(!f.armed());
    f.attach_verdict = {};
    // the attach whose request the sink engine accepted holds 9 V: armed
    f.attach_raised = true;
    run(f, request(0x48, 4, {0x28, 0x23, 0, 0, 1}), r);
    CHECK(f.armed());
    // a later failed command does not clear an armed lease (nothing but stop / release / reset / test / settle does)
    f.attach_raised = false;
    run(f, request(0x48, 5, {0x28, 0x23, 0, 0, 1}), r);                 // accepted, raised nothing
    CHECK(f.armed());
    f.attach_verdict = {Status::Busy, 5};
    run(f, request(0x48, 6, {0x28, 0x23, 0, 0, 1}), r);                 // refused
    CHECK(f.armed());
    f.attach_verdict = {};
    f.rq_result = {Status::BadArg, 3};
    run(f, request(0x41, 7, {2, 1, 0, 0, 0, 0}), r);                    // a refused pd request
    CHECK(f.armed());
    f.rq_result = {};
}

// Cmd::MiCableAuth (0x5C): [0] reads, [1, on, key, trailing u32 LE, half, reply, payload] sets; rsp the 9 config bytes. Every other
// length (the empty payload included: no byte of it may be read before its size is known) is BadLength, an out-of-range field BadArg,
// and neither reaches the backend.
static void test_mi_cable_auth() {
    Fake f; Frame r;
    const auto req = [](uint8_t seq, const std::vector<uint8_t>& p) {
        std::vector<uint8_t> v = {kReqMagic0, kReqMagic1, 0x5C, seq, static_cast<uint8_t>(p.size())};
        v.insert(v.end(), p.begin(), p.end());
        v.resize(kFrameSize, 0);
        return v;
    };
    const int calls = f.calls;
    CHECK_EQ(run(f, request(0x5C, 1, {}), r), 1); check_header(r, 0x5C, 1, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 2, {0, 0}), r), 1); check_header(r, 0x5C, 2, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 3, {4}), r), 1); check_header(r, 0x5C, 3, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 4, {2, 0}), r), 1); check_header(r, 0x5C, 4, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 5, {3}), r), 1); check_header(r, 0x5C, 5, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 6, {3, 0, 0}), r), 1); check_header(r, 0x5C, 6, Status::BadLength, 0);
    CHECK_EQ(run(f, request(0x5C, 7, {3, 10}), r), 1); check_header(r, 0x5C, 7, Status::BadArg, 0);
    for (uint8_t n = 1; n <= 11; ++n) {
        if (n == 10) continue;
        std::vector<uint8_t> p(n, 0); p[0] = 1;
        CHECK_EQ(run(f, req(uint8_t(10 + n), p), r), 1); check_header(r, 0x5C, uint8_t(10 + n), Status::BadLength, 0);
    }
    const std::vector<uint8_t> good = {1, 1, 9, 0x78, 0x56, 0x34, 0x12, 1, 1, 1};
    for (unsigned i : {1u, 2u, 7u, 8u, 9u}) {
        std::vector<uint8_t> p = good; p[i] = i == 2 ? 10 : 2;
        CHECK_EQ(run(f, req(uint8_t(30 + i), p), r), 1); check_header(r, 0x5C, uint8_t(30 + i), Status::BadArg, 0);
    }
    CHECK_EQ(f.calls, calls);
    CHECK_EQ(run(f, request(0x5C, 40, {0}), r), 1);
    check_header(r, 0x5C, 40, Status::Ok, 9); check_bytes(r, kRspHeader, {1, 7, 0, 0, 0, 0, 0, 0, 0});
    CHECK_EQ(f.mi_auth_req == std::vector<uint8_t>{0}, true);
    CHECK_EQ(run(f, req(41, good), r), 1);
    check_header(r, 0x5C, 41, Status::Ok, 9);
    CHECK_EQ(f.mi_auth_req == good, true);
    CHECK_EQ(f.calls, calls + 2);
}

// PD_TRIGGER_STATUS appends the contract observed inline (flags, pos, mv u16, ma u16) after auto_hold: 27 bytes; then the contract (valid, mv u16, ma u16): 32;
// then the line held after a VBUS cut (u8): 33; then detached by `pd detach` (u8): 34; then the port's cable and whether the
// charger asked it (u8 each): 36; then a refused `pd attach` level (mv u16, ma u16) and the current there is at it (u16): 42.
static void test_pd_trigger_observed_contract() {
    PdTriggerSnapshot s;
    s.auto_hold = 1;
    s.obs_flags = 1;
    s.obs_pos = 3;
    s.obs_mv = 12000;
    s.obs_ma = 3000;
    std::array<uint8_t, 64> out{};
    const size_t n = encode_pd_trigger(out, s);
    CHECK_EQ(n, size_t(44));
    CHECK_EQ(out[20], 1);
    CHECK_EQ(out[21], 1);
    CHECK_EQ(out[22], 3);
    CHECK_EQ(out[23] | out[24] << 8, 12000);
    CHECK_EQ(out[25] | out[26] << 8, 3000);
    s.con_valid = 1; s.con_mv = 9000; s.con_ma = 2000;
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[27], 1);
    CHECK_EQ(out[28] | out[29] << 8, 9000);
    CHECK_EQ(out[30] | out[31] << 8, 2000);
    CHECK_EQ(out[32], 0);
    s.cut_line = 1;                                // the Rd held on CC1 after a VBUS cut with the Rp kept: 33 bytes
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[32], 1);
    CHECK_EQ(out[33], 0);
    s.detached = 1;
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[33], 1);
    s.detached = 1; s.cable = 0xFF; s.cable_asked = 1;
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[33], 1); CHECK_EQ(out[34], 0xFF); CHECK_EQ(out[35], 1);
    s.asked_mv = 24000; s.asked_ma = 3000; s.offered_ma = 2000;   // `pd attach` refused: the level and what there is of it
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[36] | out[37] << 8, 24000);
    CHECK_EQ(out[38] | out[39] << 8, 3000);
    CHECK_EQ(out[40] | out[41] << 8, 2000);
    s.cable_seq = 0x0102;   // a saved clone `pd attach` set: its library id beside the cable byte 0xFF
    CHECK_EQ(encode_pd_trigger(out, s), size_t(44));
    CHECK_EQ(out[34], 0xFF);
    CHECK_EQ(out[42] | out[43] << 8, 0x0102);
}

// Cards TAG is a read: [6, no u16] exactly, never a write.
static void test_cards_tag_request() {
    bool w = true;
    const uint8_t ok[] = {k2::remote::kCardsTag, 3, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(ok, w)), int(k2::remote::Status::Ok));
    CHECK_EQ(w, false);
    const uint8_t shorter[] = {k2::remote::kCardsTag, 3};
    CHECK_EQ(int(k2::remote::detail::validate_cards(shorter, w)), int(k2::remote::Status::BadLength));
    const uint8_t longer[] = {k2::remote::kCardsTag, 3, 0, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(longer, w)), int(k2::remote::Status::BadLength));
    const uint8_t deep[] = {k2::remote::kCardsDeep, 3, 0, 1};
    CHECK_EQ(int(k2::remote::detail::validate_cards(deep, w)), int(k2::remote::Status::Ok));
    const uint8_t prov[] = {k2::remote::kCardsProv, 3, 0, 1};   // PROV [8, no u16, part]: a read, part 0 or 1
    CHECK_EQ(int(k2::remote::detail::validate_cards(prov, w)), int(k2::remote::Status::Ok));
    CHECK_EQ(w, false);
    const uint8_t prov_part[] = {k2::remote::kCardsProv, 3, 0, 2};
    CHECK_EQ(int(k2::remote::detail::validate_cards(prov_part, w)), int(k2::remote::Status::BadArg));
    const uint8_t prov_short[] = {k2::remote::kCardsProv, 3, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(prov_short, w)), int(k2::remote::Status::BadLength));
    const uint8_t ident[] = {k2::remote::kCardsIdent, 3, 0};    // IDENT [9, no u16]: a read
    CHECK_EQ(int(k2::remote::detail::validate_cards(ident, w)), int(k2::remote::Status::Ok));
    CHECK_EQ(w, false);
    const uint8_t ident_long[] = {k2::remote::kCardsIdent, 3, 0, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(ident_long, w)), int(k2::remote::Status::BadLength));
    const uint8_t merge[] = {k2::remote::kCardsMerge, 1, 0, 19, 0, 1};   // MERGE [10, src u16, dst u16, 1]: a write
    CHECK_EQ(int(k2::remote::detail::validate_cards(merge, w)), int(k2::remote::Status::Ok));
    CHECK_EQ(w, true);
    const uint8_t merge_unconfirmed[] = {k2::remote::kCardsMerge, 1, 0, 19, 0, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(merge_unconfirmed, w)), int(k2::remote::Status::BadArg));
    const uint8_t merge_short[] = {k2::remote::kCardsMerge, 1, 0, 19, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(merge_short, w)), int(k2::remote::Status::BadLength));
    const uint8_t unknown[] = {k2::remote::kCardsMerge + 1, 3, 0};
    CHECK_EQ(int(k2::remote::detail::validate_cards(unknown, w)), int(k2::remote::Status::BadArg));
}

// fc reset while a charger test runs is refused (it cancelled the user's run on 2026-12-08); stop stays the explicit cancel. A
// stuck 5 V release still takes it; every other op but status waits for any owner of the ports.
static void test_fc_reset_refused_while_a_test_runs() {
    CHECK(fc_refused(kFcReset, true, true));
    CHECK(!fc_refused(kFcReset, false, true));    // a release holds the ports: the reset ends a stuck one
    CHECK(!fc_refused(kFcReset, false, false));
    CHECK(!fc_refused(kFcStatus, true, true));
    CHECK(fc_refused(kFcTrigger, false, true));
    CHECK(fc_refused(kFcScan, true, true));
    CHECK(!fc_refused(kFcTrigger, false, false));
}

int main() {
    test_fc_reset_refused_while_a_test_runs();
    test_settings_command();
    test_action_link_reset();
    test_action_epr_read();
    test_cards_tag_request();
    test_pd_trigger_observed_contract();
    test_lease_arms_only_for_what_was_raised();
    test_lease_wire();
    test_every_valid_request_refreshes_the_lease();
    test_arming_commands_arm_only_when_accepted_above_5v();
    test_stop_wire();
    test_charger_hunt();
    test_charger_cable();
    test_charger_units();
    test_charger_test_start_cancel_wire();
    test_charger_avs_sweep();
    test_charger_scp_sweep();
    test_charger_level();
    test_charger_sweep_depth();
    test_charger_svooc_cap();
    test_charger_test_wire(); test_charger_test_now_wire(); test_charger_test_view_wire(); test_charger_test_spec_forms_retired();
     test_sweep_row_wire_carries_points(); test_sweep_row_that_never_ran_carries_zero_points(); test_folded_pass_reason_over_both_schemas(); test_later_reasons_read_as_older_words_in_schema_1(); test_cut_no_reply_over_both_schemas();
    test_identify_refusal_wire_mapping();
    test_pd_attach_wire();
    test_pd_detach_wire();
    test_active_pd_commands();
    test_store();
    test_cable_r_retired();
    test_lab();
    test_emlib();
    test_emlib_writes_refused_while_busy();
    test_store_cards_writes_refused_while_busy();
    test_store_reads_wait_for_a_timing_run();
    test_store_read_log();
    test_cards();
    test_twin_dispatch();
    test_blackbox();
    test_transcap();
    test_trace_hid();
    test_cdc_stream();
    test_diagnose();
    test_battery();
    test_debug_fake_pdos();
    test_debug_link(); test_state_heat_flags();
    test_debug_epr_info();
    test_debug_lcd();
    test_debug_loop();
    test_debug_stages();
    test_debug_flash();
    test_debug_cc_probe();
    test_debug_without_diag_cmds();
    test_debug_eeprom();
    test_debug_eeprom_cal_clear();
    test_debug_eeprom_page_cas();
    test_emarker_probe();
    test_debug_pd_msg();
    test_screenshot();
    test_stream_frame();
    test_parse_valid();
    test_parse_bad_magic_and_short();
    test_truncated();
    test_oversize();
    test_unknown_command();
    test_seq_echo();
    test_ping();
    test_ping_long_git_string();
    test_ping_full_version_string();
    test_button();
    test_shell_control_hook();
    test_state();
    test_state_session_part();
    test_state_diag_part();
    test_state_keys_part();
    test_state_calibration_part();
    test_adc_raw();
    test_ripple();
    test_fc();
    test_fc_vooc_monitor();   // vooc-monitor
    test_fc_svooc_trigger();  // svooc-trigger
    test_lab_listen();
    test_lab_tune();
    test_lines_locked_by_the_svooc_trigger();
    test_ripple_frame();
    test_pdos();
    test_emarker();
    test_identity();
    test_action_page_reboot_log();
    test_dfu_enter();
    test_factory_wipe();
    test_flash_dump();
    test_memory();
    test_power();
    test_boot_info();
    test_ufcs();
    test_pd_stress();
    test_pd_spec();
    test_loop_probe();
    test_qrtest();
    test_debug_fault();
    test_build_response_pads_and_cuts();
    test_mi_cable_auth();
    test_pd_limit_wire();
#if K2_OPPO_PROBE
    test_oppo_probe_wire();
#else
    test_oppo_probe_absent();
#endif
    return test_report("test_remote_proto");
}
