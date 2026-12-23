// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host integration tests for vendor PD SVID detection and active unlock in Sink:
// Motorola 0x22B8, Richtek 0x29CF (PD 3.0 & PD 2.0), and passive-only Dell/Lenovo/ASUS/Apple.
#include <array>
#include <cstdint>
#include <vector>

#include "k2/chargertest/le_bytes.hpp"
#include "k2/pd/moto_auth.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/pd_vdm.hpp"
#include "k2/pd/rtdc_auth.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

SourceCaps make_caps_5v() {
    SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    c.num_pdos = 2;
    c.pdos[0] = decode_pdo(0x0001912Cu);  // 5 V 3 A
    c.pdos[1] = decode_pdo(0x0002D12Cu);  // 9 V 3 A
    return c;
}

void send_vdm(Sink& sink, std::span<const std::uint32_t> vdos, std::uint32_t now, std::uint8_t rev = 2) {
    std::array<std::uint8_t, 28> buf{};
    for (std::size_t i = 0; i < vdos.size(); i++) k2::le::put32(&buf[4 * i], vdos[i]);
    sink.on_message(Sop::Sop, make_header(kMsgVendorDefined, std::uint8_t(vdos.size()), rev) | (1u << 8), buf, now);
}

std::uint32_t tx_word(const TxMsg& m, std::size_t i) { return k2::le::get32(&m.data[4 * i]); }

struct Rig {
    SourceCaps caps = make_caps_5v();
    Sink sink;
    std::uint32_t now = 1000;
    std::vector<TxMsg> sent;
    explicit Rig(std::uint8_t rev = 2) {
        caps.spec_rev = rev;
        sink.bind(&caps);
        sink.set_cap_mv(36000);
        sink.set_proactive_discover(false);
        sink.on_rp(2, now);  // SinkTxOK
        CHECK_EQ(int(sink.trigger({1, 0, 0}, now)), int(Err::Ok));
        pump();
        ctl(kCtlAccept, rev);
        ctl(kCtlPsRdy, rev);
        sent.clear();
    }
    void pump() {
        TxMsg m;
        while (sink.take_tx(m)) {
            sent.push_back(m);
            sink.on_tx_result(true, now);
        }
    }
    void run(std::uint32_t ms) {
        for (std::uint32_t i = 0; i < ms; i += 10) {
            now += 10;
            sink.tick(now);
            pump();
        }
    }
    void ctl(std::uint8_t type, std::uint8_t rev = 2) {
        sink.on_message(Sop::Sop, make_header(type, 0, rev) | (1u << 8), {}, now);
        pump();
    }
};

static void test_moto_svid_flow() {
    Rig r(2);
    const std::uint32_t svids[2] = {0xFF00A042u, 0x22B80000u};
    send_vdm(r.sink, svids, r.now);
    CHECK_EQ((r.sink.status().vendor_svids & kSvidBitMoto) != 0, true);
    CHECK_EQ(r.sink.vendor_chain_active(r.now), true);

    // Chain guard defers a sink-initiated Request while Moto runs.
    CHECK_EQ(int(r.sink.request_source_caps(r.now)), int(Err::Busy));

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(1));
    CHECK_EQ(tx_word(r.sent[0], 0), moto::kCapReq);

    const std::uint32_t cap_rx[3] = {moto::kCapAck, moto::kMotoMagic, 0x30363841u};
    send_vdm(r.sink, cap_rx, r.now);
    CHECK_EQ(r.sink.status().moto_detected, true);
    CHECK_STR(r.sink.moto_rating(), "068A");

#if __has_include("moto_keys_priv.h") || __has_include("../priv/moto_keys_priv.h")
    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(2));
    CHECK_EQ(tx_word(r.sent[1], 0), moto::kAuthReq);
    std::uint32_t d[4] = {};
    moto::auth_digest(moto::kChallenge, d);
    const std::uint32_t auth_rx[5] = {moto::kAuthAck, d[0], d[1], d[2], d[3]};
    send_vdm(r.sink, auth_rx, r.now);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(3));
    CHECK_EQ(tx_word(r.sent[2], 0), moto::kVerifyReq);
    const std::uint32_t ver_rx[2] = {moto::kVerifyAck, 1u};
    send_vdm(r.sink, ver_rx, r.now);
    CHECK_EQ(r.sink.status().moto_authed, true);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(4));
    CHECK_EQ(r.sent[3].header & 0x1Fu, kCtlGetSourceCap);
#else
    r.run(120);
    CHECK_EQ(r.sent.size(), std::size_t(1));  // zero-stub build stops after read-only cap query
#endif

    // Hard reset clears Moto state cleanly.
    r.sink.on_hard_reset_rx(r.now);
    CHECK_EQ(r.sink.status().moto_detected, false);
    CHECK_EQ(r.sink.status().moto_authed, false);
    CHECK_EQ(r.sink.status().vendor_svids, 0);
}

static void test_rtdc_pd3_flow() {
    Rig r(2);
    const std::uint32_t svids[2] = {0xFF00A042u, 0x29CF0000u};
    send_vdm(r.sink, svids, r.now);
    CHECK_EQ((r.sink.status().vendor_svids & kSvidBitRtdc) != 0, true);
    CHECK_EQ(r.sink.vendor_chain_active(r.now), true);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(1));
    CHECK_EQ(tx_word(r.sent[0], 0), 0x29CFA003u);

    const std::uint32_t dm_rx[2] = {0x29CFA043u, rtdc::kModeVal};
    send_vdm(r.sink, dm_rx, r.now);
    CHECK_EQ(r.sink.status().rtdc_detected, true);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(2));
    CHECK_EQ(tx_word(r.sent[1], 0), 0x29CFA104u);

    const std::uint32_t em_rx[1] = {0x29CFA144u};
    send_vdm(r.sink, em_rx, r.now);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(3));
    CHECK_EQ(tx_word(r.sent[2], 0), rtdc::kPd3TxHdr);

    const std::uint32_t r1_rx[3] = {0x29CF8050u, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), 0x55667788u};
    send_vdm(r.sink, r1_rx, r.now);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(4));
    CHECK_EQ(tx_word(r.sent[3], 0), rtdc::kPd3TxHdr);
    CHECK_EQ(tx_word(r.sent[3], 1), rtdc::auth_code(0x55667788u));

    const std::uint32_t r2_rx[2] = {0x29CF8050u, rtdc::kUnlockOk};
    send_vdm(r.sink, r2_rx, r.now);
    CHECK_EQ(r.sink.status().rtdc_authed, true);

    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(5));
    CHECK_EQ(r.sent[4].header & 0x1Fu, kCtlGetSourceCap);

    r.sink.on_hard_reset_rx(r.now);
    CHECK_EQ(r.sink.status().rtdc_detected, false);
    CHECK_EQ(r.sink.status().rtdc_authed, false);
}

static void test_passive_vendors_send_no_vdms() {
    Rig r(2);
    const std::uint32_t svids[3] = {0xFF00A042u, 0x413C17EFu, 0x0B0505ACu};
    send_vdm(r.sink, svids, r.now);
    const std::uint8_t want = kSvidBitDell | kSvidBitLenovo | kSvidBitAsus | kSvidBitApple;
    CHECK_EQ(r.sink.status().vendor_svids, want);
    CHECK_EQ(r.sink.vendor_chain_active(r.now), false);
    r.run(1000);
    CHECK_EQ(r.sent.size(), std::size_t(0));
}

}  // namespace

int main() {
    test_moto_svid_flow();
    test_rtdc_pd3_flow();
    test_passive_vendors_send_no_vdms();
    return test_report("test_pd_sink_vendor");
}
