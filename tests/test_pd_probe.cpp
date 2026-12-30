// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the charger-card source probe (k2/pd/pd_probe.hpp): the message order, answers decoded by the real
// Engine, and the paths where the charger NAKs or stays silent (never retried, under one second in total).
#include <cstring>
#include <vector>

#include "k2/pd/pd_probe.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

struct Rig {
    Probe p;
    Engine eng;
    std::uint32_t now = 5000;
    std::vector<TxMsg> sent;
    void start(std::uint8_t rev = 2) { p.start(rev, now); }
    // One 10 ms tick; true when a message went out (and was GoodCRC'd).
    bool step(bool tx_ok = true) {
        p.tick(now, true);
        TxMsg m;
        bool out = false;
        if (p.take_tx(m)) { sent.push_back(m); p.on_tx_result(tx_ok, now); out = true; }
        now += 10;
        return out;
    }
    bool next(unsigned limit_ms = 1000) {
        for (unsigned t = 0; t < limit_ms; t += 10) if (step()) return true;
        return false;
    }
    void deliver(Sop sop, std::uint16_t header, const std::uint8_t* d, std::size_t n) {
        eng.on_message(sop, header, {d, n}, 1);
        p.on_message(sop, header, {d, n}, now);
    }
    // Discover Identity response: ctype 1 = ACK (ID header with VID, cert, product VDO with PID), 2 = NAK.
    void identity(std::uint8_t ctype, std::uint16_t vid, std::uint16_t pid) {
        std::uint8_t d[16] = {std::uint8_t(0x01 | (ctype << 6)), 0xA0, 0x00, 0xFF};
        const unsigned n = ctype == 1 ? 4 : 1;
        if (ctype == 1) {
            d[4] = std::uint8_t(vid); d[5] = std::uint8_t(vid >> 8); d[7] = 0x40;   // ID header: UFP, VID
            d[12] = 0; d[13] = 0; d[14] = std::uint8_t(pid); d[15] = std::uint8_t(pid >> 8);   // product VDO
        }
        deliver(Sop::Sop, make_header(kMsgVendorDefined, ctype == 1 ? 4 : 1, 2), d, 4 * n);
    }
    void ext(std::uint8_t type, const std::uint8_t* data, std::size_t size) {
        std::uint8_t d[32] = {};
        d[0] = std::uint8_t(size); d[1] = 0x80;   // chunked, chunk 0
        std::memcpy(d + 2, data, size);
        const std::size_t len = (2 + size + 3) & ~std::size_t(3);
        deliver(Sop::Sop, std::uint16_t(0x8000 | ((len / 4) << 12) | (2u << 6) | type), d, len);
    }
    void control(std::uint8_t type) { deliver(Sop::Sop, make_header(type, 0, 2), nullptr, 0); }
};

// MIDB: VID 0x291A, PID 0x0102, "Anker Innovations" (17 chars, as a first chunk carries up to 22).
const std::uint8_t kMidb[4 + 17] = {0x1A, 0x29, 0x02, 0x01, 'A', 'n', 'k', 'e', 'r', ' ', 'I', 'n', 'n', 'o', 'v', 'a', 't', 'i', 'o', 'n', 's'};
// SCEDB: VID 0x2717, PID 0x4321, PDP 67 W.
const std::uint8_t kScedb[24] = {0x17, 0x27, 0x21, 0x43, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 67};

