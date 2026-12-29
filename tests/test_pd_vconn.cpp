// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::pd::Vconn: the sink-side VCONN_Swap engine (pure logic, no hardware).
#include "k2/pd/pd_vconn.hpp"
#include "test_util.h"

using namespace k2::pd;

static int tx_type(Vconn& v) {
    TxMsg m;
    if (!v.take_tx(m, 2)) return -1;
    return m.header & 0x1F;
}

static void test_accept_path() {
    Vconn v;
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(v.request(1000), true);
    CHECK_EQ(v.request(1001), false);                       // already running
    CHECK_EQ(tx_type(v), int(kCtlVconnSwap));
    CHECK_EQ(tx_type(v), -1);                               // one message only
    CHECK_EQ(v.want_on(), false);
    v.on_control(kCtlAccept, 1010);
    CHECK_EQ(int(v.state()), int(VconnState::Settling));
    CHECK_EQ(v.want_on(), true);                            // driver switches VCONN on now
    v.tick(1015);
    CHECK_EQ(int(v.state()), int(VconnState::Settling));    // not settled yet
    CHECK_EQ(tx_type(v), -1);
    v.tick(1010 + kVconnSettleMs);
    CHECK_EQ(int(v.state()), int(VconnState::On));
    CHECK_EQ(tx_type(v), int(kCtlPsRdy));
    CHECK_EQ(v.want_on(), true);
}

static void test_refusals() {
    const struct { std::uint8_t type; VconnWhy why; } cases[] = {
        {kCtlReject, VconnWhy::Rejected}, {kCtlWait, VconnWhy::Wait}, {kCtlNotSupported, VconnWhy::NotSupported}};
    for (const auto& c : cases) {
        Vconn v;
        v.request(0);
        (void)tx_type(v);
        v.on_control(c.type, 5);
        CHECK_EQ(int(v.state()), int(VconnState::Failed));
        CHECK_EQ(int(v.why()), int(c.why));
        CHECK_EQ(v.want_on(), false);
        CHECK_EQ(v.request(10), true);                      // a failed swap may be retried
    }
}

static void test_timeout() {
    Vconn v;
    v.request(100);
    (void)tx_type(v);
    v.tick(100 + kVconnResponseMs - 1);
    CHECK_EQ(int(v.state()), int(VconnState::SwapSent));
    v.tick(100 + kVconnResponseMs);
    CHECK_EQ(int(v.state()), int(VconnState::Failed));
    CHECK_EQ(int(v.why()), int(VconnWhy::Timeout));
    CHECK_EQ(v.want_on(), false);
}

static void test_partner_takes_role_back() {
    Vconn v;
    v.request(0);
    (void)tx_type(v);
    v.on_control(kCtlAccept, 1);
    v.tick(1 + kVconnSettleMs);
    (void)tx_type(v);                                       // PS_RDY
    v.on_control(kCtlVconnSwap, 500);
    CHECK_EQ(int(v.state()), int(VconnState::Releasing));
    CHECK_EQ(tx_type(v), int(kCtlAccept));
    CHECK_EQ(v.want_on(), true);                            // still on until the partner's PS_RDY
    CHECK_EQ(int(v.swaps_rx()), 1);
    v.on_control(kCtlPsRdy, 510);
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(int(v.why()), int(VconnWhy::ReleasedByPartner));
    CHECK_EQ(v.want_on(), false);
}

static void test_partner_ps_rdy_missing() {
    Vconn v;
    v.request(0);
    (void)tx_type(v);
    v.on_control(kCtlAccept, 1);
    v.tick(1 + kVconnSettleMs);
    (void)tx_type(v);
    v.on_control(kCtlVconnSwap, 500);
    (void)tx_type(v);
    v.tick(500 + kVconnReleaseMs);
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(int(v.why()), int(VconnWhy::Timeout));
    CHECK_EQ(v.want_on(), false);
}

static void test_not_source_refuses_partner_swap() {
    Vconn v;
    v.on_control(kCtlVconnSwap, 0);
    CHECK_EQ(tx_type(v), int(kCtlNotSupported));            // we do not take the role unasked
    CHECK_EQ(v.want_on(), false);
    CHECK_EQ(int(v.state()), int(VconnState::Off));
}

