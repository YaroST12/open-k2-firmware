// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include <vector>

#include "k2/chargertest/le_bytes.hpp"
#include "k2/pd/pd_sink.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

// | 9 V 3 A | 15 V 3 A | 20 V 5 A | PPS 3.3-11 V 3 A | PPS 3.3-21 V 5 A
SourceCaps make_caps(bool with_epr = false) {
    SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    std::uint32_t raw[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000640C8,
                           0xC0DC2164, 0xC1A4213C};
    c.num_pdos = 6;
    for (int i = 0; i < 6; i++) c.pdos[i] = decode_pdo(raw[i]);
    if (with_epr) {  // 28 V fixed at 8, AVS 15-48 V at 9
        c.epr = true;
        c.num_pdos = 9;
        c.pdos[0] = decode_pdo(0x0081912C);  // an EPR source says so in PDO 1 (bit 23)
        c.pdos[7] = decode_pdo(0x0008C1F4);  // fixed 28 V 5 A
        c.pdos[8] = decode_pdo(0xD3C0968C);  // EPR AVS 15-48 V, 140 W
    }
    return c;
}

// The SPR list of a source that has an EPR list too: make_caps() with the EPR bit in PDO 1.
SourceCaps epr_source_caps() {
    SourceCaps c = make_caps();
    c.pdos[0] = decode_pdo(0x0081912C);
    return c;
}

struct Rig {
    SourceCaps caps = make_caps();
    Sink sink;
    std::uint32_t now = 1000;
    std::vector<TxMsg> sent;
    explicit Rig(std::uint32_t cap = 36000) {
        sink.bind(&caps);
        sink.set_cap_mv(cap);
        sink.set_proactive_discover(false);  // these tests cover the Request engine, not VDM discovery
    }
    void pump() {
        TxMsg m;
        while (sink.take_tx(m)) { sent.push_back(m); sink.on_tx_result(true, now); }
    }
    void run(std::uint32_t ms) { for (std::uint32_t i = 0; i < ms; i += 10) { now += 10; sink.tick(now); pump(); } }
    void ctl(std::uint8_t type) { sink.on_message(Sop::Sop, make_header(type, 0, 2) | (1u << 8), {}, now); pump(); }
    void data(std::uint8_t type, std::uint32_t obj) {
        const std::uint8_t b[4] = {std::uint8_t(obj), std::uint8_t(obj >> 8), std::uint8_t(obj >> 16), std::uint8_t(obj >> 24)};
        sink.on_message(Sop::Sop, make_header(type, 1, 2) | (1u << 8), b, now);
        pump();
    }
    std::uint32_t last_rdo() const {
        const auto& m = sent.back();
        return m.data[0] | (m.data[1] << 8) | (m.data[2] << 16) | (std::uint32_t(m.data[3]) << 24);
    }
    unsigned last_type() const { return sent.back().header & 0x1F; }
    void accept_and_ready() { ctl(kCtlAccept); ctl(kCtlPsRdy); }
    // one complete (single chunk) EPR_Source_Capabilities message from the source
    void epr_caps_done() {
        std::uint8_t chunk[28] = {};
        const std::uint16_t eh = 20 | (1u << 15);
        chunk[0] = eh & 0xFF; chunk[1] = eh >> 8;
        sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 6, 2, true) | (1u << 8), chunk, now);
        pump();
    }
};

}  // namespace

static void hard_reset_flags_a_resume_and_pdo1_restores_5v() {
    Rig r;
    r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.sink.on_hard_reset_rx(r.now);
    r.run(1000);
    CHECK_EQ(r.sink.take_resume(), true);
    CHECK_EQ(r.sink.take_resume(), false);
    r.sink.trigger({1, 0, 0}, r.now); r.pump();
    CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
    r.accept_and_ready();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().pos), 1);
}

// A Hard Reset the K2 sends while it owns the negotiation is answered like the source's: resume flagged, so the next caps get PDO 1.
// Not the tool's forced one, not a K2 that never sends one (self-powered), not a passive K2 that negotiated nothing.
static void the_sinks_own_hard_reset_flags_a_resume() {
    {   // Accept, no PS_RDY: the timeout's Hard Reset, then the resume
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.ctl(kCtlAccept);
        r.run(kPsRdyMs + 50);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Failed));
        CHECK_EQ(r.sink.take_resume(), true);
        CHECK_EQ(r.sink.take_resume(), false);
    }
    {   // the Request itself unanswered: Requesting is owned too
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.run(2000);
        CHECK_EQ(r.sink.status().hard_resets >= 1u, true);
        CHECK_EQ(r.sink.take_resume(), true);
    }
    {   // the user's Hard Reset (forced): no resume
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.hard_reset(r.now); r.pump();
        CHECK_EQ(r.sink.take_resume(), false);
    }
    {   // never_hard_reset (self-powered): nothing goes out, nothing to resume
        Rig r; r.sink.set_never_hard_reset(true);
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.ctl(kCtlAccept);
        r.run(kPsRdyMs + 50);
        CHECK_EQ(r.sink.status().hard_resets, 0u);
        CHECK_EQ(r.sink.take_resume(), false);
    }
}

static void release_with_pdo1_in_flight_sends_nothing() {
    Rig r;
    r.sink.trigger({1, 0, 0}, r.now); r.pump();
    const auto n = r.sent.size();
    r.sink.release(r.now); r.pump();
    CHECK_EQ(r.sent.size(), n);                                          // nothing more on the wire
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));    // still waiting for the Accept
    CHECK_EQ(int(r.sink.status().held), 0);                              // but no longer a held trigger
    r.ctl(kCtlAccept);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
    r.ctl(kCtlPsRdy);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
    CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().held), 0);
    CHECK_EQ(r.sent.size(), n);
}

static void pps_downstep_without_ps_rdy_is_ready_once_vbus_settles() {
    // Lenovo C135 (hardware 2026-11-03), pattern no-psrdy-on-downstep: PPS 3.3 V from a 5 V contract is Accepted,
    // no PS_RDY ever follows, VBUS drains ~2 V/s. When VBUS has reached the target the output did make the
    // step: the contract is taken as ready (no Hard Reset, which cost this charger its output for good).
    Rig r;
    r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);   // PPS 3.3-11 V 3 A
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.run(kSettleMs + 100);
    CHECK_EQ(int(r.sink.trigger({6, 3300, 3000}, r.now)), int(Err::Ok));
    r.pump(); r.ctl(kCtlAccept);
    const std::size_t sent = r.sent.size();
    for (int mv = 5000; mv > 4000; mv -= 200) { r.sink.on_vbus(mv, r.now); r.pump(); r.run(100); }
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));   // still falling toward the target
    r.sink.on_vbus(3800, r.now); r.pump();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));   // one sample in the band is no step (review item B)
    for (std::uint32_t t = 0; t < kDownSettleMs + 100; t += 50) { r.sink.on_vbus(3800, r.now); r.pump(); r.run(50); }
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
    CHECK_EQ(int(r.sink.status().pos), 6);
    CHECK_EQ(int(r.sink.status().mv), 3300);
    CHECK_EQ(int(r.sink.status().held), 1);
    CHECK_EQ(int(r.sink.status().hard_resets), 0);
    CHECK_EQ(r.sent.size(), sent);                                      // nothing sent, in particular no Hard Reset
    r.run(kPsRdyDownMs + 500);                                          // the old deadline passes quietly
    CHECK_EQ(int(r.sink.status().hard_resets), 0);
    r.ctl(kCtlPsRdy);                                                   // a late PS_RDY changes nothing
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
}

static void pps_downstep_stuck_high_still_hard_resets() {
    // The same step with VBUS stuck above the target never gets the benefit: the 4 s window ends in a Hard Reset.
    Rig r;
    r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.run(kSettleMs + 100);
    r.sink.trigger({6, 3300, 3000}, r.now); r.pump(); r.ctl(kCtlAccept);
    for (std::uint32_t t = 0; t < kPsRdyDownMs + 100; t += 100) { r.sink.on_vbus(4500, r.now); r.pump(); r.run(100); }
    CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    CHECK_EQ(int(r.sink.status().result), int(SinkResult::Timeout));
}

static void release_waits_behind_the_reannounce_request() {
    Rig r;
    r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();    // 15 V
    CHECK_EQ(int(r.sink.status().pos), 3);
    r.caps = SourceCaps{};                                               // 5 V 1.5 A, 9 V 3 A, 15 V 3 A (20 V gone)
    r.caps.valid = true; r.caps.spec_rev = 2; r.caps.num_pdos = 3;
    r.caps.pdos[0] = decode_pdo(0x0001905A); r.caps.pdos[1] = decode_pdo(0x0002D12C); r.caps.pdos[2] = decode_pdo(0x0004B12C);
    const std::size_t n = r.sent.size();
    const std::uint8_t caps_bytes[4] = {0x5A, 0x90, 0x01, 0x00};
    r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 3, 2) | (1u << 8), caps_bytes, r.now);
    r.pump();
    CHECK_EQ(r.sent.size(), n + 1);                                      // the sink's answer: PDO 3 again
    CHECK_EQ(int((r.last_rdo() >> 28) & 7), 3);
    r.ctl(kCtlAccept);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
    r.sink.release(r.now); r.pump();                                     // the runner's release, 1.7 ms after the Accept
    CHECK_EQ(r.sent.size(), n + 1);                                      // not beside the first Request
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
    r.sink.release(r.now); r.pump();                                     // the runner asks every 250 ms: still nothing
    CHECK_EQ(r.sent.size(), n + 1);
    r.ctl(kCtlPsRdy);                                                    // PS_RDY of the first Request (VBUS stays 15 V)
    CHECK_EQ(r.sent.size(), n + 2);                                      // now the release goes out
    CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    r.accept_and_ready();
    CHECK_EQ(r.sent.size(), n + 2);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().mv), 5000);
    CHECK_EQ(int(r.sink.status().held), 0);
    for (const TxMsg& m : r.sent) CHECK_EQ(int(m.hard_reset), 0);
}

static void release_to_5v_is_verified_then_retried_then_hard_reset() {
    auto feed = [](Rig& r, int mv, std::uint32_t ms) {
        for (std::uint32_t i = 0; i < ms; i += 10) { r.now += 10; r.sink.on_vbus(mv, r.now); r.sink.tick(r.now); r.pump(); }
    };
    auto requests = [](const Rig& r) {
        std::size_t n = 0;
        for (const TxMsg& m : r.sent) if (!m.hard_reset && (m.header & 0x1F) == kDataRequest) ++n;
        return n;
    };
    {   // VBUS stays at 15 V: the release Request is repeated twice, then the sink sends a Hard Reset
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, 100);
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().verifying), 1);
        const std::size_t first = requests(r);
        feed(r, 14850, kSettleMs - 100);
        CHECK_EQ(requests(r), first);                                    // still inside the window
        feed(r, 14850, 200);
        CHECK_EQ(requests(r), first + 1);                                // retry 1: PDO 1 again
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
        CHECK_EQ(int(r.sink.status().verifying), 1);
        r.accept_and_ready();
        feed(r, 14850, kSettleMs + 200);
        CHECK_EQ(requests(r), first + 2);                                // retry 2
        r.accept_and_ready();
        CHECK_EQ(r.sink.status().hard_resets, 0u);
        feed(r, 14850, kSettleMs + 200);
        CHECK_EQ(requests(r), first + 2);                                // bounded: no third retry
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);                   // the Hard Reset
        CHECK_EQ(r.sink.status().hard_resets, 1u);
        CHECK_EQ(int(r.sink.status().verifying), 0);
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {   // VBUS comes down to 5 V in time: verified, no retry
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, 100);
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        const std::size_t first = requests(r);
        feed(r, 5050, 100);
        CHECK_EQ(int(r.sink.status().verifying), 0);
        feed(r, 5050, kSettleMs + kDescentMs);
        CHECK_EQ(requests(r), first);
        CHECK_EQ(r.sink.status().hard_resets, 0u);
    }
    {   // a no-load source still draining (falling >= 50 mV per 600 ms) gets the descent window, not a retry
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, 100);
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        const std::size_t first = requests(r);
        int mv = 14000;
        for (int i = 0; i < 20; ++i) { feed(r, mv, 200); mv -= 100; }    // 4 s: ~0.5 V/s fall
        CHECK_EQ(requests(r), first);
        CHECK_EQ(r.sink.status().hard_resets, 0u);
        feed(r, 5100, 100);
        CHECK_EQ(int(r.sink.status().verifying), 0);
    }
    {   // no VBUS samples at all (monitor offline): nothing to verify against, the release is taken as done
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().verifying), 0);
        r.run(kSettleMs * 3);
        CHECK_EQ(r.sink.status().hard_resets, 0u);
    }
    {   // a self-powered K2 retries the same way but never puts the Hard Reset on the wire
        Rig r;
        r.sink.set_never_hard_reset(true);
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, 100);
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        const std::size_t first = requests(r);
        feed(r, 14850, kSettleMs + 200); r.accept_and_ready();
        feed(r, 14850, kSettleMs + 200); r.accept_and_ready();
        feed(r, 14850, kSettleMs + 200);
        CHECK_EQ(requests(r), first + 2);
        for (const TxMsg& m : r.sent) CHECK_EQ(int(m.hard_reset), 0);
        CHECK_EQ(r.sink.status().hard_resets, 0u);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Failed));
        CHECK_EQ(int(r.sink.status().verifying), 0);
    }
    {   // a retry that is not answered ends in the abort timeout, as before (no extra machinery)
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, 100);
        r.sink.release(r.now); r.pump(); r.accept_and_ready();
        feed(r, 14850, kSettleMs + 200);                                 // retry out, nobody answers
        feed(r, 14850, kAcceptMs + 100);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    }
}

static void skedb_declares_avs_and_pps() {
    // the SKEDB itself: 24 bytes, version 1, Sink Modes = AVS + VBUS powered + PPS, EPR fields zero (not EPR capable)
    const auto s = make_skedb();
    CHECK_EQ(s.size(), 24u);
    CHECK_EQ(int(s[0] | s[1] << 8), 0x0716);    // VID
    CHECK_EQ(int(s[2] | s[3] << 8), 0x5060);    // PID
    CHECK_EQ(int(s[4] | s[5] | s[6] | s[7]), 0);   // XID: none assigned
    CHECK_EQ(int(s[10]), 1);                    // SKEDB Version
    CHECK_EQ(int(s[17]), 0x23);                 // xx1xxxxx AVS, xxxxxx1x VBUS powered, xxxxxxx1 PPS
    CHECK_EQ(int(s[18]), 1);                    // SPR Min PDP, 0.5 W of the 5 V 100 mA mode rounded up
    CHECK_EQ(int(s[19]), 15);                   // SPR Operational PDP
    CHECK_EQ(int(s[20]), 33);                   // SPR Max PDP = 11 V * 3 A, the PPS word of Sink_Capabilities
    CHECK_EQ(int(s[18] <= s[19] && s[19] <= s[20]), 1);   // USB PD 6.5.16: min <= operational <= max
    CHECK_EQ(int(s[21] | s[22] | s[23]), 0);    // EPR PDPs: zero, the sink is not EPR capable
}

static void get_sink_cap_ext_is_answered_with_the_skedb_by_default() {
    // default: the SKEDB. The UGREEN X865 (hardware 2026-11-04) asks right after Get_Sink_Cap and re-announces its caps with
    // the 7th PDO (SPR AVS APDO) 17 ms after it; Not_Supported or silence leaves it at 6 PDOs.
    Rig r;
    CHECK_EQ(int(r.sink.sink_cap_ext_mode()), int(SinkCapExtMode::Skedb));
    r.ctl(kCtlGetSinkCapExt);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.sent.back().header, 0xF08F);
}

// Hardware 2026-12-24 (UGREEN 65W, 7 PDOs, no EPR bit): "pd request 9" sent EPR_Mode Enter, ended "timeout" and cost the contract.
// A level of an EPR list, or the list itself, is refused at once on a source whose PDO 1 does not say EPR capable.
static void epr_position_without_the_epr_bit_sends_nothing() {
    for (const std::uint8_t pos : {std::uint8_t(9), std::uint8_t(8), std::uint8_t(0)}) {
        Rig r;
        r.caps = make_caps();
        r.caps.pdos[0] = decode_pdo(0x0001912C);   // 5 V 3 A, bit 23 clear
        CHECK_EQ(int(r.sink.trigger({3, 0, 0}, r.now)), int(Err::Ok));
        r.pump(); r.accept_and_ready();
        const std::size_t sent = r.sent.size();
        CHECK_EQ(int(r.sink.trigger({pos, 0, 0}, r.now)), int(Err::BadPos));
        r.run(3000);
        CHECK_EQ(r.sent.size(), sent);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));   // the 15 V contract stands
        CHECK_EQ(int(r.sink.status().pos), 3);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
        r.caps.valid = false;                                          // no list at all: still "no source caps"
        CHECK_EQ(int(r.sink.trigger({pos, 0, 0}, r.now)), int(Err::NoCaps));
        r.caps.valid = true;
        r.caps.pdos[0] = decode_pdo(0x0081912C);                       // the bit set: EPR entry goes out as before
        CHECK_EQ(int(r.sink.trigger({pos, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.last_rdo() >> 24, kEprEnter);
    }
}

static void epr_keepalive_is_a_chunked_extended_control() {
    Rig r;
    r.caps = make_caps(true);           // pretend the engine decoded the whole EPR list
    // AVS 9 at 21.7 V (EPR PDO), the source is already in EPR mode
    r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
    CHECK_EQ(r.last_type(), kDataEprMode);   // not yet in EPR mode: enter first
    r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
    r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::EprWaitCaps));
    r.epr_caps_done();                        // the engine decoded the full list
    CHECK_EQ(r.last_type(), kDataEprRequest);
    CHECK_EQ(r.sent.back().len, 8);          // RDO + copy of the PDO
    const auto& d = r.sent.back().data;
    const std::uint32_t pdo_copy = d[4] | (d[5] << 8) | (d[6] << 16) | (std::uint32_t(d[7]) << 24);
    CHECK_EQ(pdo_copy, r.caps.pdos[8].raw);
    CHECK_EQ(r.last_rdo(), rdo_avs(9, 21700, 5000));
    r.accept_and_ready();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(r.sink.status().mv, 21700);
    // EPR keep-alive every 400 ms (Extended_Control type 3)
    const std::size_t n0 = r.sent.size();
    r.run(1000);
    CHECK_EQ(r.sent.size() >= n0 + 2 ? 1 : 0, 1);
    const TxMsg* ka = nullptr;
    for (const TxMsg& m : r.sent) if ((m.header & 0x1F) == kExtControl && ((m.header >> 15) & 1)) ka = &m;
    CHECK_EQ(ka != nullptr ? 1 : 0, 1);
    if (ka) {
        CHECK_EQ(ka->data[2], kEprKeepAlive); CHECK_EQ(ka->len, 4);
        // Extended header 0x8002: Chunked set, size 2. A source without "unchunked extended messages"
        // (the Baseus 140W) answers an unchunked one with Not_Supported and Hard Resets the EPR contract.
        CHECK_EQ(ka->data[0], 2); CHECK_EQ(ka->data[1], 0x80);
    }
    // AVS also needs the 5 s re-request
    r.run(5000);
    int requests = 0;
    for (const TxMsg& m : r.sent) if ((m.header & 0x1F) == kDataEprRequest) requests++;
    CHECK_EQ(requests >= 2 ? 1 : 0, 1);
}

