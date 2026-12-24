// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the vendor question inside the PD sink: who is asked and when, what ends it, and what it never holds back.
#include <array>
#include <cstdint>
#include <vector>

#include "k2/chargertest/le_bytes.hpp"
#include "k2/pd/pd_sink.hpp"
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

const std::array<std::uint32_t, 2> kMotoList = {0xFF00A042u, 0x22B80000u}, kRtdcList = {0xFF00A042u, 0x29CF0000u};

void list(Rig& r, std::span<const std::uint32_t> svids, bool free = true) {
    send_vdm(r.sink, svids, r.now);
    r.sink.set_vendor_free(free);
}
bool sent(const Rig& r, std::size_t i, std::uint32_t word) {
    return i < r.sent.size() && (r.sent[i].header & 0x1F) == kMsgVendorDefined && tx_word(r.sent[i], 0) == word;
}
bool requested(const Rig& r) {
    for (const TxMsg& m : r.sent) if ((m.header & 0x1F) == kDataRequest && m.len) return true;
    return false;
}
vauth::End result(const Rig& r) { return r.sink.vendor().result(); }

void test_login_then_a_fresh_list() {
    Rig r;
    list(r, kRtdcList);
    r.run(60);
    CHECK_EQ(sent(r, 0, 0x29CFA003u), true);
    send_vdm(r.sink, std::array{0x29CFA043u, rtdc::kModeVal}, r.now);
    r.run(60);
    CHECK_EQ(sent(r, 1, 0x29CFA104u), true);
    send_vdm(r.sink, std::array{0x29CFA144u}, r.now);
    r.run(60);
    send_vdm(r.sink, std::array{0x29CF8050u, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), 0x55667788u}, r.now);
    r.run(60);
    CHECK_EQ(sent(r, 3, rtdc::kPd3TxHdr), true);
    send_vdm(r.sink, std::array{0x29CF8050u, rtdc::kUnlockOk}, r.now);
    r.run(60);
    CHECK_EQ(r.sent.size(), std::size_t(5));
    CHECK_EQ(r.sent[4].header & 0x1Fu, kCtlGetSourceCap);
    CHECK_EQ(int(result(r)), int(vauth::End::Unlocked));
    r.run(3000);                                                  // a charger that never sends the list: the window ends
    CHECK_EQ(int(r.sink.request_source_caps(r.now)), int(Err::Ok));
}

void test_motorola_rating() {
    Rig r;
    list(r, kMotoList);
    r.run(60);
    CHECK_EQ(sent(r, 0, moto::kCapReq), true);
    send_vdm(r.sink, std::array{moto::kCapAck, moto::kMotoMagic, 0x30363841u}, r.now);
    r.run(200);
    CHECK_EQ(r.sent.size(), std::size_t(moto::kHasPrivKeys ? 2 : 1));   // no key in the build: the rating and nothing more
    if (!moto::kHasPrivKeys) CHECK_EQ(int(result(r)), int(vauth::End::ReadOnly));
}

void test_only_when_free_and_ours() {
    Rig held;
    list(held, kMotoList, false);
    held.run(1000);
    CHECK_EQ(held.sent.size(), std::size_t(0));
    Rig inl;                                                      // a sink behind the K2, or a passive one
    inl.sink.set_gives_sink_cap(false);
    inl.sink.set_answers_sop(false);
    list(inl, kMotoList);
    inl.run(1000);
    CHECK_EQ(inl.sent.size(), std::size_t(0));
    Rig mi;                                                       // Xiaomi's own chain goes alone
    list(mi, std::array{0xFF00A042u, 0x271722B8u});
    mi.run(3000);
    CHECK_EQ(int(mi.sink.vendor().kind()), int(vauth::Kind::None));
    Rig other;                                                    // names on the Link page, nothing on the wire
    list(other, std::array{0xFF00A042u, 0x413C17EFu, 0x0B0505ACu, 0x22D9FF01u});
    other.run(1000);
    CHECK_EQ(other.sent.size(), std::size_t(0));
}