void test_messages_in_order() {
    Rig r; r.start();
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[0].header & 0x1F, kMsgVendorDefined);
    CHECK_EQ(r.sent[0].len, 4);
    CHECK_EQ(r.sent[0].data[0], 0x01);          // structured Discover Identity request
    CHECK_EQ(r.sent[0].data[1], 0xA0);          // structured, VDM 2.0
    CHECK_EQ(r.sent[0].data[2], 0x00);          // PD SID 0xFF00
    CHECK_EQ(r.sent[0].data[3], 0xFF);
    r.identity(1, 0x291A, 0x0102);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[1].header & 0x1F, kExtGetManufacturerInfo);
    CHECK_EQ((r.sent[1].header >> 15) & 1, 1);  // extended
    CHECK_EQ((r.sent[1].header >> 12) & 7, 1);  // one data object
    CHECK_EQ(r.sent[1].data[0], 2);             // ext header 0x8002: chunked, chunk 0, 2 data bytes (no padding: 2 + 2 = 4)
    CHECK_EQ(r.sent[1].data[1], 0x80);          // chunked, as every extended message the K2 sends (no unchunked support)
    CHECK_EQ(r.sent[1].data[2], 0);             // target: the port
    CHECK_EQ(r.sent[1].data[3], 0);
    r.ext(kExtManufacturerInfo, kMidb, sizeof kMidb);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[2].header & 0x1F, kCtlGetSourceCapExt);
    CHECK_EQ(r.sent[2].len, 0);
    r.ext(kExtSourceCapsExt, kScedb, sizeof kScedb);
    CHECK_EQ(r.p.status().state == ProbeState::Done, true);
    CHECK_EQ(r.p.status().ok_mask, 7);
    CHECK_EQ(r.p.status().skipped_mask, 0);
}

void test_decode_answers() {
    Rig r; r.start();
    r.next(); r.identity(1, 0x291A, 0x0102);
    r.next(); r.ext(kExtManufacturerInfo, kMidb, sizeof kMidb);
    r.next(); r.ext(kExtSourceCapsExt, kScedb, sizeof kScedb);
    SourceCaps caps;
    const auto res = probe_result(r.p.status(), r.eng.vdm, r.eng.ext, caps);
    CHECK_EQ(res.vid, 0x291A);                   // Discover Identity wins over Mfr info and Cap_Ext
    CHECK_EQ(res.pid, 0x0102);
    CHECK_EQ(res.pdp_w, 67);                     // Source_Cap_Extended PDP
    CHECK_STR(res.mfr, "Anker Innova");          // first 12 characters
}

void test_vid_falls_back_to_mfr_then_caps_ext() {
    Rig r; r.start();
    r.next(); r.identity(2, 0, 0);               // NAK
    r.next(); r.ext(kExtManufacturerInfo, kMidb, sizeof kMidb);
    r.next(); r.ext(kExtSourceCapsExt, kScedb, sizeof kScedb);
    SourceCaps caps;
    auto res = probe_result(r.p.status(), r.eng.vdm, r.eng.ext, caps);
    CHECK_EQ(res.vid, 0x291A); CHECK_EQ(res.pid, 0x0102);
    Rig q; q.start();
    q.next(); q.identity(2, 0, 0);
    q.next(); q.control(kCtlNotSupported);
    q.next(); q.ext(kExtSourceCapsExt, kScedb, sizeof kScedb);
    res = probe_result(q.p.status(), q.eng.vdm, q.eng.ext, caps);
    CHECK_EQ(res.vid, 0x2717); CHECK_EQ(res.pid, 0x4321);
    CHECK_STR(res.mfr, "");
}

void test_placeholder_vids_are_unknown() {
    Rig r; r.start();
    r.next(); r.identity(1, 0xFFFF, 0xFFFF);
    r.next(); r.ext(kExtManufacturerInfo, kMidb, sizeof kMidb);
    r.next(); r.ext(kExtSourceCapsExt, kScedb, sizeof kScedb);
    SourceCaps caps;
    const auto res = probe_result(r.p.status(), r.eng.vdm, r.eng.ext, caps);
    CHECK_EQ(res.vid, 0x291A);                   // FFFF skipped, next source used
    Rig q; q.start();
    q.next(); q.identity(1, 0xFFFF, 0xFFFF);
    q.next(); q.control(kCtlNotSupported);
    q.next(); q.control(kCtlNotSupported);
    const auto none = probe_result(q.p.status(), q.eng.vdm, q.eng.ext, caps);
    CHECK_EQ(none.vid, 0); CHECK_EQ(none.pid, 0);
}