static void skedb_answer_is_one_chunk() {
    // Skedb: Sink_Capabilities_Extended, one chunk: ext header 0x8018 (chunked, chunk 0, 24 bytes) + SKEDB + 2 pad
    Rig r;
    r.sink.set_sink_cap_ext_mode(SinkCapExtMode::Skedb);
    r.ctl(kCtlGetSinkCapExt);
    CHECK_EQ(r.sent.size(), 1u);
    const auto& m = r.sent.back();
    CHECK_EQ(m.header, 0xF08F);                 // extended, 7 objects, PD3.x, type 15 (Sink_Capabilities_Extended)
    CHECK_EQ(m.len, 28);
    CHECK_EQ(int(m.sop == Sop::Sop), 1);
    CHECK_EQ(int(m.data[0] | m.data[1] << 8), 0x8018);
    const auto s = make_skedb();
    for (unsigned i = 0; i < 24; i++) CHECK_EQ(int(m.data[2 + i]), int(s[i]));
    CHECK_EQ(int(m.data[26] | m.data[27]), 0);  // padding to the object boundary
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
    r.run(2000);
    CHECK_EQ(r.sent.size(), 1u);
}

static void caps_after_skedb_marks_a_reannounce() {
    // caps_after_skedb: a Source_Capabilities after our SKEDB (the UGREEN re-announce above), the PD Spec Check's evidence that an
    // R3.3 source no longer defers its SPR AVS APDO; a Hard Reset or a detach forgets it, Not_Supported never sets it.
    Rig r;
    const std::uint32_t w5 = (5000u / 50) << 10 | 300;
    r.data(kDataSourceCap, w5);
    CHECK_EQ(r.sink.caps_after_skedb(), false);
    r.ctl(kCtlGetSinkCapExt);
    CHECK_EQ(r.sink.caps_after_skedb(), false);   // the answer alone: no list after it yet
    r.data(kDataSourceCap, w5);
    CHECK_EQ(r.sink.caps_after_skedb(), true);
    r.sink.on_hard_reset_rx(r.now);
    CHECK_EQ(r.sink.caps_after_skedb(), false);
    r.data(kDataSourceCap, w5);
    CHECK_EQ(r.sink.caps_after_skedb(), false);
    r.ctl(kCtlGetSinkCapExt); r.data(kDataSourceCap, w5);
    CHECK_EQ(r.sink.caps_after_skedb(), true);
    r.sink.detach();
    CHECK_EQ(r.sink.caps_after_skedb(), false);
    Rig n;
    n.sink.set_sink_cap_ext_mode(SinkCapExtMode::NotSupported);
    n.ctl(kCtlGetSinkCapExt); n.data(kDataSourceCap, w5);
    CHECK_EQ(n.sink.caps_after_skedb(), false);
}

// A question of ours is out and the asked level's Request has not gone out: held back (by the question, or by SinkTxNG), or queued and
// not taken by the driver yet. What the charger answers then is the question's, and the Request follows. Once it is on the wire a
// Reject is the Request's, as ever.
static void an_answer_before_the_request_is_out_is_the_questions() {
    enum Ask { Epr, Pps, Caps, CapsExt };
    for (const int ask : {Epr, Pps, Caps, CapsExt})
        for (const bool queued : {false, true})
            for (const std::uint8_t no : {kCtlReject, kCtlWait, kCtlNotSupported}) {
                if (ask == Epr && queued) continue;   // send_request() holds a Request for as long as the EPR answer is out
                Rig r;
                SourceCaps info;
                r.sink.bind_epr_info(&info);
                r.caps.pdos[0] = decode_pdo(0x0081912C);
                r.sink.on_rp(kRpTxOk, r.now);
                r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
                const Err e = ask == Epr ? r.sink.request_epr_info(r.now) : ask == Pps ? r.sink.request_pps_status(r.now)
                            : ask == Caps ? r.sink.request_source_caps(r.now) : r.sink.request_source_cap_ext(r.now);
                CHECK_EQ(int(e), int(Err::Ok));
                r.pump();
                const std::size_t n0 = r.sent.size();
                if (!queued && ask != Epr) r.sink.on_rp(kRpTxNg, r.now);
                CHECK_EQ(int(r.sink.trigger({2, 0, 0}, r.now)), int(Err::Ok));
                if (!queued) r.pump();
                CHECK_EQ(r.sent.size(), n0);
                r.sink.on_message(Sop::Sop, make_header(no, 0, 2) | (1u << 8), {}, r.now);
                CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
                if (ask == Epr) CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Refused));
                if (ask == Pps) CHECK_EQ(int(r.sink.pps_answer().ask), int(PpsAsk::NotSupported));
                if (ask == CapsExt) CHECK_EQ(int(r.sink.status().sce_refusals), no == kCtlNotSupported ? 1 : 0);
                CHECK_EQ(int(r.sink.status().rejects_rx) + int(r.sink.status().waits_rx), 0);
                r.sink.on_rp(kRpTxOk, r.now);
                r.run(20);
                CHECK_EQ(r.sent.size(), n0 + 1);
                CHECK_EQ(r.last_type(), kDataRequest);
                r.accept_and_ready();
                CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
                CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
                CHECK_EQ(int(r.sink.status().pos), 2);
                CHECK_EQ(int(r.sink.request_source_caps(r.now)), int(Err::Ok));   // no question is left open
                CHECK_EQ(int(r.sink.status().hard_resets), 0);
            }
    for (const std::uint8_t no : {kCtlReject, kCtlNotSupported}) {   // an EPR entry waits behind the question as a Request does
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        CHECK_EQ(int(r.sink.trigger({8, 0, 0}, r.now)), int(Err::Ok));
        r.ctl(no);
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Refused));
        r.run(20);
        CHECK_EQ(r.last_type(), kDataEprMode);
    }
    Rig r;   // on the wire: unchanged
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.sink.request_pps_status(r.now); r.pump();
    r.sink.trigger({2, 0, 0}, r.now); r.pump();
    r.ctl(kCtlReject);
    CHECK_EQ(int(r.sink.status().result), int(SinkResult::Rejected));
    CHECK_EQ(int(r.sink.status().rejects_rx), 1);
}

// Our Request (EPR Request, EPR entry) is on the wire, and the source's VDM request comes in one drain with its answer: the reply to the
// VDM waits in the TX slot when the answer is read. The answer is the Request's all the same: the run ends as it does with no VDM.
static void a_vdm_reply_in_the_slot_does_not_hide_the_answer() {
    enum What { Request, EprRequest, EprEntry };
    for (const int what : {Request, EprRequest, EprEntry})
        for (const std::uint8_t answer : {kCtlAccept, kCtlReject, kCtlWait})
            for (const std::uint32_t vdm : {0u, 0xFF00A001u, 0xFF008002u, 0x27170201u}) {
                Rig r;
                r.caps = make_caps(true);
                r.sink.on_rp(kRpTxOk, r.now);
                r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
                CHECK_EQ(int(r.sink.trigger(what == Request ? Choice{2, 0, 0} : Choice{9, 21700, 5000}, r.now)), int(Err::Ok));
                r.pump();
                const auto ack = [&](std::uint8_t a) {
                    const std::uint8_t b[4] = {0, 0, 0, std::uint8_t(a)};
                    r.sink.on_message(Sop::Sop, make_header(kDataEprMode, 1, 2) | (1u << 8), b, r.now);
                };
                if (what == EprRequest) { ack(kEprAck); ack(kEprSucceeded); r.epr_caps_done(); }
                CHECK_EQ(int(r.last_type()), int(what == Request ? kDataRequest : what == EprRequest ? kDataEprRequest : kDataEprMode));
                const std::size_t n0 = r.sent.size();
                r.now += 3;
                if (vdm) {
                    std::uint8_t b[4];
                    k2::le::put32(b, vdm);
                    r.sink.on_message(Sop::Sop, make_header(kMsgVendorDefined, 1, 2) | (1u << 8), b, r.now);
                }
                const SinkStatus& st = r.sink.status();
                if (what == EprEntry) {   // answered with EPR_Mode; a Reject or Wait is no answer to it
                    if (answer == kCtlAccept) { ack(kEprAck); ack(kEprSucceeded); }
                    else r.sink.on_message(Sop::Sop, make_header(answer, 0, 2) | (1u << 8), {}, r.now);
                    CHECK_EQ(int(st.state), int(answer == kCtlAccept ? SinkState::EprWaitCaps : SinkState::EprEntering));
                    CHECK_EQ(int(st.rejects_rx), answer == kCtlReject ? 1 : 0);
                    r.pump();
                    CHECK_EQ(int(st.hard_resets), 0);
                    continue;
                }
                r.sink.on_message(Sop::Sop, make_header(answer, 0, 2) | (1u << 8), {}, r.now);
                CHECK_EQ(int(st.state), int(answer == kCtlAccept ? SinkState::Transition : answer == kCtlReject ? SinkState::Ready : SinkState::Requesting));
                CHECK_EQ(int(st.rejects_rx), answer == kCtlReject ? 1 : 0);
                CHECK_EQ(int(st.waits_rx), answer == kCtlWait ? 1 : 0);
                r.pump();
                CHECK_EQ(r.sent.size() > n0, vdm != 0);           // the VDM is answered too
                if (answer == kCtlAccept) r.ctl(kCtlPsRdy);
                for (int ms = 0; ms < 3000; ms += 10) {           // a Request that follows the Wait is taken
                    const std::size_t n = r.sent.size();
                    r.run(10);
                    if (r.sent.size() > n && (r.last_type() == kDataRequest || r.last_type() == kDataEprRequest)) r.accept_and_ready();
                }
                CHECK_EQ(int(st.state), int(SinkState::Ready));
                CHECK_EQ(int(st.result), int(answer == kCtlReject ? SinkResult::Rejected : SinkResult::Ok));
                CHECK_EQ(int(st.hard_resets), 0);
            }
}

// One TX slot for what the K2 starts, one for its answers: neither replaces the other, and the answer goes first (it is ~2 ms of wire,
// the Request has 24 ms after the caps, and an answer behind the Request would land in the source's power transition).
static constexpr std::uint32_t kAskVdms[] = {0xFF00A001u, 0xFF008002u, 0x27170201u};
static void put_msg(Rig& r, std::uint8_t type, std::vector<std::uint32_t> w) {   // received, nothing sent yet
    std::uint8_t b[28] = {};
    for (std::size_t i = 0; i < w.size(); i++) k2::le::put32(&b[4 * i], w[i]);
    r.sink.on_message(Sop::Sop, make_header(type, std::uint8_t(w.size()), 2) | (1u << 8), {b, 4 * w.size()}, r.now);
}
static bool is_type(const TxMsg& m, std::uint8_t type, bool data) {
    return !m.hard_reset && !(m.header >> 15) && (m.header & 0x1F) == type && (((m.header >> 12) & 7) != 0) == data;
}
static bool sent_is(const Rig& r, std::size_t i, std::uint8_t type, bool data) { return i < r.sent.size() && is_type(r.sent[i], type, data); }
static unsigned count_type(const Rig& r, std::size_t from, std::uint8_t type) {
    unsigned n = 0;
    for (std::size_t i = from; i < r.sent.size(); i++) n += is_type(r.sent[i], type, true);
    return n;
}
// Runs the link on, every Request accepted, and expects it Ready with no Hard Reset.
static void settle(Rig& r, std::uint32_t ms = 4000) {
    for (std::uint32_t t = 0; t < ms; t += 10) {
        const std::size_t n = r.sent.size();
        r.run(10);
        if (r.sent.size() > n && (is_type(r.sent.back(), kDataRequest, true) || is_type(r.sent.back(), kDataEprRequest, true))) r.accept_and_ready();
    }
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().hard_resets), 0);
}
static void enter_epr(Rig& r) {
    r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
    r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
    r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
    r.epr_caps_done();
    r.accept_and_ready();
}

static void a_vdm_beside_the_caps_costs_no_request() {
    for (const std::uint32_t vdm : kAskVdms)
        for (const bool vdm_first : {true, false})
            for (const bool held : {false, true}) {   // the attach's first caps; a re-announce under a held 9 V
                Rig r;
                if (held) { r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready(); }
                const std::size_t n0 = r.sent.size();
                if (vdm_first) put_msg(r, kMsgVendorDefined, {vdm});
                put_msg(r, kDataSourceCap, {0x0001912Cu});
                if (!held) CHECK_EQ(int(r.sink.answer_5v(0, r.now)), int(Err::Ok));
                if (!vdm_first) put_msg(r, kMsgVendorDefined, {vdm});
                r.pump();
                CHECK_EQ(r.sent.size() - n0, 2u);
                CHECK_EQ(sent_is(r, n0, kMsgVendorDefined, true), true);
                CHECK_EQ(sent_is(r, r.sent.size() - 1, kDataRequest, true), true);
                r.accept_and_ready();
                settle(r);
                CHECK_EQ(int(r.sink.status().pos), held ? 2 : 1);
                CHECK_EQ(count_type(r, n0, kDataRequest), 1u);
            }
}

// Only the Request that answers a list goes on at once behind another answer (caps_request_in_slot); a wish, a release and a repeat wait.
static void only_the_answer_to_a_list_is_marked() {
    Rig r;
    r.caps = make_caps(true);
    r.sink.on_rp(kRpTxOk, r.now);
    CHECK_EQ(int(r.sink.answer_5v(0, r.now)), int(Err::Ok));
    CHECK_EQ(r.sink.caps_request_in_slot(), true);
    r.pump();
    CHECK_EQ(r.sink.caps_request_in_slot(), false);
    r.accept_and_ready();
    r.sink.trigger({2, 0, 0}, r.now);
    CHECK_EQ(r.sink.caps_request_in_slot(), false);
    put_msg(r, kDataSourceCap, {0x0001912Cu});           // the wish now answers this list
    CHECK_EQ(r.sink.caps_request_in_slot(), true);
    TxMsg m;
    r.sink.take_tx(m);
    r.sink.on_tx_result(false, r.now);                    // no GoodCRC: the repeat waits its 50 ms
    r.now += 60;
    r.sink.tick(r.now);
    CHECK_EQ(r.sink.caps_request_in_slot(), false);
    r.pump(); r.accept_and_ready();
    r.sink.release(r.now);
    CHECK_EQ(r.sink.caps_request_in_slot(), false);
    r.pump(); r.accept_and_ready();
    put_msg(r, kDataSourceCap, {0x0001912Cu});           // nobody holds a level: the list is answered all the same
    CHECK_EQ(r.sink.caps_request_in_slot(), true);
    r.pump(); r.accept_and_ready();
    enter_epr(r);
    r.sink.trigger({1, 0, 0}, r.now);
    CHECK_EQ(r.sink.caps_request_in_slot(), false);
    r.pump(); r.accept_and_ready();
    std::uint8_t list[28] = {};
    k2::le::put16(list, std::uint16_t((1u << 15) | 24));
    r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), list, r.now);
    CHECK_EQ(r.sink.caps_request_in_slot(), true);
}

static void a_vdm_beside_our_own_request_costs_neither() {
    enum What { Request, EprRequest, EprEntry };
    for (const int what : {Request, EprRequest, EprEntry})
        for (const std::uint32_t vdm : kAskVdms)
            for (const bool vdm_first : {true, false}) {
                Rig r;
                r.caps = make_caps(true);
                r.sink.on_rp(kRpTxOk, r.now);
                r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
                if (what == EprRequest) enter_epr(r);
                const std::uint8_t type = what == Request ? kDataRequest : what == EprRequest ? kDataEprRequest : kDataEprMode;
                const std::size_t n0 = r.sent.size();
                if (vdm_first) put_msg(r, kMsgVendorDefined, {vdm});
                CHECK_EQ(int(r.sink.trigger(what == Request ? Choice{2, 0, 0} : what == EprRequest ? Choice{1, 0, 0} : Choice{9, 21700, 5000}, r.now)), int(Err::Ok));
                if (!vdm_first) put_msg(r, kMsgVendorDefined, {vdm});
                r.pump();
                CHECK_EQ(sent_is(r, n0, kMsgVendorDefined, true), true);
                for (int i = 0; i < 400 && count_type(r, n0, type) == 0; i++) r.run(10);   // behind a VDM of 0x2717 it waits for the chain
                CHECK_EQ(count_type(r, n0, type), 1u);
                if (!vdm_first) CHECK_EQ(sent_is(r, n0 + 1, type, true), true);
                CHECK_EQ(int(r.sink.status().hard_resets), 0);
                if (what == EprEntry) continue;
                r.accept_and_ready();
                settle(r, 1000);
                CHECK_EQ(int(r.sink.status().pos), what == Request ? 2 : 1);
            }
}