// PD 2.0 has no Not_Supported: the same refusal goes out as Reject (docs/protocols/PD_SINK_REPLIES.md)
static void test_not_source_refuses_partner_swap_pd2() {
    Vconn v;
    v.on_control(kCtlVconnSwap, 0);
    TxMsg m;
    CHECK_EQ(v.take_tx(m, 1), true);
    CHECK_EQ(int(m.header & 0x1F), int(kCtlReject));
    CHECK_EQ(int((m.header >> 6) & 3), 1);
}

static void test_reset() {
    Vconn v;
    v.request(0);
    v.on_control(kCtlAccept, 1);
    CHECK_EQ(v.want_on(), true);
    v.reset();
    CHECK_EQ(v.want_on(), false);
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(tx_type(v), -1);
}

// The lab round trip: a role-only take drives nothing, then our own swap hands the role back.
static void test_a_role_only_round_trip_gives_the_role_back() {
    const auto taken = [] {
        Vconn v;
        CHECK_EQ(v.give(0), false);                         // not the source yet
        v.request(0, true);
        (void)tx_type(v);
        v.on_control(kCtlAccept, 1);
        v.tick(1 + kVconnSettleMs);
        CHECK_EQ(int(v.state()), int(VconnState::On));
        CHECK_EQ(v.fake() && !v.want_on(), true);           // the role only
        CHECK_EQ(v.give(30), false);                        // the PS_RDY of the take goes out first
        CHECK_EQ(v.tx_idle() || v.send_raw(14), false);
        CHECK_EQ(tx_type(v), int(kCtlPsRdy));
        CHECK_EQ(v.tx_idle(), true);
        CHECK_EQ(v.give(100), true);
        CHECK_EQ(tx_type(v), int(kCtlVconnSwap));
        CHECK_EQ(int(v.state()), int(VconnState::GiveSent));
        return v;
    };
    Vconn v = taken();
    v.on_control(kCtlAccept, 110);
    CHECK_EQ(int(v.state()), int(VconnState::GiveWait));
    v.on_control(kCtlAccept, 111);                          // only the PS_RDY ends it
    v.tick(110 + kVconnReleaseMs - 1);
    CHECK_EQ(int(v.state()), int(VconnState::GiveWait));
    v.on_control(kCtlPsRdy, 120);
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(int(v.why()), int(VconnWhy::ReleasedByPartner));
    v = taken();
    v.on_control(kCtlAccept, 110);
    v.tick(110 + kVconnReleaseMs);                          // no PS_RDY: given up anyway
    CHECK_EQ(int(v.state()), int(VconnState::Off));
    CHECK_EQ(int(v.why()), int(VconnWhy::Timeout));
    const struct { std::uint8_t type; VconnWhy why; } no[] = {
        {kCtlReject, VconnWhy::Rejected}, {kCtlWait, VconnWhy::Wait}, {kCtlNotSupported, VconnWhy::NotSupported}};
    for (const auto& c : no) {                              // the partner declines: still the source
        v = taken();
        v.on_control(c.type, 110);
        CHECK_EQ(int(v.state()), int(VconnState::On));
        CHECK_EQ(int(v.why()), int(c.why));
    }
    v = taken();
    v.tick(100 + kVconnResponseMs - 1);
    CHECK_EQ(int(v.state()), int(VconnState::GiveSent));
    v.tick(100 + kVconnResponseMs);                         // no answer: still the source
    CHECK_EQ(int(v.state()), int(VconnState::On));
    CHECK_EQ(int(v.why()), int(VconnWhy::Timeout));
    CHECK_EQ(v.send_raw(14), true);                         // Data_Reset through the same slot
    CHECK_EQ(tx_type(v), 14);
}

int main() {
    test_accept_path();
    test_refusals();
    test_timeout();
    test_partner_takes_role_back();
    test_partner_ps_rdy_missing();
    test_not_source_refuses_partner_swap();
    test_not_source_refuses_partner_swap_pd2();
    test_reset();
    test_a_role_only_round_trip_gives_the_role_back();
    return test_report("test_pd_vconn");
}