void test_pdp_falls_back_to_largest_pdo() {
    Rig r; r.start();
    SourceCaps caps;
    caps.valid = true; caps.num_pdos = 3;
    caps.pdos[0] = decode_pdo(((100u) << 10) | 300);          // 5 V 3 A
    caps.pdos[1] = decode_pdo(((400u) << 10) | 325);          // 20 V 3.25 A = 65 W
    caps.pdos[2] = decode_pdo(0xc0000000 | (110u << 17) | (50u << 8) | 64);   // PPS 11 V 3.2 A = 35 W
    ProbeStatus none;
    CHECK_EQ(probe_result(none, r.eng.vdm, r.eng.ext, caps).pdp_w, 65);
    caps.valid = false;
    CHECK_EQ(probe_result(none, r.eng.vdm, r.eng.ext, caps).pdp_w, 0);
}

// An EPR charger's card is named after its EPR power: the SCEDB PDP (byte 23) is the SPR rating, the EPR PDP (byte 24) and the
// EPR offers (positions 8 on) can be higher. An SPR-only charger reads as before.
void test_pdp_of_an_epr_charger() {
    SourceCaps caps;
    caps.valid = true; caps.num_pdos = 9;
    caps.pdos[0] = decode_pdo((100u << 10) | 300);            // 5 V 3 A
    caps.pdos[1] = decode_pdo((400u << 10) | 500);            // 20 V 5 A = 100 W
    caps.pdos[2] = decode_pdo(0xc0000000 | (210u << 17) | (33u << 8) | 100);   // PPS 3.3-21 V 5 A
    caps.pdos[7] = decode_pdo((560u << 10) | 500);            // EPR 28 V 5 A = 140 W
    caps.pdos[8] = decode_pdo(0xd0000000 | (280u << 17) | (150u << 8) | 140);  // EPR AVS 15-28 V 140 W
    std::uint8_t scedb[25] = {0x17, 0x27, 0x21, 0x43, 0, 0, 0, 0, 1, 2};
    scedb[23] = 100;                                           // SPR PDP only, no EPR rating
    Rig r; r.start();
    r.next(); r.identity(2, 0, 0);
    r.next(); r.control(kCtlNotSupported);
    r.next(); r.ext(kExtSourceCapsExt, scedb, 24);
    CHECK_EQ(probe_result(r.p.status(), r.eng.vdm, r.eng.ext, caps).pdp_w, 140);   // the EPR offers outrank the SPR PDP
    SourceCaps spr = caps;
    spr.num_pdos = 3; spr.pdos[7] = {}; spr.pdos[8] = {};
    CHECK_EQ(probe_result(r.p.status(), r.eng.vdm, r.eng.ext, spr).pdp_w, 100);    // SPR list: the SPR PDP, as before
    scedb[24] = 140;                                           // the EPR PDP, read while the list is SPR (no EPR entry)
    Rig q; q.start();
    q.next(); q.identity(2, 0, 0);
    q.next(); q.control(kCtlNotSupported);
    q.next(); q.ext(kExtSourceCapsExt, scedb, 25);
    CHECK_EQ(probe_result(q.p.status(), q.eng.vdm, q.eng.ext, spr).pdp_w, 140);
    ProbeStatus none;                                          // no SCEDB: the largest offer, EPR ones included
    CHECK_EQ(probe_result(none, q.eng.vdm, q.eng.ext, caps).pdp_w, 140);
    scedb[23] = 67; scedb[24] = 0;                             // an SPR charger claiming less than its largest offer keeps its claim
    Rig s; s.start();
    s.next(); s.identity(2, 0, 0);
    s.next(); s.control(kCtlNotSupported);
    s.next(); s.ext(kExtSourceCapsExt, scedb, 24);
    CHECK_EQ(probe_result(s.p.status(), s.eng.vdm, s.eng.ext, spr).pdp_w, 67);
}

void test_nak_skips_without_retry() {
    Rig r; r.start();
    r.next(); r.identity(2, 0, 0);               // NAK: skipped, the next message goes out at once
    CHECK_EQ(r.p.status().skipped_mask, 1);
    CHECK_EQ(r.next(20), true);
    CHECK_EQ(r.sent.size(), 2u);
    r.control(kCtlNotSupported);                 // Get_Manufacturer_Info refused
    CHECK_EQ(r.next(20), true);
    CHECK_EQ(r.sent[2].header & 0x1F, kCtlGetSourceCapExt);
    r.control(kCtlReject);
    CHECK_EQ(r.p.status().state == ProbeState::Done, true);
    CHECK_EQ(r.p.status().ok_mask, 0);
    CHECK_EQ(r.sent.size(), 3u);                 // exactly one try per step
}