// PS_RDY with our Request on the wire and no Accept read. The MessageID tells whose it is: one message of the source's is missing right
// before it, the Accept (the RX FIFO lost it). With none missing it ends an older Request, and the Accept timer runs on.
static void a_ps_rdy_after_a_lost_accept_makes_the_contract() {
    const auto put = [](Rig& r, std::uint8_t type, unsigned id, bool list = false) {
        const std::uint8_t b[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(type, list, 2) | (1u << 8) | (id << 9), std::span<const std::uint8_t>(b, list ? 4 : 0), r.now);
    };
    enum What { Lost, Older, Unsent, Repeat, Rejected, WaitFor, NoId };
    for (const int what : {Lost, Older, Unsent, Repeat, Rejected, WaitFor, NoId})
        for (const unsigned id : {0u, 5u, 6u, 7u}) {
            Rig r;
            r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
            if (what != NoId) put(r, kDataSourceCap, id, true);          // answered with the Request under test
            else { r.sink.soft_reset(r.now); r.pump(); r.sink.answer_5v(0, r.now); }
            CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
            if (what == Repeat) { TxMsg m; r.sink.take_tx(m); r.sink.on_tx_result(false, r.now); }   // only our copy of its GoodCRC was lost
            else if (what != Unsent) r.pump();
            unsigned next = id + (what == Older ? 1 : 2);
            if (what == Rejected) { put(r, kCtlReject, (id + 1) & 7); next = id + 3; }
            if (what == WaitFor) { put(r, kCtlWait, (id + 1) & 7); next = id + 3; }
            const std::size_t n0 = r.sent.size();
            put(r, kCtlPsRdy, next & 7);
            const bool taken = what == Lost || what == Repeat;
            CHECK_EQ(int(r.sink.status().state), int(taken || what == Rejected ? SinkState::Ready : SinkState::Requesting));
            if (what == Rejected || taken) CHECK_EQ(int(r.sink.status().result), int(taken ? SinkResult::Ok : SinkResult::Rejected));
            if (taken) {                                                   // the Accept has no time: no latency counts from this PS_RDY
                CHECK_EQ(r.sink.status().accept_at, 0u);
                CHECK_EQ(r.sink.status().accept_us, 0u);
                CHECK_EQ(r.sink.status().ps_rdy_at, r.now);
            }
            r.run(100);
            if (taken) CHECK_EQ(r.sent.size(), n0);                        // and no repeat of the Request follows
            r.run(400);
            if (taken) CHECK_EQ(int(r.sink.status().hard_resets), 0);
            if (what == Older) CHECK_EQ(int(r.sink.status().hard_resets), 1);
        }
    Rig r;                                                               // a release's Request the same way
    r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    put(r, kCtlGetSinkCap, 3); r.pump();
    r.sink.release(r.now); r.pump();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    put(r, kCtlPsRdy, 5); r.pump();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    CHECK_EQ(int(r.sink.status().pos), 1);
}

static void nothing_replaces_an_unsent_reset() {
    for (const bool hard : {true, false})
        for (const std::uint32_t vdm : kAskVdms) {
            Rig r;
            r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
            const std::size_t n0 = r.sent.size();
            if (hard) r.sink.hard_reset(r.now);
            else r.sink.soft_reset(r.now);
            put_msg(r, kMsgVendorDefined, {vdm});
            put_msg(r, kDataSourceCap, {0x0001912Cu});
            put_msg(r, kCtlDrSwap, {});
            CHECK_EQ(int(r.sink.answer_5v(0, r.now)), int(Err::Busy));
            r.pump();
            CHECK_EQ(r.sent.size() - n0, 1u);          // what came before the reset is void: no answer follows it
            CHECK_EQ(r.sent[n0].hard_reset, hard);
            if (!hard) CHECK_EQ(sent_is(r, n0, kCtlSoftReset, false), true);
            CHECK_EQ(int(r.sink.answer_5v(0, r.now)), int(Err::Ok));   // the list after it is answered
        }
    {   // the source's Soft_Reset: our Request for the old state is void, the Accept goes before the answer to the new caps
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now);
        put_msg(r, kCtlSoftReset, {});
        put_msg(r, kDataSourceCap, {0x0001912Cu});
        CHECK_EQ(int(r.sink.answer_5v(0, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(sent_is(r, 0, kCtlAccept, false), true);
        CHECK_EQ(r.sent[0].restart_id, true);
        CHECK_EQ(sent_is(r, 1, kDataRequest, true), true);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
    }
}

// The Request got no GoodCRC and goes again 50 ms later; the answer sent meanwhile is not what goes again, nor does its GoodCRC make
// the repeated Request a new one (its Accept counts even before the repeat is out).
static void an_answer_between_the_tries_keeps_the_retransmission() {
    for (const std::uint32_t vdm : kAskVdms)
        for (const bool late : {false, true}) {   // the VDM in the pause, or beside the repeat
            Rig r;
            r.sink.trigger({2, 0, 0}, r.now);
            TxMsg m;
            CHECK_EQ(r.sink.take_tx(m), true);
            const auto first = m;
            r.sink.on_tx_result(false, r.now);
            r.now += late ? 50 : 10;
            if (late) r.sink.tick(r.now);
            put_msg(r, kMsgVendorDefined, {vdm});
            r.pump();
            CHECK_EQ(sent_is(r, 0, kMsgVendorDefined, true), true);
            if (!late) { r.now += 50; r.sink.tick(r.now); r.pump(); }
            CHECK_EQ(r.sent.size(), 2u);
            CHECK_EQ(r.sent.back().header, first.header);
            CHECK_EQ(r.sent.back().data == first.data, true);
            r.accept_and_ready();
            CHECK_EQ(int(r.sink.status().pos), 2);
        }
    Rig r;
    r.sink.trigger({2, 0, 0}, r.now);
    TxMsg m;
    r.sink.take_tx(m);
    r.sink.on_tx_result(false, r.now);
    put_msg(r, kMsgVendorDefined, {kAskVdms[0]});
    r.pump();                                          // GoodCRC'd
    r.now += 50;
    r.sink.tick(r.now);                                // the repeat is queued, not sent
    put_msg(r, kCtlAccept, {});                        // the first try had arrived after all
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
    CHECK_EQ(r.sink.take_tx(m), false);
}

// The charger heard the Request and only its GoodCRC was lost: its answer cancels the repeat, still waiting or queued. A repeat after the
// Accept would be a second Request in the power transition.
static void an_answer_cancels_the_repeat() {
    for (const std::uint8_t answer : {kCtlAccept, kCtlReject, kCtlWait})
        for (const bool releasing : {false, true})
            for (const std::uint32_t vdm : {0u, 0xFF00A001u})
                for (const bool queued : {false, true}) {
                    if (releasing && answer != kCtlAccept) continue;   // a refused release ends in our Hard Reset
                    Rig r;
                    r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
                    if (releasing) r.sink.release(r.now);
                    else r.sink.trigger({3, 0, 0}, r.now);
                    TxMsg m;
                    CHECK_EQ(r.sink.take_tx(m), true);
                    r.sink.on_tx_result(false, r.now);
                    const std::size_t n0 = r.sent.size();
                    if (vdm) { put_msg(r, kMsgVendorDefined, {vdm}); r.pump(); }
                    r.now += queued ? 50 : 10;
                    if (queued) r.sink.tick(r.now);
                    put_msg(r, answer, {});
                    r.pump();
                    for (int i = 0; i < 7; i++) { r.now += 10; r.sink.tick(r.now); r.pump(); }
                    CHECK_EQ(count_type(r, n0, kDataRequest), 0u);
                    if (answer == kCtlAccept) r.ctl(kCtlPsRdy);
                    settle(r, 1000);
                    CHECK_EQ(int(r.sink.status().pos), releasing ? 1 : answer == kCtlReject ? 2 : 3);
                }
    {   // the EPR entry: its Enter Acknowledged
        Rig r;
        r.caps = make_caps(true);
        r.sink.on_rp(kRpTxOk, r.now);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.trigger({9, 21700, 5000}, r.now);
        TxMsg m;
        CHECK_EQ(r.sink.take_tx(m), true);
        r.sink.on_tx_result(false, r.now);
        const std::size_t n0 = r.sent.size();
        put_msg(r, kDataEprMode, {std::uint32_t(kEprAck) << 24});
        r.run(100);
        CHECK_EQ(r.sent.size(), n0);
    }
}

// The Accept timer runs from the Request on the wire, not from its queueing: a stall before the send costs no Hard Reset.
static void the_accept_timer_starts_with_the_send() {
    for (const bool releasing : {false, true}) {
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        if (releasing) r.sink.release(r.now);
        else r.sink.trigger({3, 0, 0}, r.now);
        r.now += kAcceptMs + 10;
        r.sink.tick(r.now);
        r.pump();
        for (std::uint32_t ms = 1; ms < kAcceptMs; ms++) { r.now++; r.sink.tick(r.now); }
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        r.now++;
        r.sink.tick(r.now);
        CHECK_EQ(int(r.sink.status().hard_resets), 1);   // no Accept came
    }
    Rig r;                                               // the EPR entry too
    r.caps = make_caps(true);
    r.sink.on_rp(kRpTxOk, r.now);
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.sink.trigger({9, 21700, 5000}, r.now);
    r.now += 3000;
    r.sink.tick(r.now);
    r.pump();
    CHECK_EQ(is_type(r.sent.back(), kDataEprMode, true), true);
    r.now++;
    r.sink.tick(r.now);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::EprEntering));
}

// The Accept to the source's Soft_Reset goes first and is never replaced: what follows it in the same drain is answered after it or not at all.
static void nothing_replaces_the_accept_of_a_soft_reset() {
    for (const int next : {0, 1, 2, 3}) {
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        put_msg(r, kCtlSoftReset, {});
        if (next == 0) put_msg(r, kMsgVendorDefined, {0xFF00A001u});
        else put_msg(r, next == 1 ? kCtlDrSwap : next == 2 ? kCtlGetSinkCap : kCtlGetSinkCapExt, {});
        r.pump();
        CHECK_EQ(sent_is(r, n0, kCtlAccept, false), true);
        CHECK_EQ(r.sent.size() > n0 && r.sent[n0].restart_id, true);
    }
}

// The end of the 0x2717 chain asks for the new list; with our Request still queued it waits until that is through.
static void the_chains_get_source_cap_waits_behind_a_request() {
    Rig r;
    r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.data(kMsgVendorDefined, 0x27170201u);
    const std::size_t n0 = r.sent.size();
    put_msg(r, kDataSourceCap, {0x0001912Cu});
    put_msg(r, kMsgVendorDefined, {0x27170208u, 1u});
    r.pump();
    CHECK_EQ(r.sent.size() - n0, 1u);
    CHECK_EQ(sent_is(r, r.sent.size() - 1, kDataRequest, true), true);
    r.accept_and_ready();
    r.run(1000);
    CHECK_EQ(r.sent.size() - n0, 2u);
    CHECK_EQ(sent_is(r, r.sent.size() - 1, kCtlGetSourceCap, false), true);
    CHECK_EQ(int(r.sink.status().hard_resets), 0);
}

// EPR: a new list in chunks beside our unsent EPR_Request, or its repeat. The Request was for the old list and would cut into the
// chunks: the chunk request goes alone and the last chunk is answered with one fresh Request.
static void a_chunked_list_supersedes_the_unsent_epr_request() {
    for (const bool repeat : {false, true}) {
        Rig r;
        r.caps = make_caps(true);
        r.sink.on_rp(kRpTxOk, r.now);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        enter_epr(r);
        CHECK_EQ(int(r.sink.trigger({1, 0, 0}, r.now)), int(Err::Ok));
        if (repeat) { TxMsg m; r.sink.take_tx(m); r.sink.on_tx_result(false, r.now); }
        const std::size_t n0 = r.sent.size();
        std::uint8_t chunk[28] = {};
        k2::le::put16(chunk, std::uint16_t((1u << 15) | 40));
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        r.run(100);
        CHECK_EQ(r.sent.size() - n0, 1u);
        CHECK_EQ(r.sent.back().header >> 15, 1);
        k2::le::put16(chunk, std::uint16_t((1u << 15) | (1u << 11) | 40));
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 4, 2, true) | (1u << 8), std::span<const std::uint8_t>(chunk, 16), r.now);
        r.pump();
        CHECK_EQ(r.sent.size() - n0, 2u);
        CHECK_EQ(sent_is(r, r.sent.size() - 1, kDataEprRequest, true), true);
        r.accept_and_ready();
        settle(r, 300);
    }
}

// A sink-initiated Request (or a release) asked while our informational EPR_Get_Source_Cap is answered waits for the whole list:
// queued at once, the next chunk request overwrote it in the one TX slot and the Accept timer ended in our Hard Reset
// (Baseus 140W, `pd attach` 2 s after a wake, soak 2026-12-19). Answers to caps never wait (CHARGER_QUIRKS row 1).
static void sink_request_waits_for_our_epr_info_list() {
    {
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        CHECK_EQ(int(r.sink.trigger({2, 0, 0}, r.now)), int(Err::Ok));   // no pump: the driver has not taken it yet
        info = make_caps(true); info.epr_partial = true;
        std::uint8_t chunk[28] = {};
        const std::uint16_t eh = 40 | (1u << 15);
        chunk[0] = eh & 0xFF; chunk[1] = eh >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n0 + 1);                        // the chunk request only: no Request between the chunks
        CHECK_EQ(int(r.sent.back().header & 0x1F), int(kExtEprSourceCaps));
        info.epr_partial = false;
        const std::uint16_t eh1 = 40 | (1u << 11) | (1u << 15);
        chunk[0] = eh1 & 0xFF; chunk[1] = eh1 >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 5, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Got));
        r.run(20);
        CHECK_EQ(r.sent.size(), n0 + 2);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 2);
        r.accept_and_ready();
        r.run(kAcceptMs + 200);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        for (const TxMsg& m : r.sent) CHECK_EQ(int(m.hard_reset), 0);
    }
    {   // a silent source: the deferred Request goes out when the info wait ends, no Hard Reset
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        r.sink.trigger({2, 0, 0}, r.now); r.pump();
        CHECK_EQ(r.sent.size(), n0);
        r.run(kEprInfoMs + 20);
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Timeout));
        CHECK_EQ(r.last_type(), kDataRequest);
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    {   // a release from 9 V in the same window: one Request for PDO 1 after the list, no Hard Reset
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        r.sink.release(r.now);                                   // no pump
        info = make_caps(true); info.epr_partial = true;
        std::uint8_t chunk[28] = {};
        const std::uint16_t eh = 40 | (1u << 15);
        chunk[0] = eh & 0xFF; chunk[1] = eh >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n0 + 1);                        // the chunk request only
        info.epr_partial = false;
        const std::uint16_t eh1 = 40 | (1u << 11) | (1u << 15);
        chunk[0] = eh1 & 0xFF; chunk[1] = eh1 >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 5, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        r.run(20);
        std::size_t requests = 0;
        for (std::size_t i = n0; i < r.sent.size(); i++) requests += (r.sent[i].header & 0x1F) == kDataRequest;
        CHECK_EQ(requests, 1u);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
        r.accept_and_ready();
        r.run(kAcceptMs + 200);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        for (const TxMsg& m : r.sent) CHECK_EQ(int(m.hard_reset), 0);
    }
    {   // guard: the answer to a re-announced list is never held back by the info wait (tSenderResponse runs)
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        r.data(kDataSourceCap, 0x0081912C);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), kDataRequest);
    }
}

// Anker 2-way splitter, 2026-12-22: the list fell to 5 V 1.5 A when a second sink joined and went back to 3 A when it left;
// the driver's own hold kept asking 1.5 A. It asks what it wished (0 = the offer's max) on every new list.
static void the_drivers_own_hold_follows_the_offer_back_up() {
    const std::uint32_t lo5 = 0x00019096, hi5 = 0x0001912C;   // 5 V 1.5 A / 3 A
    auto list = [](Rig& r, std::uint32_t five) { r.caps.pdos[0] = decode_pdo(five); r.data(0x01, five); };
    {   // auto hold (answer_5v)
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        list(r, lo5);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 1500, 1500, false));
        r.accept_and_ready();
        list(r, hi5);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
    }
    {   // the self-powered hold keeps its own modest current
        Rig r;
        CHECK_EQ(r.sink.answer_5v(1000, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        list(r, lo5); r.accept_and_ready();
        list(r, hi5);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 1000, 1000, false));
    }
    {   // a released contract (nobody holds it)
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        r.sink.release(r.now);
        list(r, lo5); r.accept_and_ready();
        list(r, hi5);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
    }
    {   // a user's hold keeps the current that was asked
        Rig r;
        CHECK_EQ(r.sink.trigger({1, 0, 500}, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        list(r, lo5); r.accept_and_ready();
        list(r, hi5);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 500, 500, false));
    }
}

static void variable_and_battery_pdo_plan_and_decode() {
    SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    c.num_pdos = 3;
    c.pdos[0] = decode_pdo(0x0001912Cu);                                           // Fixed 5 V 3 A
    c.pdos[1] = decode_pdo(0x80000000u | (300u << 20) | (180u << 10) | 300u);      // Variable 9-15 V 3 A
    c.pdos[2] = decode_pdo(0x40000000u | (300u << 20) | (100u << 10) | 120u);      // Battery 5-15 V 30 W

    const Plan pv = plan_request(c, {2, 0, 2000}, 20000, false);
    CHECK_EQ(int(pv.err), int(Err::Ok));
    CHECK_EQ(int(pv.mv), 15000);
    CHECK_EQ(int(pv.ma), 2000);
    const Rdo rv = decode_rdo(pv.rdo, &c.pdos[1]);
    CHECK_EQ(int(rv.pos), 2);
    CHECK_EQ(int(rv.kind), int(PdoType::Variable));
    CHECK_EQ(int(rv.op_ma), 2000);
    CHECK_EQ(int(rv.max_ma), 2000);
    CHECK_EQ(int(plan_request(c, {2, 0, 2000}, 12000, false).err), int(Err::OverCap));

    const Plan pb = plan_request(c, {3, 0, 0}, 20000, false);
    CHECK_EQ(int(pb.err), int(Err::Ok));
    CHECK_EQ(int(pb.mv), 15000);
    CHECK_EQ(int(pb.ma), 2000);
    const Rdo rb = decode_rdo(pb.rdo, &c.pdos[2]);
    CHECK_EQ(int(rb.pos), 3);
    CHECK_EQ(int(rb.kind), int(PdoType::Battery));
    CHECK_EQ(rb.op_mw, 30000u);
    CHECK_EQ(rb.max_mw, 30000u);
    CHECK_EQ(int(plan_request(c, {3, 0, 0}, 12000, false).err), int(Err::OverCap));

    // A held range offer is found again by its top: a re-announced, taller range is another offer (its voltage is the source's choice).
    CHECK_EQ(int(lookup_held(c, 15000, 2000, PdoType::Variable).pos), 2);
    SourceCaps taller = c;
    taller.pdos[1] = decode_pdo(0x80000000u | (400u << 20) | (180u << 10) | 300u);   // Variable 9-20 V 3 A
    taller.pdos[2] = decode_pdo(0x40000000u | (400u << 20) | (100u << 10) | 120u);   // Battery 5-20 V 30 W
    CHECK_EQ(int(lookup_held(taller, 15000, 2000, PdoType::Variable).pos), 0);
    CHECK_EQ(int(lookup_held(taller, 15000, 2000, PdoType::Battery).pos), 0);
}