// Every way a charger says no: one message, no Hard Reset, the 5 V contract stands, no second question.
void test_a_no_is_a_no() {
    for (int how = 0; how < 5; how++) {
        Rig r;
        list(r, how == 4 ? std::span<const std::uint32_t>(kRtdcList) : std::span<const std::uint32_t>(kMotoList));
        r.run(60);
        CHECK_EQ(r.sent.size(), std::size_t(1));
        if (how == 1) r.ctl(kCtlNotSupported);
        if (how == 2) r.ctl(kCtlReject);
        if (how == 3) send_vdm(r.sink, std::array{0x22B8A081u}, r.now);
        if (how == 4) send_vdm(r.sink, std::array{0x29CFA083u}, r.now);
        CHECK_EQ(int(result(r)), int(how ? vauth::End::Refused : vauth::End::Running));
        CHECK_EQ(r.sink.status().rejects_rx, std::uint16_t(0));   // no Request was refused
        r.run(1000);
        if (how == 0) CHECK_EQ(int(result(r)), int(vauth::End::NoAnswer));
        list(r, kMotoList);
        list(r, kRtdcList);
        r.run(5000);
        CHECK_EQ(r.sent.size(), std::size_t(1));
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(r.sink.status().hard_resets, std::uint16_t(0));
        if (how == 0) {   // the answer comes after all: not refused with a message of ours, and nothing goes on
            send_vdm(r.sink, std::array{moto::kCapAck, moto::kMotoMagic, 0x30363841u}, r.now);
            r.run(200);
            CHECK_EQ(r.sent.size(), std::size_t(1));
        }
    }
}

void test_a_hard_reset_ends_it_for_the_attach() {
    Rig r;
    list(r, kMotoList);
    r.run(60);
    r.sink.on_hard_reset_rx(r.now);
    CHECK_EQ(int(result(r)), int(vauth::End::Reset));
    r.sent.clear();
    CHECK_EQ(r.sink.take_resume(), true);                         // the driver asks for 5 V again on the next list
    CHECK_EQ(int(r.sink.trigger({1, 0, 0}, r.now)), int(Err::Ok));
    r.pump();
    CHECK_EQ(requested(r), true);
    r.ctl(kCtlAccept);
    r.ctl(kCtlPsRdy);
    CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
    r.sent.clear();
    list(r, kMotoList);
    r.run(4000);
    CHECK_EQ(r.sent.size(), std::size_t(0));
    r.sink.detach();
    CHECK_EQ(int(r.sink.vendor().kind()), int(vauth::Kind::None));   // the next charger is asked
}

// A Request waits only for an answer that is out, never for the whole chain; the chain waits while it is negotiated.
void test_a_request_is_not_held_by_the_chain() {
    Rig r;
    list(r, kRtdcList);
    r.run(60);
    CHECK_EQ(r.sink.chain_active(r.now), true);
    CHECK_EQ(int(r.sink.trigger({2, 9000, 0}, r.now)), int(Err::Ok));
    r.run(100);
    CHECK_EQ(requested(r), false);                                // the answer is still out
    send_vdm(r.sink, std::array{0x29CFA043u, rtdc::kModeVal}, r.now);
    r.run(20);
    CHECK_EQ(requested(r), true);
    const std::size_t n = r.sent.size();
    r.run(60);
    CHECK_EQ(r.sent.size(), n);
    r.ctl(kCtlAccept);
    r.run(200);
    CHECK_EQ(r.sent.size(), n);
    r.ctl(kCtlPsRdy);
    r.run(60);
    CHECK_EQ(sent(r, n, 0x29CFA104u), true);
    Rig s;                                                        // no answer at all: the window's end lets it go
    list(s, kMotoList);
    s.run(60);
    CHECK_EQ(int(s.sink.trigger({2, 9000, 0}, s.now)), int(Err::Ok));
    s.run(vauth::kAnswerMs + 20);
    CHECK_EQ(requested(s), true);
}

// The charger's own re-announce is answered at once, a question out or not (tSenderResponse).
void test_a_reannounce_is_answered_at_once() {
    Rig r;
    list(r, kMotoList);
    r.run(60);
    r.sent.clear();
    r.sink.on_message(Sop::Sop, make_header(kDataSourceCap, 1, 2) | (1u << 8), std::array<std::uint8_t, 4>{0x2C, 0x91, 0x01, 0x08}, r.now);
    r.pump();
    CHECK_EQ(requested(r), true);
}