// What the same attach already answered is not asked again; its outcome and VDOs stand in the status. Anything else is asked as before.
void test_known_answers_are_not_asked_again() {
    const std::array<std::uint32_t, 3> vdos{0x05C02717, 0, 0x43210000};
    Rig r;
    r.p.start(2, r.now, probe_bit(ProbeStep::Identity) | probe_bit(ProbeStep::CapsExt), vdos);
    CHECK_EQ(r.p.running(), true);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(int(r.p.status().step), int(ProbeStep::MfrInfo));
    r.control(kCtlNotSupported);
    CHECK_EQ(int(r.p.status().state), int(ProbeState::Done));
    CHECK_EQ(int(r.p.status().ok_mask), 5); CHECK_EQ(int(r.p.status().skipped_mask), 2);
    CHECK_EQ(int(r.p.status().id), int(IdOut::Ack)); CHECK_EQ(int(r.p.status().id_n), 3);
    CHECK_EQ(r.p.status().id_vdo[2], 0x43210000u);
    r.p.start(2, r.now, 7, vdos);   // nothing left to ask
    CHECK_EQ(int(r.p.status().state), int(ProbeState::Done));
    r.p.start(2, r.now, 0, vdos);
    CHECK_EQ(int(r.p.status().ok_mask), 0); CHECK_EQ(int(r.p.status().id), int(IdOut::None)); CHECK_EQ(int(r.p.status().id_n), 0);

    VdmInfo vdm; ExtInfo ext; SourceCaps caps, epr;
    CHECK_EQ(int(known_steps(vdm, ext, caps, epr)), 0);   // unanswered or refused at START: all asked
    vdm.identity.valid = true; ext.caps_ext.valid = true; ext.caps_ext.pdp_w = 65;
    caps.valid = true; caps.num_pdos = 2; caps.pdos[0] = decode_pdo((100u << 10) | 300); caps.pdos[1] = decode_pdo((400u << 10) | 325);
    CHECK_EQ(int(known_steps(vdm, ext, caps, epr)), 5);
    caps.pdos[1] = decode_pdo((400u << 10) | 500);        // 100 W offered over a 65 W claim: asked again
    CHECK_EQ(int(known_steps(vdm, ext, caps, epr)), 1);
    ext.caps_ext.pdp_w = 100;
    epr.valid = true; epr.num_pdos = 8; epr.pdos[7] = decode_pdo((560u << 10) | 500);   // 28 V 5 A
    CHECK_EQ(int(known_steps(vdm, ext, caps, epr)), 1);
    ext.caps_ext.epr_pdp_w = 140;
    CHECK_EQ(int(known_steps(vdm, ext, caps, epr)), 5);
}
void test_silent_source_finishes_under_a_second() {
    Rig r; r.start();
    const std::uint32_t t0 = r.now;
    while (r.p.running() && r.now - t0 < 5000) r.step();
    CHECK_EQ(r.p.status().state == ProbeState::Done, true);
    CHECK_EQ(r.now - t0 <= 1000, true);
    CHECK_EQ(r.sent.size(), 3u);                 // asked each once, never retried
    CHECK_EQ(r.p.status().ok_mask, 0);
    CHECK_EQ(r.p.status().skipped_mask, 7);
}

void test_tx_failure_skips_the_step() {
    Rig r; r.start();
    r.step(false);                               // Discover Identity: no GoodCRC
    CHECK_EQ(r.p.status().skipped_mask, 1);
    CHECK_EQ(r.p.status().step == ProbeStep::MfrInfo, true);
}