static void qc_svid_latches_and_clears() {
    Rig r;
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    CHECK_EQ(r.sink.status().qc_svid, false);
    const std::uint32_t words[2] = {0xFF008042u, 0x05C60000u};
    std::uint8_t b[8];
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 4; ++j) b[i * 4 + j] = std::uint8_t(words[i] >> (8 * j));
    r.sink.on_message(Sop::Sop, make_header(kMsgVendorDefined, 2, 2) | (1u << 8), b, r.now);
    CHECK_EQ(r.sink.status().qc_svid, true);
    r.sink.on_hard_reset_rx(r.now);
    CHECK_EQ(r.sink.status().qc_svid, false);
}

// An Alert of the source's: one Get_Status, at most one a second.
static unsigned status_asks(const Rig& r) {
    unsigned n = 0;
    for (const TxMsg& m : r.sent) n += m.header == make_header(kCtlGetStatus, 0, 2);
    return n;
}
static void held_9v(Rig& r) { r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready(); }
static void alert(Rig& r) { r.data(kDataAlert, 0x10000000u); }   // operating condition change

static void an_alert_asks_one_get_status() {
    Rig r;
    SourceReadout read;
    r.sink.bind_readout(&read);
    held_9v(r);
    read.len[kAskStatus] = 7;   // the Status of the attach: the new answer replaces it
    alert(r);
    r.run(20);
    CHECK_EQ(status_asks(r), 1u);
    CHECK_EQ(int(read.len[kAskStatus]), 0);
    CHECK_EQ(int(read.ask[kAskStatus]), int(Asked::NoAnswer));
    r.run(3000);
    CHECK_EQ(status_asks(r), 1u);
}

static void repeated_alerts_ask_once_a_second() {
    Rig r;
    held_9v(r);
    for (int i = 0; i < 5; i++) { alert(r); r.run(50); }
    CHECK_EQ(status_asks(r), 1u);
    r.run(1000);
    CHECK_EQ(status_asks(r), 2u);   // the four that came inside the second share one
    r.run(3000);
    CHECK_EQ(status_asks(r), 2u);
}

static void an_alert_during_a_request_waits() {
    Rig r;
    held_9v(r);
    r.sink.trigger({3, 0, 0}, r.now); r.pump();
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
    alert(r);
    r.run(20);
    CHECK_EQ(status_asks(r), 0u);
    r.ctl(kCtlAccept);
    r.run(20);
    CHECK_EQ(status_asks(r), 0u);
    r.ctl(kCtlPsRdy);
    r.run(20);
    CHECK_EQ(status_asks(r), 1u);
}

static void alerts_that_send_nothing() {
    {   // inline: another sink's line
        Rig r;
        held_9v(r);
        r.sink.set_answers_sop(false);
        alert(r);
        r.run(2000);
        CHECK_EQ(status_asks(r), 0u);
    }
    {   // PD 2.0 has no Alert or Get_Status
        Rig r;
        r.caps.spec_rev = 1;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        alert(r);
        r.run(2000);
        for (const TxMsg& m : r.sent) CHECK_EQ((m.header & 0x1F) == kCtlGetStatus && !((m.header >> 12) & 7), false);
    }
    {   // no contract
        Rig r;
        alert(r);
        r.run(20);
        held_9v(r);
        r.run(2000);
        CHECK_EQ(status_asks(r), 0u);
    }
    {   // a run owns the link: dropped, not kept for later
        Rig r;
        held_9v(r);
        r.sink.set_alert_ask(Sink::AlertAsk::Drop);
        alert(r);
        r.run(20);
        r.sink.set_alert_ask(Sink::AlertAsk::Ask);
        r.run(2000);
        CHECK_EQ(status_asks(r), 0u);
    }
    {   // another sequence has the line: it waits
        Rig r;
        held_9v(r);
        r.sink.set_alert_ask(Sink::AlertAsk::Wait);
        alert(r);
        r.run(500);
        CHECK_EQ(status_asks(r), 0u);
        r.sink.set_alert_ask(Sink::AlertAsk::Ask);
        r.run(20);
        CHECK_EQ(status_asks(r), 1u);
    }
}

static void a_refused_or_silent_alert_status_is_recorded() {
    Rig r;
    SourceReadout read;
    r.sink.bind_readout(&read);
    held_9v(r);
    alert(r);
    r.run(20);
    r.ctl(kCtlNotSupported);
    CHECK_EQ(int(read.ask[kAskStatus]), int(Asked::NotSupported));
    r.run(1100);
    alert(r);
    r.run(500);   // silence
    CHECK_EQ(int(read.ask[kAskStatus]), int(Asked::NoAnswer));
    r.ctl(kCtlNotSupported);   // too late to be this question's
    CHECK_EQ(int(read.ask[kAskStatus]), int(Asked::NoAnswer));
}

static void soft_reset_stamps_tx_and_accept_us() {
    Rig r;
    r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
    r.sink.soft_reset(r.now);
    TxMsg m;
    CHECK_COND(r.sink.take_tx(m));
    CHECK_EQ(m.header & 0x1F, kCtlSoftReset);
    r.sink.set_stamp_us(12340);
    r.sink.on_tx_result(true, r.now);
    CHECK_EQ(r.sink.status().sr_tx_us, 12341u);
    CHECK_EQ(r.sink.status().sr_accept_us, 0u);
    r.sink.set_stamp_us(15670);
    r.ctl(kCtlAccept);
    CHECK_EQ(r.sink.status().sr_accept_us, 15671u);
}