// The question is out and the user asks 9 V: the Request waits, so what the charger answers now is the question's answer. The Request
// follows at once and is not counted as refused.
void test_an_answer_while_the_request_waits_is_the_questions() {
    for (const std::uint8_t no : {kCtlReject, kCtlNotSupported, kCtlWait}) {
        Rig r(no == kCtlReject ? 1 : 2);
        const std::uint8_t rev = no == kCtlReject ? 1 : 2;
        list(r, kMotoList);
        r.run(60);
        CHECK_EQ(int(r.sink.trigger({2, 9000, 0}, r.now)), int(Err::Ok));
        r.pump();
        CHECK_EQ(requested(r), false);
        r.ctl(no, rev);
        CHECK_EQ(int(result(r)), int(vauth::End::Refused));
        r.run(50);
        CHECK_EQ(requested(r), true);
        CHECK_EQ(int(r.sink.status().rejects_rx) + int(r.sink.status().waits_rx), 0);
        r.ctl(kCtlAccept, rev);
        r.ctl(kCtlPsRdy, rev);
        CHECK_EQ(int(r.sink.status().state), int(SinkState::Ready));
        CHECK_EQ(int(r.sink.status().mv), 9000);
        CHECK_EQ(int(r.sink.status().hard_resets), 0);
    }
}

// Only the source's own list, heard on a contract of the K2's, names whom to ask: a passive K2 also hears a phone's list, and a list
// from before its contract may be another charger's.
void test_only_the_sources_own_list_counts() {
    for (const bool source : {false, true}) {
        SourceCaps caps = make_caps_5v();
        Sink s;
        s.bind(&caps);
        s.set_cap_mv(36000);
        s.set_proactive_discover(false);
        s.on_rp(2, 1000);
        const auto hear = [&](std::array<std::uint32_t, 2> l, std::uint32_t now) {
            std::array<std::uint8_t, 28> b{};
            for (std::size_t i = 0; i < l.size(); i++) k2::le::put32(&b[4 * i], l[i]);
            s.on_message(Sop::Sop, std::uint16_t(make_header(kMsgVendorDefined, 2, 2) | (source ? 1u << 8 : 0u)), b, now);
        };
        const auto ctl = [&](std::uint8_t t, std::uint32_t now) { s.on_message(Sop::Sop, make_header(t, 0, 2) | (1u << 8), {}, now); };
        std::uint32_t now = 1000;
        unsigned vdms = 0;
        const auto run = [&](unsigned ms) {
            for (unsigned i = 0; i < ms; i += 10) {
                s.tick(now += 10);
                for (TxMsg m; s.take_tx(m); s.on_tx_result(true, now)) vdms += (m.header & 0x1F) == kMsgVendorDefined;
            }
        };
        hear({0xFF00A042u, 0x271722B8u}, now);                      // passive: no contract of ours
        hear({0xFF00A042u, 0x22B80000u}, now);
        CHECK_EQ(s.status().xiaomi_svid, source);                   // shown while passive, when the source said it
        CHECK_EQ(int(s.trigger({1, 0, 0}, now)), int(Err::Ok));
        run(10);
        ctl(kCtlAccept, now);
        ctl(kCtlPsRdy, now);
        s.set_vendor_free(true);
        CHECK_EQ(s.status().xiaomi_svid, false);
        run(3000);
        CHECK_EQ(vdms, 0u);
        CHECK_EQ(int(s.vendor().kind()), int(vauth::Kind::None));
        hear({0xFF00A042u, 0x22B80000u}, now);                      // on the contract
        run(100);
        CHECK_EQ(vdms, source ? 1u : 0u);
    }
}

}  // namespace

int main() {
    test_an_answer_while_the_request_waits_is_the_questions();
    test_only_the_sources_own_list_counts();
    test_login_then_a_fresh_list();
    test_motorola_rating();
    test_only_when_free_and_ours();
    test_a_no_is_a_no();
    test_a_hard_reset_ends_it_for_the_attach();
    test_a_request_is_not_held_by_the_chain();
    test_a_reannounce_is_answered_at_once();
    return test_report("test_pd_sink_vendor");
}