void test_pd2_source_only_gets_identity() {
    Rig r; r.start(1);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[0].header & 0x1F, kMsgVendorDefined);
    CHECK_EQ(r.sent[0].data[1], 0x80);           // VDM 1.0 header for PD 2.0
    r.identity(1, 0x05AC, 0x7108);
    CHECK_EQ(r.p.status().state == ProbeState::Done, true);
    CHECK_EQ(r.p.status().skipped_mask, probe_bit(ProbeStep::MfrInfo) | probe_bit(ProbeStep::CapsExt));
    CHECK_EQ(r.next(100), false);
}

void test_abort_and_foreign_traffic() {
    Rig r; r.start();
    r.next();
    r.deliver(Sop::SopP, make_header(kMsgVendorDefined, 1, 2), (const std::uint8_t*)"\x41\xA0\x00\xFF", 4);   // cable, not us
    CHECK_EQ(r.p.status().ok_mask, 0);
    r.p.abort();
    CHECK_EQ(r.p.running(), false);
    CHECK_EQ(r.next(100), false);
}

// Every way the Discover Identity step ends is its own outcome; an ACK keeps this probe's own VDOs (never the engine's older ones).
void test_identity_outcomes() {
    Rig a; a.start();
    a.next(); a.identity(1, 0x291A, 0x0102);
    CHECK_EQ(int(a.p.status().id), int(IdOut::Ack));
    CHECK_EQ(a.p.status().id_n, 3);
    CHECK_EQ(a.p.status().id_vdo[0], 0x4000291Au);               // ID header as sent
    CHECK_EQ(a.p.status().id_vdo[2], 0x01020000u);               // Product VDO: PID 31:16
    a.next(); a.control(kCtlNotSupported);                        // a later step's refusal leaves the Identity outcome alone
    CHECK_EQ(int(a.p.status().id), int(IdOut::Ack));
    struct { void (*f)(Rig&); IdOut want; } cases[] = {
        {[](Rig& r) { r.identity(2, 0, 0); }, IdOut::Nak},
        {[](Rig& r) { r.identity(3, 0, 0); }, IdOut::Busy},
        {[](Rig& r) { r.control(kCtlNotSupported); }, IdOut::NotSupported},
        {[](Rig& r) { r.control(kCtlReject); }, IdOut::Reject},
        {[](Rig& r) { r.control(kCtlWait); }, IdOut::Wait},
        {[](Rig& r) { for (int i = 0; i < 40; ++i) r.step(); }, IdOut::NoReply},
        {[](Rig& r) { r.p.abort(IdOut::Reset); }, IdOut::Reset},   // the driver's hard reset / detach
        {[](Rig& r) { r.p.abort(); }, IdOut::Stopped},             // the run ended the probe
    };
    for (const auto& c : cases) {
        Rig r; r.start();
        r.next();
        c.f(r);
        CHECK_EQ(int(r.p.status().id), int(c.want));
        CHECK_EQ(r.p.status().id_n, 0);
    }
    Rig t; t.start();
    t.step(false);
    CHECK_EQ(int(t.p.status().id), int(IdOut::TxFail));
    Rig s; s.start();                                             // never sent (a busy line) until the probe's time is up
    for (int i = 0; i < 100; ++i) { s.p.tick(s.now, false); s.now += 10; }
    CHECK_EQ(int(s.p.status().id), int(IdOut::NoReply));
    Rig d; d.start();                                             // a reset after the ACK keeps the ACK
    d.next(); d.identity(1, 0x291A, 0x0102);
    d.p.abort(IdOut::Reset);
    CHECK_EQ(int(d.p.status().id), int(IdOut::Ack));
    CHECK_EQ(d.p.status().id_n, 3);
}