int main() {
    for (uint8_t wire : {1, 2, 3}) {
        Rig r;
        const std::uint8_t data[4] = {0x2C, 0x91, 0x01, 0};
        decode_source_caps(r.caps, make_header(1, 1, wire) | (1u << 8), data, 1);
        CHECK_EQ(r.caps.spec_rev, wire);
        CHECK_EQ(r.sink.trigger({1, 5000, 1000}, r.now), Err::Ok);
        r.pump();
        CHECK_EQ((r.sent.back().header >> 6) & 3, wire >= 2 ? 2 : 1);
    }
    {
        SourceCaps c = make_caps();
        c.pdos[1] = decode_pdo(0xE0000000 | (50u << 10) | 200);
        for (unsigned mv : {9000u, 15000u, 15100u, 20000u}) {
            const auto p = plan_request(c, {2, std::uint16_t(mv), 1000}, 36000, false);
            CHECK_EQ(p.err, Err::Ok); CHECK_EQ(p.ma, mv <= 15000 ? 500 : 1000);
            CHECK_EQ(p.rdo, rdo_avs(2, mv, p.ma, false));
        }
    }
    // ---- builders ----
    CHECK_EQ(make_header(kDataRequest, 1, 2), 0x1082);
    CHECK_EQ(with_msg_id(0x1082, 5), 0x1A82);
    CHECK_EQ(with_msg_id(0x1A82, 0), 0x1082);
    // Fixed 9 V PDO 2, 3 A: pos 2 << 28, op 300 << 10, max 300, no USB suspend, USB comm capable (bits 24, 25)
    CHECK_EQ(rdo_fixed(2, 3000, 3000, false), (2u << 28) | (3u << 24) | (300u << 10) | 300u);
    CHECK_EQ(rdo_fixed(2, 3000, 3000, true), (2u << 28) | (3u << 24) | (1u << 22) | (300u << 10) | 300u);
    // PPS 9.1 V (455 * 20 mV) at 2 A (40 * 50 mA), position 5
    CHECK_EQ(rdo_pps(5, 9100, 2000, false), (5u << 28) | (3u << 24) | (455u << 9) | 40u);
    // AVS 21.7 V rounds down to 21.7 -> 217 * 4 units of 25 mV; 21.75 V rounds to 21.7 V
    CHECK_EQ(rdo_avs(9, 21700, 5000), (9u << 28) | (3u << 24) | (1u << 22) | ((217u * 4) << 9) | 100u);
    CHECK_EQ(rdo_avs(9, 21750, 5000), rdo_avs(9, 21700, 5000));
    CHECK_EQ(int(request_cap_mv(36000, 36000)), 36000);
    CHECK_EQ(int(request_cap_mv(48000, 85000)), 48000);
    CHECK_EQ(int(request_cap_mv(0, 36000)), 5000);   // unknown chip: 5 V
    CHECK_EQ(int(request_cap_mv(36000, 0)), 5000);

    // ---- a level is allowed when its nominal voltage is at or under the monitor ceiling (36 V runs on a 36 V monitor, 48 V does not) ----
    {
        SourceCaps c = make_caps();
        c.num_pdos = 10; c.epr = true;
        c.pdos[7] = decode_pdo((560u << 10) | 500);   // 28 V
        c.pdos[8] = decode_pdo((720u << 10) | 500);   // 36 V
        c.pdos[9] = decode_pdo((960u << 10) | 500);   // 48 V
        CHECK_EQ(int(plan_request(c, {8, 0, 0}, 36000, true).err), int(Err::Ok));
        CHECK_EQ(int(plan_request(c, {9, 0, 0}, 36000, true).err), int(Err::Ok));
        CHECK_EQ(int(plan_request(c, {10, 0, 0}, 36000, true).err), int(Err::OverCap));
        CHECK_EQ(int(plan_request(c, {9, 0, 0}, 48000, true).err), int(Err::Ok));
        CHECK_EQ(int(plan_request(c, {10, 0, 0}, 48000, true).err), int(Err::Ok));
        CHECK_EQ(int(plan_request(c, {4, 0, 0}, 20000, false).err), int(Err::Ok));   // 20 V on a 20 V cap: no margin up to 20 V
    }
    // ---- plan_request and the cap ----
    {
        const SourceCaps c = make_caps();
        Plan p = plan_request(c, {2, 0, 0}, 36000, false);
        CHECK_EQ(int(p.err), int(Err::Ok));
        CHECK_EQ(p.mv, 9000);
        CHECK_EQ(p.ma, 3000);
        CHECK_EQ(p.rdo, rdo_fixed(2, 3000, 3000, false));
        // wanted current above the PDO maximum is clamped to it: min(wanted, PDO max)
        Plan big = plan_request(c, {2, 0, 5000}, 36000, false);
        CHECK_EQ(big.ma, 3000);
        CHECK_EQ(big.rdo, p.rdo);
        CHECK_EQ(plan_request(c, {2, 0, 1000}, 36000, false).ma, 1000);
        CHECK_EQ(int(plan_request(c, {7, 0, 0}, 36000, false).err), int(Err::BadPos));
        // a 0 can never reach the RDO: the UI's 0 mV / 0 mA means "PDO maximum", and a PDO that
        // advertises no current is refused instead of requesting 0 mA
        for (std::uint8_t pos = 1; pos <= c.num_pdos; pos++) {
            const Plan q = plan_request(c, {pos, 0, 0}, 36000, false);
            if (q.err != Err::Ok) continue;
            CHECK_EQ(int(q.ma > 0), 1);
            CHECK_EQ(int(q.mv > 0), 1);
            if (q.type == PdoType::Fixed) {
                CHECK_EQ(int((q.rdo >> 10) & 0x3FF), q.ma / 10);   // operating
                CHECK_EQ(int(q.rdo & 0x3FF), q.ma / 10);           // max (both = current / 10)
            }
        }
        {
            SourceCaps z = c;
            z.pdos[1].max_ma = 0;
            CHECK_EQ(int(plan_request(z, {2, 0, 0}, 36000, false).err), int(Err::BadChoice));
        }
        CHECK_EQ(int(plan_request(SourceCaps{}, {1, 0, 0}, 36000, false).err), int(Err::NoCaps));
        // a fixed 20 V PDO over a 15 V cap is refused, not clamped
        CHECK_EQ(int(plan_request(c, {4, 0, 0}, 15000, false).err), int(Err::OverCap));
        CHECK_EQ(int(plan_request(c, {3, 0, 0}, 15000, false).err), int(Err::Ok));
        // a current above the PDO is clamped
        CHECK_EQ(plan_request(c, {1, 0, 9000}, 36000, false).ma, 3000);
        // PPS: default = PDO max below the cap; clamp to cap and to the PDO range
        p = plan_request(c, {6, 0, 0}, 36000, false);
        CHECK_EQ(p.mv, 21000);
        p = plan_request(c, {6, 0, 0}, 12000, false);
        CHECK_EQ(p.mv, 12000);
        p = plan_request(c, {6, 30000, 2000}, 36000, false);
        CHECK_EQ(p.mv, 21000);
        CHECK_EQ(p.ma, 2000);
        CHECK_EQ(int(plan_request(c, {6, 1000, 2000}, 36000, false).err), int(Err::Ok));
        CHECK_EQ(plan_request(c, {6, 1000, 2000}, 36000, false).mv, 3300);  // below the PDO minimum
        // a cap below 5 V counts as 5 V
        CHECK_EQ(plan_request(c, {6, 0, 0}, 3000, false).mv, 5000);
        // EPR position without EPR caps
        const SourceCaps e = make_caps(true);
        p = plan_request(e, {8, 0, 0}, 36000, true);
        CHECK_EQ(int(p.err), int(Err::Ok));
        CHECK_EQ(p.mv, 28000);
        CHECK_EQ(p.needs_epr ? 1 : 0, 1);
        CHECK_EQ(p.rdo, rdo_fixed(8, 5000, 5000, true));
        CHECK_EQ(int(plan_request(e, {8, 0, 0}, 20000, true).err), int(Err::OverCap));
        CHECK_EQ(int(plan_request(e, {9, 0, 0}, 12000, true).err), int(Err::OverCap));  // AVS minimum 15 V
        p = plan_request(e, {9, 0, 0}, 36000, true);       // AVS: voltage clamped to the monitor ceiling
        CHECK_EQ(p.mv, 36000);
        CHECK_EQ(p.ma, 3888);                                // 140 W / 36 V
        p = plan_request(e, {9, 21750, 5000}, 36000, true);
        CHECK_EQ(p.mv, 21700);                               // 100 mV steps
        CHECK_EQ(p.ma, 5000);
        CHECK_EQ(int(plan_request(e, {9, 10000, 1000}, 36000, true).err), int(Err::Ok));
        CHECK_EQ(plan_request(e, {9, 10000, 1000}, 36000, true).mv, 15000);  // below the AVS minimum
    }

    // ---- fixed request: Request -> Accept -> PS_RDY ----
    {
        Rig r;
        CHECK_EQ(int(r.sink.trigger({3, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(r.last_rdo(), rdo_fixed(3, 3000, 3000, false));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.ctl(kCtlAccept);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        r.ctl(kCtlPsRdy);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
        CHECK_EQ(r.sink.status().pos, 3);
        CHECK_EQ(r.sink.status().mv, 15000);
        CHECK_EQ(r.sent.size(), 1u);       // a fixed contract needs no keep-alive
        r.run(20000);
        CHECK_EQ(r.sent.size(), 1u);
    }

    // ---- Reject, Wait, timeouts ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.ctl(kCtlReject);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));  // stays at the old contract (5 V)
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Rejected));
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.ctl(kCtlWait);
        CHECK_EQ(r.sent.size(), 1u);
        r.run(90);
        CHECK_EQ(r.sent.size(), 1u);          // retries only after tSinkRequest
        r.run(30);
        CHECK_EQ(r.sent.size(), 2u);
        r.ctl(kCtlWait); r.run(120);
        CHECK_EQ(r.sent.size(), 3u);
        r.ctl(kCtlWait); r.run(120);
        CHECK_EQ(r.sent.size(), 4u);
        r.ctl(kCtlWait); r.run(300);          // fourth Wait: give up, no more requests
        CHECK_EQ(r.sent.size(), 4u);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::WaitExhausted));
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;  // no answer at all: hard reset after the Accept timeout
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.run(kAcceptMs - 20);
        CHECK_EQ(r.sent.size(), 1u);
        r.run(60);
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Timeout));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Failed));
        CHECK_EQ(int(r.sink.status().hard_resets), 1);
    }
    {
        Rig r;  // a self-powered K2 never sends a Hard Reset on its own: its VBUS is the brick's (k2/selfpower-pd-contract)
        r.sink.set_never_hard_reset(true);
        r.sink.trigger({1, 0, 0}, r.now); r.pump();
        r.run(kAcceptMs + 200);                      // no Accept: the timeout ends the attempt, nothing goes on the wire
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Timeout));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Failed));
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        CHECK_EQ(int(r.sink.status().held), 0);
        CHECK_EQ(int(r.sink.trigger({1, 0, 0}, r.now)), int(Err::Ok));   // a re-announce can ask again
        r.pump();
        r.ctl(kCtlAccept);
        r.run(kPsRdyMs + 200);                       // Accept but no PS_RDY: same
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        for (const TxMsg& m : r.sent) CHECK_EQ(int(m.hard_reset), 0);
        r.sink.hard_reset(r.now); r.pump();          // the explicit tool still can
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        CHECK_EQ(int(r.sink.status().hard_resets), 1);
    }
    {
        Rig r;  // a down-step gets the longer PS_RDY wait (no-load sources drain slowly)
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        r.ctl(kCtlAccept);
        r.run(kPsRdyMs + 500);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 0);   // still waiting after the normal PS_RDY window
        r.run(kPsRdyDownMs);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    }
    {
        Rig r;  // Accept but no PS_RDY
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.ctl(kCtlAccept);
        r.run(kPsRdyMs + 50);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Timeout));
    }
    {
        Rig r;  // no GoodCRC: retried, then given up (no hard reset: nothing is listening)
        r.sink.trigger({3, 0, 0}, r.now);
        TxMsg m;
        int n = 0;
        while (n < 10) {
            if (!r.sink.take_tx(m)) { r.now += 100; r.sink.tick(r.now); if (!r.sink.take_tx(m)) break; }
            n++;
            r.sink.on_tx_result(false, r.now);
        }
        CHECK_EQ(n, 1 + kMaxTxRetries);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::TxFailed));
    }

    // ---- refusals ----
    {
        Rig r(15000);
        CHECK_EQ(int(r.sink.trigger({4, 0, 0}, r.now)), int(Err::OverCap));
        CHECK_EQ(r.sent.size(), 0u);
        r.pump();
        CHECK_EQ(r.sent.size(), 0u);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        Rig n;
        n.caps = SourceCaps{};
        CHECK_EQ(int(n.sink.trigger({1, 0, 0}, n.now)), int(Err::NoCaps));
        Rig b;
        b.sink.trigger({2, 0, 0}, b.now);           // Request in flight
        CHECK_EQ(int(b.sink.trigger({3, 0, 0}, b.now)), int(Err::Busy));
    }

    // ---- PPS: request, keep-alive every 5 s ----
    {
        Rig r;
        r.sink.trigger({6, 9100, 2000}, r.now); r.pump();
        CHECK_EQ(r.last_rdo(), rdo_pps(6, 9100, 2000, false));
        r.accept_and_ready();
        CHECK_EQ(r.sent.size(), 1u);
        r.run(4900);
        CHECK_EQ(r.sent.size(), 1u);
        r.run(200);
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.last_rdo(), rdo_pps(6, 9100, 2000, false));
        r.ctl(kCtlAccept); r.ctl(kCtlPsRdy);
        r.run(5100);
        CHECK_EQ(r.sent.size(), 3u);
        r.ctl(kCtlAccept); r.ctl(kCtlPsRdy);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().mv, 9100);
    }

    // ---- source capabilities re-sent while held: request again ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.last_type(), kDataRequest);
    }

    // ---- caps re-announced while a Request is in flight (held, Requesting): re-request for the new
    // caps - the in-flight one was for the old caps and the source Hard Resets on unanswered caps
    // (CUKTECH C1 right after the Xiaomi auth re-announce, hardware 2026-11-04) ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();   // Request out, no Accept yet
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        const std::size_t before = r.sent.size();
        CHECK_EQ(before, 1u);
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), before + 1);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }

    // ---- caps re-announced while Ready but NOT held (the 5 V contract after a release, a rescan's re-announce):
    // the sink answers with a Request for the same position instead of staying silent (the C135 Hard Resets 28 ms
    // after caps nobody answered) ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump(); r.accept_and_ready();   // back at 5 V (PDO 1), held off
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 0);
        const std::size_t before = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), before + 1);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);   // same position as the contract
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(int(r.sink.status().held), 0);       // still not held: a plain 5 V contract
    }
    {
        Rig r;   // never contracted (Idle): the engine's start request handles it, the sink stays silent
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 0u);
    }

    // ---- hard reset from the source drops the trigger ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::HardReset));
        CHECK_EQ(int(r.sink.status().held), 0);
        r.run(20000);
        CHECK_EQ(r.sent.size(), 1u);  // the sink itself sends nothing; the caller resumes on the next caps
    }
    // ---- a Hard Reset the SOURCE sends is counted apart from the ones the K2 sends (hardware 2026-11-07: the runner never saw it) ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::uint32_t sent = r.sink.status().hard_resets;
        CHECK_EQ(r.sink.status().source_hard_resets, std::uint32_t(0));
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(r.sink.status().source_hard_resets, std::uint32_t(1));
        CHECK_EQ(r.sink.status().hard_resets, sent);                     // "Hard resets: N" and the K2-must-not-send checks stay as they were
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(r.sink.status().source_hard_resets, std::uint32_t(2));
        r.sink.detach();
        CHECK_EQ(r.sink.status().source_hard_resets, std::uint32_t(2));   // outlives a detach, like hard_resets
        r.sink.hard_reset(r.now);
        CHECK_EQ(r.sink.status().hard_resets, sent + 1);
        CHECK_EQ(r.sink.status().source_hard_resets, std::uint32_t(2));   // a K2-sent reset does not count as the source's
    }
    // ---- after a hard reset the next Source_Capabilities flag a resume; asking for PDO 1 restores 5 V ----
    hard_reset_flags_a_resume_and_pdo1_restores_5v();
    the_drivers_own_hold_follows_the_offer_back_up();
    the_sinks_own_hard_reset_flags_a_resume();
    // ---- a K2 that never asked for anything has nothing to resume (a passive K2 stays silent after a Hard Reset) ----
    {
        Rig r;
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(r.sink.take_resume(), false);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::HardReset));
    }
    // ---- two Hard Resets right behind each other (the second finds the sink idle) keep the resume of the first ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_hard_reset_rx(r.now);
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(r.sink.take_resume(), true);
    }
    // ---- a release after the Hard Reset ends the pending resume ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_hard_reset_rx(r.now);
        r.sink.release(r.now);
        CHECK_EQ(r.sink.take_resume(), false);
    }
    // ---- a detach clears the resume flag: nothing to resume on a bare port ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_hard_reset_rx(r.now);
        r.sink.detach();
        CHECK_EQ(r.sink.take_resume(), false);
    }
    // ---- the wire revision survives a hard reset (a PD2.0 source falls back only when its caps say so) ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_hard_reset_rx(r.now);
        CHECK_EQ(int(r.sink.rev()), 2);
    }

    // ---- release: back to 5 V, hard reset when that fails ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().mv, 5000);
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        r.ctl(kCtlReject);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    }
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        r.run(kAcceptMs + 50);
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    }
    {
        Rig r;
        r.sink.hard_reset(r.now); r.pump();
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        Rig e;
        e.sink.release(e.now); e.pump();   // idle at 5 V: nothing to do
        CHECK_EQ(e.sent.size(), 0u);
    }

    // ---- release of a held 5 V (PDO 1) contract: no new Request (hardware 2026-11-29: `pd attach` then a charger-test START was
    // refused "Requesting PD. Wait" while the release's PDO 1 Request was in flight) ----
    {
        Rig r;
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().held), 1);
        const auto n = r.sent.size();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.sent.size(), n);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 0);
    }

    // ---- release while the Request for 5 V (PDO 1) is already in flight: one Request, no second one racing the Accept ----
    // (hardware 2026-11-04, UGREEN X865: the run start's PDO 1 Request was TXSENT, a refusal released the sink and a second
    // Request left 12 ms after the caps; the source's Accept answered the first, the TX of the second timed out)
    release_with_pdo1_in_flight_sends_nothing();
    {
        Rig r;   // the same once the Accept is in (Transition)
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.ctl(kCtlAccept);
        const auto n = r.sent.size();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.sent.size(), n);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition)); CHECK_EQ(int(r.sink.status().held), 0);
        r.ctl(kCtlPsRdy);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready)); CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(r.sent.size(), n);
    }
    {
        Rig r;   // a Request for anything above 5 V in flight is pulled back with PDO 1 - once it has settled, never beside it
        r.sink.trigger({2, 0, 0}, r.now); r.pump();
        const auto n = r.sent.size();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.sent.size(), n);                                          // the Request in flight is the only one on the wire
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.ctl(kCtlAccept);
        CHECK_EQ(r.sent.size(), n);
        r.ctl(kCtlPsRdy);                                                    // 9 V is up: now the way back goes out
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().held), 0);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
    }

    // ---- pattern budget-reannounce-mid-run (hardware 2026-11-09, Anker 2-way splitter): the source
    // re-announces a shorter list while the K2 holds 15 V; the sink answers it with a Request for the held position and the
    // runner's release arrives while that Request is in flight. Exactly one Request is ever outstanding: the release waits
    // for the PS_RDY, then goes out, and VBUS ends at 5 V. ----
    release_waits_behind_the_reannounce_request();
    {   // the same with the release landing before the Accept (Requesting)
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        const std::size_t n = r.sent.size();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.sent.size(), n);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.accept_and_ready();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }
    {   // caps re-announced while a release waits behind a Request: the answer is PDO 1 directly, one Request for the new list
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();                          // Request for 15 V in flight
        r.sink.release(r.now); r.pump();                                     // the release waits
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);                          // not PDO 3 first
        r.accept_and_ready();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().held), 0);
    }
    {   // caps re-announced while the 5 V Request itself is out (Aborting): the answer replaces it with a Request for the new list
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();                                     // abort Request out
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready)); CHECK_EQ(int(r.sink.status().pos), 1);
    }
    {   // the Request the release waited behind is Rejected: the old contract stands (15 V), the release goes out then
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        const std::size_t n = r.sent.size();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.sent.size(), n);
        r.ctl(kCtlReject);
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().pos), 1);
    }
    {   // a trigger is Busy while a release waits; once the release has landed, a new trigger starts clean
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.sink.release(r.now); r.pump();
        const std::size_t n = r.sent.size();
        CHECK_EQ(int(r.sink.trigger({2, 0, 0}, r.now)), int(Err::Busy));
        r.pump();
        CHECK_EQ(r.sent.size(), n);
        r.accept_and_ready(); r.accept_and_ready();                          // 15 V up, then 5 V
        CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(int(r.sink.trigger({2, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().pos), 2);                               // and no stale release drags it back
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 1);
    }

    // ---- the 5 V release is verified: after its PS_RDY VBUS must be at vSafe5V, else retry, then Hard Reset ----
    release_to_5v_is_verified_then_retried_then_hard_reset();

    // ---- VBUS guard ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.on_vbus(15600, r.now); r.pump();      // inside target + 10 %
        CHECK_EQ(r.sent.size(), 1u);
        r.sink.on_vbus(16600, r.now); r.pump();      // above target + 10 %: drop to 5 V
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.last_rdo(), rdo_fixed(1, 3000, 3000, false));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Aborted));
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;  // during the transition only the cap counts: a legal slew is not an abort
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.ctl(kCtlAccept);
        r.sink.on_vbus(5000, r.now); r.sink.on_vbus(9000, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        r.sink.on_vbus(37900, r.now); r.pump();      // over the 36 V cap + 5 % (37.8 V)
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    }
    // The overvoltage abort is the monitor ceiling + 5 % (overcap_abort_mv): a 36 V EPR source that sits at 36.3 V is in tolerance.
    for (const std::uint32_t cap : {36000u, 48000u}) {
        const std::int32_t limit = std::int32_t(overcap_abort_mv(cap));
        CHECK_EQ(limit, cap == 36000u ? 37800 : 55000);   // INA228/237: 55 V, over the 50.9 V a 48 V source may reach
        Rig r(cap);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.ctl(kCtlAccept);
        if (cap == 48000u) { r.sink.on_vbus(50900, r.now); r.pump(); CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition)); }   // 1.05 x 48 + 0.5 V
        r.sink.on_vbus(std::int32_t(cap) + 300, r.now); r.pump();            // 300 mV over the nominal ceiling: tolerance
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        r.sink.on_vbus(limit, r.now); r.pump();                              // exactly at the abort line: still no abort
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        r.sink.on_vbus(limit + 100, r.now); r.pump();                        // 100 mV past it
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    }
    {
        Rig r;  // right after PS_RDY from a higher voltage the check waits for the settle time
        r.sink.trigger({4, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        CHECK_EQ(int(r.sink.trigger({3, 0, 0}, r.now)), int(Err::Ok));  // a held trigger can be re-aimed
        r.pump(); r.accept_and_ready();
        r.sink.on_vbus(19000, r.now); r.pump();      // still slewing down from 20 V
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sent.size(), 2u);
        r.run(kSettleMs + 100);
        r.sink.on_vbus(19000, r.now); r.pump();      // settled: 19 V for a 15 V target is an abort
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    }
    {
        Rig r;  // large PPS-style step-down: VBUS still falls after the settle time, guard waits
        r.sink.trigger({4, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        CHECK_EQ(int(r.sink.trigger({3, 0, 0}, r.now)), int(Err::Ok));
        r.pump(); r.accept_and_ready();
        for (int mv = 19800; mv > 15400; mv -= 200) {  // 200 mV per 100 ms, above 16.5 V for ~1.5 s
            r.sink.on_vbus(mv, r.now); r.pump(); r.run(100);
        }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sent.size(), 2u);
    }
    {
        Rig r;  // falling that stalls above the limit still aborts
        r.sink.trigger({4, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        for (int i = 0; i < 40; i++) {
            r.sink.on_vbus(i < 5 ? 19800 - 200 * i : 18800, r.now); r.pump(); r.run(100);
        }
        CHECK_EQ(int(r.sink.status().state) != int(SinkState::Ready) ? 1 : 0, 1);  // aborted (may be past it)
    }
    pps_downstep_without_ps_rdy_is_ready_once_vbus_settles();
    {
        // Item G: the status stamps the source's Accept and PS_RDY (the sink's `now`), a new Accept clears the PS_RDY stamp, and a
        // contract taken as ready without a PS_RDY says so (ps_rdy_inferred) and keeps ps_rdy_at 0.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();
        r.run(100); r.ctl(kCtlAccept);
        const std::uint32_t accepted = r.now;
        CHECK_EQ(int(r.sink.status().accept_at == accepted), 1);
        CHECK_EQ(int(r.sink.status().ps_rdy_at), 0);
        r.run(600); r.ctl(kCtlPsRdy);
        CHECK_EQ(int(r.sink.status().ps_rdy_at == r.now), 1);
        CHECK_EQ(int(r.sink.status().ps_rdy_at - r.sink.status().accept_at), 600);
        CHECK_EQ(int(r.sink.status().ps_rdy_inferred), 0);
        CHECK_EQ(r.sink.status().back_at, 0u);
        r.run(kSettleMs + 100);
        r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);   // PPS 3.3-11 V 3 A
        CHECK_EQ(int(r.sink.trigger({6, 3300, 3000}, r.now)), int(Err::Ok));
        r.pump(); r.ctl(kCtlAccept);
        CHECK_EQ(int(r.sink.status().ps_rdy_at), 0);                              // cleared by the new Accept
        CHECK_EQ(int(r.sink.status().accept_at == r.now), 1);
        for (std::uint32_t t = 0; t < 1200; t += 100) { r.sink.on_vbus(3500, r.now); r.pump(); r.run(100); }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));              // inferred from the settled VBUS
        CHECK_EQ(int(r.sink.status().ps_rdy_inferred), 1);
        CHECK_EQ(int(r.sink.status().ps_rdy_at), 0);
        // a release's own PS_RDY has a stamp of its own (back_at) and leaves the two of the row alone
        const std::uint32_t row = r.sink.status().accept_at;
        r.sink.release(r.now); r.pump(); r.run(50); r.ctl(kCtlAccept);
        CHECK_EQ(r.sink.status().back_at, 0u);
        r.run(150); r.ctl(kCtlPsRdy);
        CHECK_EQ(r.sink.status().back_at, r.now);
        CHECK_EQ(r.sink.status().accept_at, row); CHECK_EQ(r.sink.status().ps_rdy_at, 0u);
    }
    {
        // Item B: the shortcut needs VBUS steady inside the band [target - margin, ceiling] for kDownSettleMs. A single sample, a
        // sample below the floor (a glitch, an output that went dark), a fall through the band and a bounce out of it all keep the
        // sink waiting for PS_RDY.
        Rig r;
        r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        CHECK_EQ(int(r.sink.trigger({6, 3300, 3000}, r.now)), int(Err::Ok));
        r.pump(); r.ctl(kCtlAccept);
        const std::size_t sent = r.sent.size();
        for (int mv : {2000, 0, 1000}) { r.sink.on_vbus(mv, r.now); r.pump(); r.run(100); }   // below the floor: no step
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        for (int mv : {3800, 3600, 3400, 3200, 3000}) { r.sink.on_vbus(mv, r.now); r.pump(); r.run(100); }   // still falling through the band
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        for (std::uint32_t t = 0; t < kDownSettleMs - 100; t += 50) { r.sink.on_vbus(3500, r.now); r.pump(); r.run(50); }
        r.sink.on_vbus(5000, r.now); r.pump(); r.run(50);                                       // out of the band: the dwell restarts
        for (std::uint32_t t = 0; t < kDownSettleMs - 100; t += 50) { r.sink.on_vbus(3500, r.now); r.pump(); r.run(50); }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        CHECK_EQ(r.sent.size(), sent);
        for (std::uint32_t t = 0; t < 300; t += 50) { r.sink.on_vbus(3500, r.now); r.pump(); r.run(50); }   // steady long enough
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    pps_downstep_stuck_high_still_hard_resets();
    {
        // A fixed-voltage step down is not covered (the pattern is about programmable sources): still PS_RDY or reset.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();   // 20 V
        r.run(kSettleMs + 100);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.ctl(kCtlAccept);      // 9 V fixed: a down-step
        r.sink.on_vbus(9500, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
    }
    {
        // Baseus 35 W, PPS 3.3 V from 5.12 V: VBUS falls 0.57 V/s, then sits at 3.73 V (unloaded source, no pull-down).
        // That is the best the source can do, not a fault: the guard must hold the contract.
        Rig r;
        r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);   // PPS 3.3-11 V 3 A
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        CHECK_EQ(int(r.sink.trigger({6, 3300, 3000}, r.now)), int(Err::Ok));
        r.pump(); r.accept_and_ready();
        const std::size_t sent = r.sent.size();
        for (int i = 0; i < 100; i++) {   // 180 ms per sample, 20 s in all
            const int mv = 5120 - 102 * i;
            r.sink.on_vbus(mv > 3730 ? mv : 3730, r.now); r.pump(); r.run(180);
            if (r.sink.status().state == SinkState::Transition || r.sink.status().state == SinkState::Requesting) r.accept_and_ready();   // keep-alive
        }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 1);
        CHECK_EQ(r.sent.size() - sent <= 4 ? 1 : 0, 1);   // keep-alive re-requests only, no abort to 5 V
    }
    {
        // The same step that stalls well above the floor (4.5 V for a 3.3 V target) is still a fault.
        Rig r;
        r.caps.pdos[5] = decode_pdo(0xC0000000 | (110u << 17) | (33u << 8) | 60u);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({6, 3300, 3000}, r.now); r.pump(); r.accept_and_ready();
        for (int i = 0; i < 40; i++) {
            const int mv = 5120 - 102 * i;
            r.sink.on_vbus(mv > 4500 ? mv : 4500, r.now); r.pump(); r.run(180);
        }
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;  // a rising high voltage aborts at once after the settle time
        r.sink.trigger({4, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_vbus(19000, r.now); r.run(kSettleMs + 100);
        r.sink.on_vbus(18000, r.now); r.run(100);
        r.sink.on_vbus(18500, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    }
    {
        Rig r;  // a slow fall that outlasts the bounded window aborts
        r.sink.trigger({4, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        for (int mv = 19900; mv > 16700; mv -= 60) { r.sink.on_vbus(mv, r.now); r.pump(); r.run(100); }
        CHECK_EQ(int(r.sink.status().state) != int(SinkState::Ready) ? 1 : 0, 1);  // aborted (may be past it)
    }
    {
        // Item F: a big no-load PPS down-step (20 V contract to PPS 5 V) drains at ~2 V/s and needs ~7 s to reach the 5.6 V
        // ceiling. The descent window scales with the step, so the guard must not abort this honest fall.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();   // 20 V
        r.run(kSettleMs + 100);
        CHECK_EQ(int(r.sink.trigger({6, 5000, 3000}, r.now)), int(Err::Ok));
        r.pump(); r.accept_and_ready();
        const std::size_t sent = r.sent.size();
        for (int i = 0; i < 100; i++) {   // 200 mV per 100 ms from 19.8 V, bottoming out at the target
            const int mv = 19800 - 200 * i;
            r.sink.on_vbus(mv > 5000 ? mv : 5000, r.now); r.pump(); r.run(100);
            if (r.sink.status().state == SinkState::Transition || r.sink.status().state == SinkState::Requesting) r.accept_and_ready();   // keep-alive
        }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 1);
        CHECK_EQ(r.sent.size() - sent <= 2 ? 1 : 0, 1);   // keep-alive re-requests only, no abort to 5 V
    }
    {
        // The window is bounded: the same step falling at 0.4 V/s (36 s to the ceiling) still aborts, and so does a stall.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({6, 5000, 3000}, r.now); r.pump(); r.accept_and_ready();
        for (int i = 0; i < 400; i++) { r.sink.on_vbus(19800 - 40 * i, r.now); r.pump(); r.run(100); }
        CHECK_EQ(int(r.sink.status().held), 0);
    }
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({6, 5000, 3000}, r.now); r.pump(); r.accept_and_ready();
        for (int i = 0; i < 100; i++) { r.sink.on_vbus(i < 10 ? 19800 - 200 * i : 17800, r.now); r.pump(); r.run(100); }
        CHECK_EQ(int(r.sink.status().held), 0);   // fell for a second, then stalled at 17.8 V
    }
    {
        Rig r;  // abort that never settles above the cap: hard reset
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_vbus(40000, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        r.sink.on_vbus(40000, r.now + 600); r.sink.tick(r.now + 600); r.pump();
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
    }

    // ---- EPR: enter, chunked caps, AVS request, keep-alive ----
    {
        Rig r;
        r.caps = epr_source_caps();               // SPR list only
        CHECK_EQ(int(r.sink.trigger({0, 0, 0}, r.now)), int(Err::Ok));   // enter EPR, read the list
        r.pump();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.last_rdo() >> 24, kEprEnter);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprEntering));
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprEntering));
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprWaitCaps));
        CHECK_EQ(r.sink.status().epr_mode ? 1 : 0, 1);
        // chunk 0 of a 40 byte list arrives: the sink asks for chunk 1
        std::uint8_t chunk[28] = {};
        const std::uint16_t eh = 40 | (1u << 15);  // data size 40, chunked, chunk 0
        chunk[0] = eh & 0xFF; chunk[1] = eh >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
        const TxMsg& q = r.sent.back();
        CHECK_EQ(q.header & 0x1F, kExtEprSourceCaps);
        CHECK_EQ((q.header >> 15) & 1, 1);
        // 4 B = ext header padded to the 4-byte boundary per USB PD R3.2 §6.5.1.1 (Data Size < 26, chunked)
        CHECK_EQ(q.len, 4);
        const unsigned qeh = q.data[0] | (q.data[1] << 8);
        CHECK_EQ((qeh >> 15) & 1, 1);       // chunked
        CHECK_EQ((qeh >> 10) & 1, 1);       // request
        CHECK_EQ((qeh >> 11) & 0xF, 1);     // chunk number 1
        CHECK_EQ(qeh & 0x1FF, 0);           // data size 0
        // last chunk (chunk 1 of 40 bytes, 14 left): no further request
        const std::uint16_t eh1 = 40 | (1u << 11) | (1u << 15);
        chunk[0] = eh1 & 0xFF; chunk[1] = eh1 >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 5, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
    }
    // ---- EPR entry for the list only (trigger pos 0, the charger test's entry): the last EPR_Source_Capabilities chunk starts
    // the source's SenderResponseTimer (~30 ms) and only an EPR_Request stops it, so the engine answers it in the same
    // on_message, with no tick in between: the contract's own level (PDO 1 here). Nobody else's Request is waited for (Baseus
    // FH22 140W, 2026-11-17: left unanswered, Hard Reset 31 ms after the last chunk while the charger test planned its next
    // row). Ready again on its PS_RDY, held off, still in EPR mode. ----
    {
        Rig r; r.caps = epr_source_caps();
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();   // the 5 V contract the entry starts from
        CHECK_EQ(int(r.sink.trigger({0, 0, 0}, r.now)), int(Err::Ok)); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.caps = make_caps(true);   // the engine decoded the whole EPR list
        const std::size_t n0 = r.sent.size();
        r.epr_caps_done();          // on_message, then take_tx: no tick
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.sent.back().len, 8);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        const auto& d = r.sent.back().data;
        CHECK_EQ(std::uint32_t(d[4] | (d[5] << 8) | (d[6] << 16) | (std::uint32_t(d[7]) << 24)), r.caps.pdos[0].raw);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Ok));
        CHECK_EQ(r.sink.status().held, false);
        CHECK_EQ(r.sink.status().epr_mode, true);
        CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(int(r.sink.status().mv), 5000);
    }
    // ---- the same answer is never held back: SinkTxNG on CC (the source's own message sequence) holds only sink-initiated
    // messages for up to kTxOkWaitMs (50 ms, past the source's ~30 ms timer). Both the list-only entry and an entry for an EPR
    // level answer the last chunk at once. ----
    for (std::uint8_t want : {std::uint8_t(0), std::uint8_t(8)}) {
        Rig r; r.caps = epr_source_caps();
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.on_rp(kRpTxOk, r.now);      // a SinkTxOK signaller
        CHECK_EQ(int(r.sink.trigger({want, 0, 0}, r.now)), int(Err::Ok)); r.pump();
        CHECK_EQ(r.last_type(), kDataEprMode);
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.caps = make_caps(true);
        r.sink.on_rp(kRpTxNg, r.now);      // the source's EPR_Source_Capabilities sequence: SinkTxNG
        const std::size_t n0 = r.sent.size();
        r.epr_caps_done();
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() >> 28, want ? std::uint32_t(want) : 1u);
    }
    // ---- an entry whose wanted level cannot be asked (28 V on a 20 V monitor ceiling) still answers the list: PDO 1 (5 V) at
    // once, and the reason (OverCap) is reported on its PS_RDY, held off; the 5 V Request leaves EPR mode behind it. ----
    {
        Rig r(20000); r.caps = epr_source_caps();
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.trigger({8, 0, 0}, r.now)), int(Err::Ok)); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.caps = make_caps(true);
        const std::size_t n0 = r.sent.size();
        r.epr_caps_done();
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::OverCap));
        CHECK_EQ(r.sink.status().held, false);
        CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.sent.back().data[3], kEprExit);
    }
    epr_position_without_the_epr_bit_sends_nothing();
    epr_keepalive_is_a_chunked_extended_control();
    {
        Rig r;
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprFailed) << 24);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::EprFailed));
        CHECK_EQ(int(r.sink.status().held), 0);
        Rig t;
        t.caps = make_caps(true);
        t.sink.trigger({9, 21700, 5000}, t.now); t.pump();
        t.run(kEprEnterMs + 100);            // the source never answers
        CHECK_EQ(int(t.sink.status().result), int(SinkResult::Timeout));
    }
    {
        Rig r;  // EPR release uses EPR_Request for PDO 1
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() & 0xF0000000u, 1u << 28);
        r.accept_and_ready();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.sent.back().data[3], kEprExit);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(r.sink.status().epr_left, true);   // our own exit, until a new entry, the source's exit or a reset
        CHECK_EQ(r.sink.status().held, false);
        CHECK_EQ(r.sink.status().mv, 5000);
        // The SPR list that follows our exit gets a second 5 V Request. Its PS_RDY is stamped as a Request's own (ps_rdy_at), not as the release's.
        const std::uint32_t back = r.sink.status().back_at;
        r.run(10); r.caps = make_caps(false); r.data(kDataSourceCap, (5000u / 50) << 10 | 300);        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        r.run(10); r.ctl(kCtlAccept);
        CHECK_EQ(r.sink.status().ps_rdy_at, 0u);
        r.run(50); r.ctl(kCtlPsRdy);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().ps_rdy_at, r.now);
        CHECK_EQ(r.sink.status().back_at, back);
        CHECK_EQ(int(r.sink.status().pos), 1);
        CHECK_EQ(r.sink.status().epr_left, true);
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        CHECK_EQ(r.sink.status().epr_mode, true);
        CHECK_EQ(r.sink.status().epr_left, false);
        r.data(kDataEprMode, std::uint32_t(kEprExit) << 24);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(r.sink.status().epr_left, false);
    }

    // ---- EPR mode: a Source_Capabilities that is not the answer to our Get_Source_Cap is a Hard Reset by the SINK
    // (USB PD R3.2 7.30.5: "the Sink Shall initiate a Hard Reset"); only EPR_Source_Capabilities exist in EPR mode.
    // In SPR mode the sink keeps re-requesting (tests above: CUKTECH C1 re-announce was SPR mode). ----
    {
        Rig r;
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().epr_mode, true);
        const std::uint32_t resets = r.sink.status().hard_resets;
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.back().hard_reset ? 1 : 0, 1);
        CHECK_EQ(r.sink.status().hard_resets, resets + 1);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(int(r.sink.status().held), 0);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::HardReset));
        CHECK_EQ(r.sink.take_resume() ? 1 : 0, 1);   // the post-reset caps get a PDO 1 Request, like after a source reset
    }
    {   // the answer to our own Get_Source_Cap (the Xiaomi auth sends one after step 0x0A) is not unsolicited
        Rig r;
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done(); r.accept_and_ready();
        auto vdm = [&](std::uint32_t w) { r.data(kMsgVendorDefined, w); };
        vdm(0xFF008002u);          // Discover SVIDs REQ: the sink answers [0x2717]
        vdm(0x2717020Au);          // authenticated: the sink asks Get_Source_Cap
        bool asked = false;
        for (const TxMsg& m : r.sent) if ((m.header & 0x1F) == kCtlGetSourceCap && !((m.header >> 15) & 1)) asked = true;
        CHECK_EQ(asked ? 1 : 0, 1);
        const std::uint32_t resets = r.sink.status().hard_resets;
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sink.status().hard_resets, resets);
        // only the first Source_Capabilities answers it: the next unsolicited one is a Hard Reset again
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sink.status().hard_resets, resets + 1);
    }

    // ---- EPR entry preconditions (PD 3.2 EPR Mode entry step 2a: the most recent RDO must carry "EPR Mode Capable") ----
    {   // Baseus 140 W (hardware 2026-11-04): PDO1 5 V 3 A has the EPR bit (bit 23); our START Request left RDO bit 22 clear and the
        // source answered Enter_Failed. Every Request to such a source sets bit 22, SPR contract or not.
        Rig r;
        r.caps.pdos[0] = decode_pdo(0x0081912C);     // 5 V 3 A, EPR Mode Capable
        r.sink.trigger({1, 0, 0}, r.now); r.pump();
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ(int(r.last_rdo() >> 22 & 1), 1);
        r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({2, 0, 0}, r.now); r.pump();   // a later SPR re-request keeps the bit
        CHECK_EQ(int(r.last_rdo() >> 22 & 1), 1);
        r.accept_and_ready();
        r.run(kSettleMs + 100);
        r.sink.trigger({5, 5000, 3000}, r.now); r.pump();   // PPS too
        CHECK_EQ(int(r.last_rdo() >> 22 & 1), 1);
        r.accept_and_ready();
        r.sink.release(r.now); r.pump();               // and the release to 5 V
        CHECK_EQ(int(r.last_rdo() >> 22 & 1), 1);
    }
    {   // no EPR bit in PDO1: the bit stays clear
        Rig r;
        r.sink.trigger({1, 0, 0}, r.now); r.pump();
        CHECK_EQ(int(r.last_rdo() >> 22 & 1), 0);
        CHECK_EQ(plan_request(r.caps, {3, 0, 0}, 36000, false).rdo >> 22 & 1, 0u);
    }
    {   // a PD 2.0 source: bit 23 of the 5 V PDO is reserved there, the RDO bit stays clear
        Rig r;
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.caps.spec_rev = 1;
        CHECK_EQ(plan_request(r.caps, {1, 0, 0}, 36000, false).rdo >> 22 & 1, 0u);
    }
    {   // EPR_Mode Enter carries the sink's EPR Operational PDP; Enter_Failed's reason is kept for the log and the UI
        Rig r;
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        CHECK_EQ(int(r.sink.trigger({0, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(int(r.sent.back().data[3]), int(kEprEnter));
        CHECK_EQ(int(r.sent.back().data[2]), int(kEprSinkPdpW));
        CHECK_EQ(int(r.sent.back().data[0] | r.sent.back().data[1]), 0);   // reserved bits stay zero
        r.data(kDataEprMode, std::uint32_t(kEprFailed) << 24 | 3u << 16);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::EprFailed));
        CHECK_EQ(int(r.sink.status().epr_fail), 3);
        CHECK_STR(epr_fail_name(0), "cause unknown");
        CHECK_STR(epr_fail_name(1), "cable not EPR capable");
        CHECK_STR(epr_fail_name(2), "no VCONN from source");
        CHECK_STR(epr_fail_name(3), "no EPR bit in RDO");
        CHECK_STR(epr_fail_name(4), "source busy, retry");
        CHECK_STR(epr_fail_name(5), "no EPR bit in PDO");
        CHECK_STR(epr_fail_name(9), "invalid reason");
        r.sink.trigger({0, 0, 0}, r.now); r.pump();      // a new attempt clears the old reason
        CHECK_EQ(int(r.sink.status().epr_fail), 0);
    }

    // ---- detach: everything forgotten, nothing transmitted ----
    {
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.detach();
        TxMsg m;
        CHECK_EQ(int(r.sink.take_tx(m)), 0);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        CHECK_EQ(int(r.sink.status().held), 0);
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::None));
        CHECK_EQ(int(r.sink.status().pos), 0);
        r.run(20000);
        CHECK_EQ(r.sent.size(), 1u);
    }

    // ---- Get_Sink_Cap (spec PE_SNK_Give_Sink_Cap): answered with Sink_Capabilities ----
    {
        Rig r;
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 1u);
        const auto& m = r.sent.back();
        CHECK_EQ(m.header, 0x2084);   // Sink_Capabilities, 2 objects, PD3.x, sink/UFP, id stamped by the driver
        CHECK_EQ(m.len, 8);
        const auto word = [&](int i) {
            return m.data[4 * i] | (m.data[4 * i + 1] << 8) | (m.data[4 * i + 2] << 16) | (std::uint32_t(m.data[4 * i + 3]) << 24);
        };
        CHECK_EQ(word(0), 0x0001900A);   // fixed 5 V 100 mA (first word)
        CHECK_EQ(word(1), 0xC0DC213C);   // PPS 3.3-11 V 3 A
        CHECK_EQ(int(m.hard_reset), 0);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));   // a pure answer: no state change
        r.run(2000);
        CHECK_EQ(r.sent.size(), 1u);   // nothing else, nothing repeated
    }
    {   // the header follows the revision the source announced (PD 2.0 source: rev field 1)
        Rig r;
        r.caps.spec_rev = 1;
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(r.sent.back().header, 0x2044);
    }
    {   // PD-silent legacy session: no answer (the source is never acknowledged either)
        Rig r;
        r.sink.set_gives_sink_cap(false);
        r.ctl(kCtlGetSinkCap);
        r.run(500);
        CHECK_EQ(r.sent.size(), 0u);
        r.sink.set_gives_sink_cap(true);
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 1u);
    }
    {   // a Request already queued is not lost to the answer: both go out, the contract still completes
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now);   // Request queued, not yet taken
        r.sink.on_message(Sop::Sop, make_header(kCtlGetSinkCap, 0, 2) | (1u << 8), {}, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.sent[0].header & 0x1F, kDataSinkCap);
        CHECK_EQ(r.sent[1].header & 0x1F, kDataRequest);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }
    {   // a detach drops an unsent answer
        Rig r;
        r.sink.on_message(Sop::Sop, make_header(kCtlGetSinkCap, 0, 2) | (1u << 8), {}, r.now);
        r.sink.detach();
        TxMsg m;
        CHECK_EQ(int(r.sink.take_tx(m)), 0);
    }

    // ---- Get_Sink_Cap with an override (the device twin's live proof answers as the twin) ----
    {
        Rig r;
        static const std::uint32_t twin_pdos[4] = {0x0801912C, 0x0002D0C8, 0xC0DC2164, 0x0004B0C8};   // 5 V 3 A, 9 V 2 A, PPS, 20 V 2 A
        r.sink.set_sink_cap_override(twin_pdos, 4);
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 1u);
        const auto& m = r.sent.back();
        CHECK_EQ(m.header, 0x4084);   // four objects now; the revision and role bits are the ones of the plain answer
        CHECK_EQ(m.len, 16);
        for (int i = 0; i < 4; ++i) {
            const std::uint32_t w = m.data[4 * i] | (m.data[4 * i + 1] << 8) | (m.data[4 * i + 2] << 16) | (std::uint32_t(m.data[4 * i + 3]) << 24);
            CHECK_EQ(w, twin_pdos[i]);
        }
        // the Sink_Capabilities_Extended answer stays the K2's own (a twin keeps no SKEDB)
        r.ctl(kCtlGetSinkCapExt);
        CHECK_EQ(r.sent.size(), 2u);
        // back to the K2's own words, and a detach does not clear the override (the live run owns it)
        r.sink.detach();
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 3u);
        CHECK_EQ(r.sent.back().len, 16);
        r.sink.set_sink_cap_override(nullptr, 0);
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.size(), 4u);
        CHECK_EQ(r.sent.back().header, 0x2084);
        CHECK_EQ(r.sent.back().len, 8);
        CHECK_EQ(int(r.sent.back().data[0]), 0x0A);
    }
    {   // more than seven words or none: the K2's own answer (an override is never a malformed message)
        Rig r;
        static const std::uint32_t nine[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
        r.sink.set_sink_cap_override(nine, 9);
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.back().len, 8);
        r.sink.set_sink_cap_override(nine, 0);
        r.ctl(kCtlGetSinkCap);
        CHECK_EQ(r.sent.back().len, 8);
    }

    // ---- Get_Sink_Cap_Extended (control type 22, USB PD 7.19.4): Sink_Capabilities_Extended / Not_Supported / silence ----
    skedb_declares_avs_and_pps();
    get_sink_cap_ext_is_answered_with_the_skedb_by_default();
    {   // the lab switch can still silence it
        Rig r;
        r.sink.set_sink_cap_ext_mode(SinkCapExtMode::Silent);
        r.ctl(kCtlGetSinkCapExt);
        r.run(500);
        CHECK_EQ(r.sent.size(), 0u);
    }
    skedb_answer_is_one_chunk();
    caps_after_skedb_marks_a_reannounce();
    {   // NotSupported: control message type 16, no payload
        Rig r;
        r.sink.set_sink_cap_ext_mode(SinkCapExtMode::NotSupported);
        r.ctl(kCtlGetSinkCapExt);
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(r.sent.back().header, 0x0090);
        CHECK_EQ(r.sent.back().len, 0);
    }
    {   // the header follows the revision the source announced
        Rig r;
        r.caps.spec_rev = 1;
        r.sink.set_sink_cap_ext_mode(SinkCapExtMode::NotSupported);
        r.ctl(kCtlGetSinkCapExt);
        CHECK_EQ(r.sent.back().header, 0x0050);
    }
    {   // never while the sink must not transmit (PD-silent session, inline); a detach drops an unsent answer
        Rig r;
        r.sink.set_sink_cap_ext_mode(SinkCapExtMode::Skedb);
        r.sink.set_gives_sink_cap(false);
        r.ctl(kCtlGetSinkCapExt);
        r.run(500);
        CHECK_EQ(r.sent.size(), 0u);
        r.sink.set_gives_sink_cap(true);
        r.sink.on_message(Sop::Sop, make_header(kCtlGetSinkCapExt, 0, 2) | (1u << 8), {}, r.now);
        r.sink.detach();
        TxMsg m;
        CHECK_EQ(int(r.sink.take_tx(m)), 0);
    }
    {   // a queued Request is not lost to the answer
        Rig r;
        r.sink.set_sink_cap_ext_mode(SinkCapExtMode::Skedb);
        r.sink.trigger({2, 0, 0}, r.now);
        r.sink.on_message(Sop::Sop, make_header(kCtlGetSinkCapExt, 0, 2) | (1u << 8), {}, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), 2u);
        CHECK_EQ(r.sent[0].header & 0x1F, kExtSinkCapsExt);
        CHECK_EQ(r.sent[1].header & 0x1F, kDataRequest);
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }

    // ---- EPR caps without entering EPR (USB PD R3.2 6.5.17.1 / 7.30.8): an SPR-mode sink may send EPR_Get_Source_Cap; the answer is
    // informational and is never answered with an EPR_Request ----
    {
        Rig r;
        SourceCaps info;   // where the engine decodes an informational list (never the live caps)
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);   // EPR Mode Capable
        r.sink.trigger({1, 0, 0}, r.now); r.pump();
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Busy));   // not Ready yet: no query
        r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), kExtControl);
        CHECK_EQ(int(r.sent.back().data[2]), int(kEprGetSourceCap));
        CHECK_EQ(r.sent.back().data[0], 2); CHECK_EQ(r.sent.back().data[1], 0x80);   // chunked, size 2
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Pending));
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Busy));                // one query at a time
        // the source answers with its whole list (one chunk): the engine decoded it into `info`
        info = make_caps(true); info.epr_partial = false;
        r.epr_caps_done();
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Got));
        CHECK_EQ(r.sent.size(), n0 + 1);                       // no EPR_Request, no Enter: informational only
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(r.caps.num_pdos, 6);                           // the live list is untouched
        r.run(2000);
        for (const TxMsg& m : r.sent) CHECK_EQ(int((m.header & 0x1F) == kDataEprRequest), 0);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Busy));   // the list is held: asked once
        // A source Hard Reset's new list drops the engine's copy (reset_source) but not this answer: asked again, not refused.
        info = SourceCaps{};
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Ok));
    }
    {   // a long list: the sink still asks for the next chunk, and is Got only when the engine's list is complete
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        info = make_caps(true); info.epr_partial = true;
        std::uint8_t chunk[28] = {};
        const std::uint16_t eh = 40 | (1u << 15);
        chunk[0] = eh & 0xFF; chunk[1] = eh >> 8;
        const std::size_t n0 = r.sent.size();
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 7, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n0 + 1);                        // chunk request
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Pending));
        info.epr_partial = false;
        const std::uint16_t eh1 = 40 | (1u << 11) | (1u << 15);
        chunk[0] = eh1 & 0xFF; chunk[1] = eh1 >> 8;
        r.sink.on_message(Sop::Sop, make_header(kExtEprSourceCaps, 5, 2, true) | (1u << 8), chunk, r.now);
        r.pump();
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Got));
        CHECK_EQ(r.sent.size(), n0 + 1);
    }
    for (const std::uint8_t refusal : {kCtlNotSupported, kCtlReject}) {   // a source that cannot be an EPR source
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        r.ctl(refusal);
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Refused));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::Busy));   // asked once per attach
    }
    {   // silence ends the wait
        Rig r;
        SourceCaps info;
        r.sink.bind_epr_info(&info);
        r.caps.pdos[0] = decode_pdo(0x0081912C);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.request_epr_info(r.now); r.pump();
        r.run(kEprInfoMs + 100);
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Timeout));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }
    sink_request_waits_for_our_epr_info_list();
    {   // a source without the EPR bit in PDO 1 is never asked; a detach forgets the answer
        Rig r;
        SourceCaps none;
        r.sink.bind_epr_info(&none);
        r.sink.trigger({1, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.request_epr_info(r.now)), int(Err::BadChoice));
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::None));
        // the debug ask (negative case: a charger that never advertised EPR) bypasses the gate
        CHECK_EQ(int(r.sink.request_epr_info(r.now, true)), int(Err::Ok));
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Pending));
        r.pump(); r.ctl(kCtlNotSupported);
        CHECK_EQ(int(r.sink.status().epr_info), int(EprInfo::Refused));
        Rig d;
        SourceCaps info;
        d.sink.bind_epr_info(&info);
        d.caps.pdos[0] = decode_pdo(0x0081912C);
        d.sink.trigger({1, 0, 0}, d.now); d.pump(); d.accept_and_ready();
        d.sink.request_epr_info(d.now); d.pump();
        d.ctl(kCtlNotSupported);
        d.sink.detach();
        CHECK_EQ(int(d.sink.status().epr_info), int(EprInfo::None));
    }

    // ---- Soft_Reset: the VBUS-preserving unit boundary of a self-powered run ----
    {   // a live contract is dropped with a Soft_Reset that restarts our MessageID, no Hard Reset
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        const std::size_t n0 = r.sent.size();
        r.sink.soft_reset(r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlSoftReset));
        CHECK_EQ(int(r.sent.back().restart_id), 1);
        CHECK_EQ(int(r.sent.back().hard_reset), 0);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        CHECK_EQ(int(r.sink.status().pos), 0);
        CHECK_EQ(int(r.sink.status().held), 0);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    {   // the source's Source_Capabilities after the reset reach the caller as usual; no Get_Source_Cap is needed then
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.soft_reset(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlAccept);
        r.run(200);
        r.data(kDataSourceCap, 0x0001912C);
        r.run(1000);
        CHECK_EQ(r.sent.size(), n0);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    {   // a source that stays silent after the Accept gets a Get_Source_Cap after 400 ms, once
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.soft_reset(r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        r.run(300);
        CHECK_EQ(r.sent.size(), n0);
        r.run(200);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlGetSourceCap));
        r.run(2000);
        CHECK_EQ(r.sent.size(), n0 + 1);
    }
    {   // soft_reset_pending() (the driver keeps Rd and TX up on it): from the Soft_Reset to the caps, through the silent 400 ms
        // and the Get_Source_Cap's answer window, and never longer: a source that answers nothing ends it
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.soft_reset_pending(), false);
        r.sink.soft_reset(r.now);
        CHECK_EQ(r.sink.soft_reset_pending(), true);   // before the Soft_Reset is even taken for the wire
        r.pump();
        r.run(300);
        CHECK_EQ(r.sink.soft_reset_pending(), true);
        r.run(150);
        CHECK_EQ(r.last_type(), unsigned(kCtlGetSourceCap));
        CHECK_EQ(r.sink.soft_reset_pending(), true);   // the Get_Source_Cap's answer window
        r.run(kGetCapAnswerMs + 50);
        CHECK_EQ(r.sink.soft_reset_pending(), false);
        Rig a;                                         // the caps end it at once
        a.sink.trigger({2, 0, 0}, a.now); a.pump(); a.accept_and_ready();
        a.sink.soft_reset(a.now); a.pump();
        a.ctl(kCtlAccept);
        a.run(100);
        a.data(kDataSourceCap, 0x0001912C);
        CHECK_EQ(a.sink.soft_reset_pending(), false);
    }
    {   // no GoodCRC for the Soft_Reset is never escalated: the sink stays Idle and still asks for the caps
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.soft_reset(r.now);
        TxMsg m;
        CHECK_EQ(int(r.sink.take_tx(m)), 1);
        r.sink.on_tx_result(false, r.now);
        const std::size_t n0 = r.sent.size();
        r.run(2000);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlGetSourceCap));
    }
    {   // a detach cancels the pending Get_Source_Cap
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.soft_reset(r.now); r.pump();
        r.sink.detach();
        const std::size_t n0 = r.sent.size();
        r.run(1000);
        CHECK_EQ(r.sent.size(), n0);
    }

    // ---- role swaps: DR_Swap / PR_Swap -> Reject, FR_Swap -> Not_Supported (PD 3 only), never Accept ----
    {   // DR_Swap (control 9, no data objects) is answered with Reject in the same take_tx
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlDrSwap);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlReject));
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Dr)), 1);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Pr)), 0);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Fr)), 0);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));   // the contract is untouched
        r.run(500);
        CHECK_EQ(r.sent.size(), n0 + 1);                                // answered once, nothing else
    }
    {   // type 9 WITH a data object is EPR_Request, not DR_Swap: the sink does not answer it as a swap
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        r.data(kDataEprRequest, 0x00000000);
        CHECK_EQ(r.sent.size(), n0);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Dr)), 0);
    }
    {   // PR_Swap is refused: Accept would make the partner expect the K2 to drive VBUS
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlPrSwap);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlReject));
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Pr)), 1);
    }
    {   // FR_Swap on a PD 3 contract: Not_Supported
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlFrSwap);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlNotSupported));
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Fr)), 1);
    }
    {   // FR_Swap does not exist in PD 2.0: no answer, still counted
        Rig r;
        r.caps.spec_rev = 1;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlFrSwap);
        CHECK_EQ(r.sent.size(), n0);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Fr)), 1);
        r.ctl(kCtlDrSwap);   // DR_Swap exists in PD 2.0 and is still refused
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(r.last_type(), unsigned(kCtlReject));
    }
    {   // a swap arriving while our Request is in flight does not displace it or move the state machine
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump();
        const std::size_t n0 = r.sent.size();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.ctl(kCtlDrSwap);
        CHECK_EQ(r.sent.size(), n0 + 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Requesting));
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().pos), 2);
    }
    {   // the same gate as Get_Sink_Cap: inline or PD-silent, the K2 is not the addressed sink and sends nothing
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        r.sink.set_gives_sink_cap(false);
        const std::size_t n0 = r.sent.size();
        r.ctl(kCtlDrSwap);
        r.ctl(kCtlPrSwap);
        r.ctl(kCtlFrSwap);
        CHECK_EQ(r.sent.size(), n0);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Dr)), 0);
    }
    {   // counters saturate at 255 and each swap type has its own
        Rig r;
        r.sink.trigger({2, 0, 0}, r.now); r.pump(); r.accept_and_ready();
        for (int i = 0; i < 300; i++) r.ctl(kCtlPrSwap);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Pr)), 255);
        CHECK_EQ(int(r.sink.swaps_rx(SwapKind::Dr)), 0);
    }

    // ---- review 2026-11-09, red first: a re-announce while held re-requests the held LEVEL by voltage
    // (fixed) or range (programmable), never by position ----
    {   // 15 V held at PDO 3, the source re-announces 5/9/20 V: the held level is gone, so the answer is a
        // Request for PDO 1 (5 V) - never PDO 3, which now holds 20 V (a legal but unchosen voltage) - and the
        // hold is reported lost (held off, result Aborted) once that Request is over.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();   // hold 15 V at PDO 3
        CHECK_EQ(int(r.sink.status().pos), 3); CHECK_EQ(r.sink.status().mv, 15000);
        r.caps = SourceCaps{};
        r.caps.valid = true; r.caps.spec_rev = 2; r.caps.num_pdos = 3;
        r.caps.pdos[0] = decode_pdo(0x0001912C);   // 5 V 3 A
        r.caps.pdos[1] = decode_pdo(0x0002D12C);   // 9 V 3 A
        r.caps.pdos[2] = decode_pdo(0x000640C8);   // 20 V 3 A: PDO 3 is now 20 V
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 3, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);                                      // the re-announce is answered
        CHECK_EQ(r.last_type(), unsigned(kDataRequest));
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 1);                          // PDO 1, never 20 V
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().held), 0);                              // the hold is reported lost
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::Aborted));
        CHECK_EQ(int(r.sink.status().pos), 1); CHECK_EQ(int(r.sink.status().mv), 5000);
        for (std::size_t i = n; i < r.sent.size(); ++i) {   // after the re-announce, every Request is PDO 1 (20 V sits at PDO 3 now)
            const TxMsg& m = r.sent[i];
            CHECK_EQ(int((m.header & 0x1F) == kDataRequest ? int((m.data[3] >> 4) & 7) : 9), 1);
        }
    }
    {   // the same hold, the source re-announces 5/15/20 V: 15 V moved to PDO 2, the answer is a Request for
        // PDO 2 at the new current word, and the hold stands.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump(); r.accept_and_ready();   // hold 15 V at PDO 3
        r.caps = SourceCaps{};
        r.caps.valid = true; r.caps.spec_rev = 2; r.caps.num_pdos = 3;
        r.caps.pdos[0] = decode_pdo(0x0001912C);   // 5 V 3 A
        r.caps.pdos[1] = decode_pdo(0x0004B096);   // 15 V 1.5 A: the held level at slot 2, lower current
        r.caps.pdos[2] = decode_pdo(0x000640C8);   // 20 V 3 A
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 3, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(r.last_type(), unsigned(kDataRequest));
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 2);                          // the held 15 V at its new slot
        CHECK_EQ(r.last_rdo(), rdo_fixed(2, 1500, 1500, false));             // the new, lower current word
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().held), 1);                              // the hold stands
        CHECK_EQ(int(r.sink.status().pos), 2); CHECK_EQ(int(r.sink.status().mv), 15000); CHECK_EQ(int(r.sink.status().ma), 1500);
    }
    {   // a PPS hold: the APDO moved to another slot but still covers the held voltage: re-request there
        Rig r;
        r.sink.trigger({5, 9000, 2000}, r.now); r.pump(); r.accept_and_ready();   // hold PPS 9 V at PDO 5
        CHECK_EQ(r.sink.status().pos, 5); CHECK_EQ(r.sink.status().mv, 9000);
        r.caps = make_caps();
        r.caps.num_pdos = 6;
        r.caps.pdos[5] = r.caps.pdos[4];            // the held 3.3-11 V APDO moves to PDO 6
        r.caps.pdos[4] = decode_pdo(0xC0000000u | (210u << 17) | (110u << 8) | 100u);   // an 11-21 V APDO at PDO 5: it does not cover the held 9 V
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x64, 0x21, 0xDC, 0xC0};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 6, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 6);                          // the APDO at its new slot
        CHECK_EQ(int((r.last_rdo() >> 9) & 0x1FF), 9000 / 20);               // the held 9 V target
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().held), 1); CHECK_EQ(int(r.sink.status().pos), 6); CHECK_EQ(r.sink.status().mv, 9000);
    }
    {   // a Source_Capabilities arriving in Transition while held, with no release pending, gets a Request
        // within tSenderResponse (the source Hard Resets otherwise); the source restarts negotiation, so the
        // fresh list is answered like any re-announce.
        Rig r;
        r.sink.trigger({3, 0, 0}, r.now); r.pump();                          // Request for 15 V out
        r.ctl(kCtlAccept);                                                   // Transition, held, no release
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Transition));
        const std::size_t n = r.sent.size();
        const std::uint8_t caps_bytes[4] = {0x2C, 0x91, 0x01, 0x00};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps_bytes, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), n + 1);                                      // a Request answered the caps
        CHECK_EQ(r.last_type(), unsigned(kDataRequest));
        CHECK_EQ(int((r.last_rdo() >> 28) & 7), 3);                          // the held 15 V, still at PDO 3 here
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().held), 1); CHECK_EQ(int(r.sink.status().mv), 15000);
    }

    // ---- the driver's own PDO 1 answer is marked (auto_hold); any trigger clears the mark (hardware 2026-11-11) ----
    {
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump();
        CHECK_COND(r.sink.status().held);              // held stays: the re-announce answer in Requesting needs it
        CHECK_COND(r.sink.status().auto_hold);
        CHECK_COND(!user_hold(r.sink.status()));
        CHECK_COND(!auto_own_hold(r.sink.status()));   // not settled yet
        r.accept_and_ready();
        CHECK_COND(r.sink.status().state == SinkState::Ready);
        CHECK_COND(auto_own_hold(r.sink.status()));
        CHECK_COND(!user_hold(r.sink.status()));
        CHECK_EQ(r.sink.trigger({2, 0, 0}, r.now), Err::Ok);   // a user trigger owns it now
        r.pump();
        CHECK_COND(!r.sink.status().auto_hold);
        CHECK_COND(user_hold(r.sink.status()));
        r.accept_and_ready();
        CHECK_COND(!auto_own_hold(r.sink.status()));
        CHECK_EQ(r.sink.trigger({1, 0, 0}, r.now), Err::Ok);   // a user 5 V trigger is a user hold too
        r.pump(); r.accept_and_ready();
        CHECK_COND(user_hold(r.sink.status()));
        CHECK_COND(!auto_own_hold(r.sink.status()));
    }
    {   // a finished run's leftover 5 V contract (released, not held) is the K2's own only while the driver says the run left it
        SinkStatus s{};
        s.state = SinkState::Ready; s.pos = 1; s.mv = 5000;
        CHECK_COND(run_left_hold(s, true));
        CHECK_COND(!run_left_hold(s, false));            // a user's `pd release` leaves the same shape: not the run's
        SinkStatus h = s; h.held = true;
        CHECK_COND(!run_left_hold(h, true));             // held by a trigger: a user's contract
        h.auto_hold = true;
        CHECK_COND(run_left_hold(h, true));              // the driver's own PDO 1 answer is not a user hold
        SinkStatus v = s; v.pos = 2; v.mv = 9000;
        CHECK_COND(!run_left_hold(v, true));             // above 5 V
        SinkStatus e = s; e.epr_mode = true;
        CHECK_COND(!run_left_hold(e, true));
        SinkStatus t = s; t.state = SinkState::Requesting;
        CHECK_COND(!run_left_hold(t, true));             // a negotiation in flight
    }
    {   // a refused answer leaves the mark alone; a failed attempt clears held and the mark
        Rig r;
        CHECK_EQ(r.sink.trigger({2, 0, 0}, r.now), Err::Ok);
        r.pump();
        CHECK_COND(r.sink.answer_5v(0, r.now) == Err::Busy);   // the user's Request is in flight
        CHECK_COND(!r.sink.status().auto_hold);
        Rig q;
        CHECK_EQ(q.sink.answer_5v(0, q.now), Err::Ok);
        q.pump();
        q.ctl(kCtlReject);
        CHECK_COND(!q.sink.status().held);
        CHECK_COND(!q.sink.status().auto_hold);
    }
    // ---- HID-cable loop 5 V lock (k2/core/loop_guard.hpp): every raise refused, a held level back to PDO 1 ----
    {   // Locked: fixed above 5 V, PPS above 5.5 V and EPR entry are refused and nothing goes on the wire; 5 V passes.
        Rig r;
        r.sink.set_hv_lock(true, r.now);
        CHECK_COND(r.sink.hv_lock());
        // The lock is a 5 V cap: OverCap (pd::Err has no room for a new value, see its comment).
        CHECK_EQ(r.sink.trigger({2, 0, 0}, r.now), Err::OverCap);
        CHECK_EQ(r.sink.trigger({3, 0, 0}, r.now), Err::OverCap);
        CHECK_EQ(r.sink.trigger({5, 9000, 0}, r.now), Err::OverCap);   // PPS 9 V
        CHECK_EQ(r.sink.trigger({5, 0, 0}, r.now), Err::OverCap);      // PPS at its maximum (11 V)
        CHECK_EQ(r.sink.trigger({0, 0, 0}, r.now), Err::OverCap);      // EPR entry
        CHECK_EQ(r.sink.trigger({8, 0, 0}, r.now), Err::OverCap);      // an EPR position (needs the entry first)
        r.pump();
        CHECK_EQ(r.sent.size(), 0u);
        CHECK_EQ(r.sink.trigger({5, 5500, 1000}, r.now), Err::Ok);    // PPS at 5.5 V: still vSafe5V
        r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.trigger({1, 0, 0}, r.now), Err::Ok);          // PDO 1
        r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.sink.set_hv_lock(false, r.now);                             // unlocked: raises go out again
        r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.trigger({2, 0, 0}, r.now), Err::Ok);
    }
    {   // The lock edge with a 15 V contract held: a Request for PDO 1 at once, the hold dropped.
        Rig r;
        CHECK_EQ(r.sink.trigger({3, 0, 0}, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.status().mv, 15000);
        const std::size_t before = r.sent.size();
        r.sink.set_hv_lock(true, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), before + 1);
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ((r.last_rdo() >> 28) & 7, 1);   // object position 1
        CHECK_COND(!r.sink.status().held);
        r.accept_and_ready();
        CHECK_EQ(r.sink.status().mv, 5000);
        r.sink.set_hv_lock(true, r.now);        // still locked: no second edge, nothing sent
        r.pump();
        CHECK_EQ(r.sent.size(), before + 1);
    }
    {   // The lock edge at a 5 V contract: nothing to send.
        Rig r;
        CHECK_EQ(r.sink.trigger({1, 0, 0}, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        const std::size_t before = r.sent.size();
        r.sink.set_hv_lock(true, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), before);
    }
    {   // The lock edge while a 20 V Request is in flight: PDO 1 follows right after its PS_RDY (one Request at a time).
        Rig r;
        CHECK_EQ(r.sink.trigger({4, 0, 0}, r.now), Err::Ok);
        r.pump();
        const std::size_t before = r.sent.size();
        r.sink.set_hv_lock(true, r.now);
        r.pump();
        CHECK_EQ(r.sent.size(), before);       // queued behind the Request in flight
        r.accept_and_ready();
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ((r.last_rdo() >> 28) & 7, 1);
    }
    {   // The lock edge while the EPR entry is under way: completes EPR with PDO 1 and exits cleanly.
        Rig r;
        r.caps = make_caps(true);
        CHECK_EQ(r.sink.trigger({1, 0, 0}, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        CHECK_EQ(r.sink.trigger({8, 0, 0}, r.now), Err::Ok);   // EPR 28 V: EPR_Mode Enter first
        r.pump();
        CHECK_COND(r.sink.status().state == SinkState::EprEntering);
        r.sink.set_hv_lock(true, r.now);
        CHECK_COND(!r.sink.status().held);
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done();
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        r.accept_and_ready();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.sent.back().data[3], kEprExit);
        CHECK_COND(!r.sink.status().epr_mode);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().mv), 5000);
    }
    {   // A re-announce while locked, contract at 5 V held by nobody: answered with PDO 1, never a level above 5 V.
        Rig r;
        CHECK_EQ(r.sink.trigger({1, 0, 0}, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        r.sink.set_hv_lock(true, r.now);
        const std::uint8_t caps[4] = {0x2C, 0x91, 0x01, 0};
        r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), caps, r.now);
        r.pump();
        CHECK_EQ(r.last_type(), kDataRequest);
        CHECK_EQ((r.last_rdo() >> 28) & 7, 1);
    }
    // ---- external VBUS owner (the SuperVOOC trigger raises VBUS under the K2's own 5 V contract, hardware 2026-11-12) ----
    {   // Control: without the suspension a rise above target + 10 % under the held 5 V contract is an abort (existing guard).
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        const std::size_t before = r.sent.size();
        r.sink.on_vbus(5000, r.now); r.pump(); r.run(100);   // the rise is judged against the lowest sample so far
        CHECK_EQ(r.sent.size(), before);
        r.sink.on_vbus(9000, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
        CHECK_EQ(r.sent.size(), before + 1);
    }
    {   // Suspended: VBUS anywhere from 5 V to far over the cap produces no TX and no state change, for as long as it lasts.
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        r.run(kSettleMs + 100);
        const std::size_t before = r.sent.size();
        r.sink.set_vbus_external(true, r.now);
        CHECK_COND(r.sink.vbus_external());
        for (int mv : {5000, 8000, 9000, 12000, 12000, 38000}) {
            r.sink.on_vbus(mv, r.now); r.pump(); r.run(100);
        }
        r.run(2 * kSettleMs + kDescentMaxMs);   // long enough for the Hard Reset timers and any keepalive
        r.sink.on_vbus(12000, r.now); r.pump();
        CHECK_EQ(r.sent.size(), before);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_COND(r.sink.status().held);
        // Clear while VBUS is still high and settling: the settle window applies, nothing goes out yet.
        r.sink.set_vbus_external(false, r.now);
        CHECK_COND(!r.sink.vbus_external());
        for (int mv = 12000; mv > 5000; mv -= 500) { r.sink.on_vbus(mv, r.now); r.pump(); r.run(100); }
        CHECK_EQ(r.sent.size(), before);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        // Settled at 5 V: still quiet.
        for (int i = 0; i < 40; ++i) { r.sink.on_vbus(5000, r.now); r.pump(); r.run(100); }
        CHECK_EQ(r.sent.size(), before);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        // The guard is back after the clear: a rise past the settle window aborts again.
        r.sink.on_vbus(9000, r.now); r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Aborting));
    }
    {   // Messages from the source are still handled while suspended.
        Rig r;
        CHECK_EQ(r.sink.answer_5v(0, r.now), Err::Ok);
        r.pump(); r.accept_and_ready();
        r.sink.set_vbus_external(true, r.now);
        const std::size_t before = r.sent.size();
        r.sink.on_vbus(12000, r.now); r.pump();
        CHECK_EQ(r.sent.size(), before);
        r.ctl(kCtlGetSinkCap);   // the answer to the source's question still goes out
        r.run(100);
        CHECK_EQ(r.sent.size(), before + 1);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    }

    // ---- PD Spec Check: one keep-alive kind held back (the source's timeout is the measurement), bounded, ended by a reset ----
    {   // PPS: no re-request while silenced; the silence lapses by itself at kKaSilenceMaxMs and the re-request comes back.
        Rig r;
        r.sink.trigger({6, 9100, 2000}, r.now); r.pump(); r.accept_and_ready();
        r.sink.silence_keepalive(KaSilence::Pps, r.now);
        CHECK_COND(r.sink.keepalive_silence() == KaSilence::Pps);
        const std::size_t n0 = r.sent.size();
        r.run(20000);
        CHECK_EQ(r.sent.size(), n0);
        r.run(kKaSilenceMaxMs - 20000 + 100);
        CHECK_COND(r.sent.size() > n0);
        CHECK_COND(r.sink.keepalive_silence() == KaSilence::Off);
    }
    {   // EPR contract: a PPS-kind silence keeps the EPR_KeepAlive going; an EPR-kind one stops it, and the stamp stays on the last one.
        Rig r;
        r.caps = make_caps(true);
        auto keepalives = [&r] {
            int n = 0;
            for (const TxMsg& m : r.sent)
                if ((m.header & 0x1F) == kExtControl && ((m.header >> 15) & 1) && m.data[2] == kEprKeepAlive) ++n;
            return n;
        };
        r.sink.trigger({8, 0, 0}, r.now); r.pump();          // 28 V: enter EPR first
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done();
        r.accept_and_ready();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_COND(r.sink.status().epr_mode);
        CHECK_EQ(r.sink.status().epr_ka_at, r.now);         // the PS_RDY restarts the keep-alive schedule
        r.sink.silence_keepalive(KaSilence::Pps, r.now);
        const int k0 = keepalives();
        r.run(1000);
        CHECK_COND(keepalives() >= k0 + 2);
        const std::uint32_t last = r.sink.status().epr_ka_at;
        CHECK_COND(last > r.now - 500);
        r.sink.silence_keepalive(KaSilence::Epr, r.now);
        const int k1 = keepalives();
        r.run(2000);
        CHECK_EQ(keepalives(), k1);
        CHECK_EQ(r.sink.status().epr_ka_at, last);
        r.sink.silence_keepalive(KaSilence::Off, r.now);
        r.run(500);
        CHECK_COND(keepalives() > k1);
    }
    {   // A Hard Reset from the source, a detach or a new trigger ends the silence.
        Rig r;
        r.sink.trigger({6, 9100, 2000}, r.now); r.pump(); r.accept_and_ready();
        r.sink.silence_keepalive(KaSilence::Pps, r.now);
        r.sink.on_hard_reset_rx(r.now);
        CHECK_COND(r.sink.keepalive_silence() == KaSilence::Off);
        r.sink.silence_keepalive(KaSilence::Pps, r.now);
        r.sink.detach();
        CHECK_COND(r.sink.keepalive_silence() == KaSilence::Off);
        Rig t;
        t.sink.trigger({6, 9100, 2000}, t.now); t.pump(); t.accept_and_ready();
        t.sink.silence_keepalive(KaSilence::Pps, t.now);
        t.sink.trigger({6, 9200, 2000}, t.now);
        CHECK_COND(t.sink.keepalive_silence() == KaSilence::Off);
    }
    // ---- Fix 1: Sink::release() during EprEntering / EprWaitCaps ----
    {   // Release during EprEntering (EPR_Mode(Enter) already sent): completes EPR entry with PDO 1 and exits cleanly.
        Rig r;
        r.caps = make_caps(true);
        CHECK_EQ(int(r.sink.trigger({1, 0, 0}, r.now)), int(Err::Ok));
        r.pump(); r.accept_and_ready();
        CHECK_EQ(int(r.sink.trigger({8, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprEntering));
        r.sink.release(r.now);
        CHECK_EQ(r.sink.status().held, false);
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprWaitCaps));
        CHECK_EQ(r.sink.status().epr_mode, true);
        r.epr_caps_done();
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        r.accept_and_ready();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.sent.back().data[3], kEprExit);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().mv), 5000);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    {   // Release during EprWaitCaps: answers EPR_Source_Capabilities with PDO 1 and exits EPR cleanly.
        Rig r;
        r.caps = make_caps(true);
        CHECK_EQ(int(r.sink.trigger({8, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprWaitCaps));
        r.sink.release(r.now);
        CHECK_EQ(r.sink.status().held, false);
        r.epr_caps_done();
        CHECK_EQ(r.last_type(), kDataEprRequest);
        CHECK_EQ(r.last_rdo() >> 28, 1u);
        r.accept_and_ready();
        CHECK_EQ(r.last_type(), kDataEprMode);
        CHECK_EQ(r.sent.back().data[3], kEprExit);
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().mv), 5000);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
    {   // Release during deferred EprEntering (EPR_Mode(Enter) not yet on wire): cancels immediately.
        Rig r;
        r.caps = make_caps(true);
        r.sink.on_rp(kRpTxOk, r.now);
        r.sink.on_rp(kRpTxNg, r.now);
        CHECK_EQ(int(r.sink.trigger({8, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(r.sent.size(), 0u);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::EprEntering));
        r.sink.release(r.now);
        CHECK_EQ(r.sink.status().held, false);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Idle));
        r.sink.on_rp(kRpTxOk, r.now);
        r.run(100);
        CHECK_EQ(r.sent.size(), 0u);
    }
    // ---- Fix 2: EPR_Mode(Exit) TX failure does not desync epr_mode and triggers Hard Reset ----
    {
        Rig r;
        r.caps = make_caps(true);
        r.sink.trigger({9, 21700, 5000}, r.now); r.pump();
        r.data(kDataEprMode, std::uint32_t(kEprAck) << 24);
        r.data(kDataEprMode, std::uint32_t(kEprSucceeded) << 24);
        r.epr_caps_done(); r.accept_and_ready();
        r.sink.release(r.now); r.pump();
        r.ctl(kCtlAccept);
        r.sink.on_message(Sop::Sop, make_header(kCtlPsRdy, 0, 2) | (1u << 8), {}, r.now);
        TxMsg m;
        CHECK_COND(r.sink.take_tx(m));
        CHECK_EQ(m.header & 0x1F, kDataEprMode);
        CHECK_EQ(m.data[3], kEprExit);
        CHECK_EQ(r.sink.status().epr_mode, true);  // not cleared before GoodCRC
        r.sink.on_tx_result(false, r.now);
        for (int i = 0; i < kMaxTxRetries; i++) {
            r.now += 50;
            r.sink.tick(r.now);
            CHECK_COND(r.sink.take_tx(m));
            CHECK_EQ(m.header & 0x1F, kDataEprMode);
            CHECK_EQ(m.data[3], kEprExit);
            CHECK_EQ(r.sink.status().epr_mode, true);
            r.sink.on_tx_result(false, r.now);
        }
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Failed));
        CHECK_EQ(int(r.sink.status().result), int(SinkResult::TxFailed));
        CHECK_EQ(r.sink.status().epr_mode, false);
        CHECK_EQ(int(r.sink.status().hard_resets), 1);
        CHECK_COND(r.sink.take_tx(m));
        CHECK_COND(m.hard_reset);
    }
    // ---- Fix 3: update_rev() treats reserved spec_rev == 3 as PD 3.x (>= 2) ----
    {
        Rig r;
        r.caps.valid = true;
        r.caps.spec_rev = 3;
        CHECK_EQ(int(r.sink.trigger({1, 0, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ((r.sent.back().header >> 6) & 3u, 2u);
    }
    an_answer_before_the_request_is_out_is_the_questions();
    a_vdm_reply_in_the_slot_does_not_hide_the_answer();
    a_vdm_beside_the_caps_costs_no_request();
    only_the_answer_to_a_list_is_marked();
    a_vdm_beside_our_own_request_costs_neither();
    a_ps_rdy_after_a_lost_accept_makes_the_contract();
    nothing_replaces_an_unsent_reset();
    an_answer_between_the_tries_keeps_the_retransmission();
    an_answer_cancels_the_repeat();
    the_accept_timer_starts_with_the_send();
    nothing_replaces_the_accept_of_a_soft_reset();
    the_chains_get_source_cap_waits_behind_a_request();
    a_chunked_list_supersedes_the_unsent_epr_request();
    variable_and_battery_pdo_plan_and_decode();
    qc_svid_latches_and_clears();
    soft_reset_stamps_tx_and_accept_us();
    an_alert_asks_one_get_status();
    repeated_alerts_ask_once_a_second();
    an_alert_during_a_request_waits();
    alerts_that_send_nothing();
    a_refused_or_silent_alert_status_is_recorded();
    return test_report("test_pd_sink");
}