void test_resolve_vid_pid_helper() {
    CHECK_EQ(real_vid(0x0000), false);
    CHECK_EQ(real_vid(0xFFFF), false);
    CHECK_EQ(real_vid(0x291A), true);

    Identity id;
    ExtInfo ext;
    CHECK_EQ(resolve_vid_pid(id, ext).valid(), false);

    // SCEDB fallback when neither Identity nor Mfr is valid.
    ext.caps_ext.valid = true;
    ext.caps_ext.vid = 0x2717;
    ext.caps_ext.pid = 0x4321;
    auto vp = resolve_vid_pid(id, ext);
    CHECK_EQ(vp.valid(), true);
    CHECK_EQ(vp.vid, 0x2717);
    CHECK_EQ(vp.pid, 0x4321);

    // Mfr wins over SCEDB, even when Identity has 0xFFFF placeholder.
    id.valid = true;
    id.vid = 0xFFFF;
    id.pid = 0xFFFF;
    ext.mfr.valid = true;
    ext.mfr.vid = 0x291A;
    ext.mfr.pid = 0x0102;
    vp = resolve_vid_pid(id, ext);
    CHECK_EQ(vp.vid, 0x291A);
    CHECK_EQ(vp.pid, 0x0102);

    // Real Identity wins over both.
    id.vid = 0x05AC;
    id.pid = 0x7108;
    vp = resolve_vid_pid(id, ext);
    CHECK_EQ(vp.vid, 0x05AC);
    CHECK_EQ(vp.pid, 0x7108);

    // Placeholder Mfr falls back to SCEDB.
    id.valid = false;
    ext.mfr.vid = 0x0000;
    ext.mfr.pid = 0x0000;
    vp = resolve_vid_pid(id, ext);
    CHECK_EQ(vp.vid, 0x2717);
    CHECK_EQ(vp.pid, 0x4321);
}

}  // namespace

// The probe's tail: Get_Source_Info then Get_Status behind its own three, once per attach, held while the source's chain runs.
struct AskRig : Rig {
    Engine ext;
    void go(std::uint8_t rev = 2) { p.start(rev, now, std::uint8_t(probe_bit(ProbeStep::Identity) | probe_bit(ProbeStep::MfrInfo) | probe_bit(ProbeStep::CapsExt)), {}, &ext, kAskAttach); }
    bool step_held() {
        p.tick(now, true, true);
        TxMsg m;
        const bool out = p.take_tx(m);
        now += 10;
        return out;
    }
};

void test_probe_asks_source_info_and_status_last() {
    AskRig r;
    r.p.start(2, r.now, 0, {}, &r.ext, kAskAttach);
    r.next(); r.identity(2, 0, 0);
    r.next(); r.control(kCtlNotSupported);
    r.next(); r.control(kCtlNotSupported);
    CHECK_EQ(r.p.running(), true);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[3].header, make_header(kCtlGetSourceInfo, 0, 2));
    r.control(kCtlNotSupported);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[4].header, make_header(kCtlGetStatus, 0, 2));
    CHECK_EQ(r.next(200), false);                     // silence
    CHECK_EQ(r.p.finished(), true);
    CHECK_EQ(int(r.ext.asked.ask[kAskSourceInfo]), int(Asked::NotSupported));
    CHECK_EQ(int(r.ext.asked.ask[kAskStatus]), int(Asked::NoAnswer));
    CHECK_EQ(int(r.p.status().asked), 3);
    CHECK_EQ(r.p.status().skipped_mask, 7);           // the three of its own, nothing more
}

void test_probe_holds_the_asks_and_skips_them_on_pd2() {
    AskRig r;
    r.go();
    for (int i = 0; i < 20; i++) CHECK_EQ(r.step_held(), false);
    CHECK_EQ(r.next(), true);
    CHECK_EQ(r.sent[0].header, make_header(kCtlGetSourceInfo, 0, 2));
    AskRig old;
    old.go(1);
    CHECK_EQ(old.p.finished(), true);
}

int main() {
    test_probe_asks_source_info_and_status_last();
    test_probe_holds_the_asks_and_skips_them_on_pd2();
    test_known_answers_are_not_asked_again();
    test_messages_in_order();
    test_decode_answers();
    test_vid_falls_back_to_mfr_then_caps_ext(); test_placeholder_vids_are_unknown();
    test_resolve_vid_pid_helper();
    test_pdp_falls_back_to_largest_pdo();
    test_pdp_of_an_epr_charger();
    test_nak_skips_without_retry();
    test_silent_source_finishes_under_a_second();
    test_tx_failure_skips_the_step();
    test_pd2_source_only_gets_identity();
    test_abort_and_foreign_traffic();
    test_identity_outcomes();
    return test_report("test_pd_probe");
}
