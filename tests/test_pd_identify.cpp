// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include <vector>

#include "k2/pd/pd_identify.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

struct Rig {
    Identify id;
    std::uint32_t now = 1000;
    std::vector<TxMsg> sent;
    std::vector<std::uint16_t> svids{0x2717, 0xFF01, 0x1234};
    bool idle = true;

    void start(std::uint8_t rev = 2) { id.start(rev, now); }
    // One 10 ms tick; returns true if a message went out (and was GoodCRC'd).
    bool step(bool tx_ok = true) {
        id.tick(now, idle, svids);
        TxMsg m;
        bool out = false;
        if (id.take_tx(m)) { sent.push_back(m); id.on_tx_result(tx_ok, now); out = true; }
        now += 10;
        return out;
    }
    void run(unsigned ms) { for (unsigned t = 0; t < ms; t += 10) step(); }
    // Run until the next message goes out.
    bool next(unsigned limit_ms = 1000) {
        for (unsigned t = 0; t < limit_ms; t += 10) if (step()) return true;
        return false;
    }
    void vdm(std::uint8_t ctype, std::uint8_t cmd, std::uint16_t svid, unsigned extra = 0) {
        std::uint8_t p[4 + 24] = {};
        p[0] = std::uint8_t((ctype << 6) | cmd);
        p[1] = 0xA0;
        p[2] = std::uint8_t(svid);
        p[3] = std::uint8_t(svid >> 8);
        id.on_message(Sop::Sop, make_header(kMsgVendorDefined, 1 + extra, 2), {p, 4 + 4 * extra}, now);
    }
    // A Discover Modes ACK carrying one mode VDO `w` (the VDM header word, then `w`).
    void modes_ack(std::uint16_t svid, std::uint32_t w) {
        std::uint8_t p[8] = {std::uint8_t((1 << 6) | 3), 0xA0, std::uint8_t(svid), std::uint8_t(svid >> 8),
                             std::uint8_t(w), std::uint8_t(w >> 8), std::uint8_t(w >> 16), std::uint8_t(w >> 24)};
        id.on_message(Sop::Sop, make_header(kMsgVendorDefined, 2, 2), {p, 8}, now);
    }
    void ctl(std::uint8_t type) { id.on_message(Sop::Sop, make_header(type, 0, 2), {}, now); }
    // Identity, SVIDs and Modes refused: the next message out is Get_Sink_Cap.
    void to_sink_cap() {
        svids.clear();
        next(); vdm(2, 1, 0xFF00);
        next(); vdm(2, 2, 0xFF00);
        next();
        CHECK_EQ(int(last_type()), int(kCtlGetSinkCap));
    }
    void sink_cap(std::uint32_t pdo) {
        const std::uint8_t p[4] = {std::uint8_t(pdo), std::uint8_t(pdo >> 8), std::uint8_t(pdo >> 16), std::uint8_t(pdo >> 24)};
        id.on_message(Sop::Sop, make_header(kDataSinkCap, 1, 2), p, now);
    }
    // The K2's own answer as pd::Sink sends it (pd_sink.cpp): extended header 0x8018, make_skedb(), two pad bytes.
    void skedb() {
        std::uint8_t p[28] = {0x18, 0x80};
        const auto s = make_skedb();
        for (std::size_t i = 0; i < s.size(); i++) p[2 + i] = s[i];
        id.on_message(Sop::Sop, make_header(kExtSinkCapsExt, 7, 2, true), p, now);
    }
    std::uint8_t last_type() const { return sent.back().header & 0x1F; }
    std::uint32_t last_word() const {
        const auto& d = sent.back().data;
        return d[0] | (d[1] << 8) | (d[2] << 16) | (std::uint32_t(d[3]) << 24);
    }
};

}  // namespace

int main() {
    CHECK_EQ(vdm_header(0xFF00, 1, 2), 0xFF00A001u);
    CHECK_EQ(vdm_header(0xFF00, 1, 1), 0xFF008001u);
    CHECK_EQ(vdm_header(0xFF00, 2, 2), 0xFF00A002u);
    CHECK_EQ(vdm_header(0x2717, 3, 2), 0x2717A003u);

    // ---- happy path, PD 3.x ----
    {
        Rig r;
        r.start();
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF00A001u);
        CHECK_EQ(r.sent.back().header & 0x7000u, 0x1000u);
        r.vdm(1, 1, 0xFF00, 3);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF00A002u);
        r.vdm(1, 2, 0xFF00, 1);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF01A003u);  // the readable SVID (DisplayPort) is asked first
        r.modes_ack(0xFF01, 0x000C0045u);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0x2717A003u);  // then the list order; the third is never asked
        r.vdm(1, 3, 0x2717, 1);
        CHECK_EQ(int(r.id.status().num_modes), 2);
        CHECK_EQ(int(r.id.status().mode_svid[0]), 0xFF01);
        CHECK_EQ(r.id.status().mode_vdo[0], 0x000C0045u);
        CHECK_EQ(int(r.id.status().mode_svid[1]), 0x2717);
        CHECK_EQ(r.id.status().mode_vdo[1], 0u);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCap));
        const std::uint8_t pdo[8] = {0x2C, 0x91, 0x01, 0x36, 0xC8, 0xD0, 0x02, 0x00};
        r.id.on_message(Sop::Sop, make_header(kDataSinkCap, 2, 2), pdo, r.now);
        CHECK_EQ(int(r.id.status().num_sink_pdos), 2);
        CHECK_EQ(r.id.status().sink_pdos[0], 0x3601912Cu);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCapExt));   // right after Get_Sink_Cap
        CHECK_EQ(int(r.sent.back().header & 0x8000u), 0);       // a control message
        r.skedb();
        CHECK_EQ(int(r.id.status().sink_ext_len), 24);
        CHECK_EQ(int(r.id.status().sink_ext[20]), 33);          // SPR Sink max PDP
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetStatus));
        const std::uint8_t st[8] = {7, 0x80, 0, 0, 0, 0, 0, 0};
        r.id.on_message(Sop::Sop, make_header(kExtStatusMsg, 2, 2, true), st, r.now);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetRevision));
        const std::uint8_t rv[4] = {0, 0, 0x20, 0x31};
        r.id.on_message(Sop::Sop, make_header(kDataRevision, 1, 2), rv, r.now);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kExtGetBatteryCap));
        const std::uint8_t bc[12] = {9, 0x80, 0xAC, 0x05, 0x34, 0x12, 0xC8, 0x00, 0xBE, 0x00, 0, 0};
        r.id.on_message(Sop::Sop, make_header(kExtBatteryCaps, 3, 2, true), bc, r.now);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kExtGetBatteryStatus));
        const std::uint8_t bs[4] = {0x00, 0x02, 0x98, 0x00};
        r.id.on_message(Sop::Sop, make_header(kDataBatteryStatus, 1, 2), bs, r.now);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kExtGetManufacturerInfo));
        CHECK_EQ(int(r.sent.back().data[2]), 0);
        const std::uint8_t mi[12] = {9, 0x80, 0xAC, 0x05, 0x34, 0x12, 'A', 'p', 'p', 'l', 'e', 0};
        r.id.on_message(Sop::Sop, make_header(kExtManufacturerInfo, 3, 2, true), mi, r.now);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kExtGetManufacturerInfo));
        CHECK_EQ(int(r.sent.back().data[0]), 0x02);
        CHECK_EQ(int(r.sent.back().data[1]), 0x80);
        CHECK_EQ(int(r.sent.back().data[2]), 1);
        CHECK_EQ(int(r.sent.back().data[3]), 0);
        const std::uint8_t bmi[12] = {9, 0x80, 0xA9, 0x04, 0x78, 0x56, 'C', 'a', 'n', 'o', 'n', 0};
        r.id.on_message(Sop::Sop, make_header(kExtManufacturerInfo, 3, 2, true), bmi, r.now);
        r.run(50);
        CHECK_EQ(int(r.id.status().state), int(IdState::Done));
        CHECK_EQ(int(r.id.status().ok_mask), 0x7FF);
        CHECK_EQ(int(r.id.status().skipped_mask), 0);
        CHECK_EQ(r.id.status().revision, 0x31200000u);
        CHECK_EQ(r.sent.size(), 12u);
    }

    // ---- PD 2.0 partner: no Status / Revision, VDM version bit clear ----
    {
        Rig r;
        r.start(1);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF008001u);
        r.vdm(1, 1, 0xFF00, 3);
        r.next(); r.vdm(1, 2, 0xFF00, 1);
        r.svids.clear();  // none found: Modes skipped
        r.next();
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCap));
        r.ctl(kCtlNotSupported);
        r.run(100);
        CHECK_EQ(int(r.id.status().state), int(IdState::Done));
        CHECK_EQ(r.sent.size(), 3u);
        CHECK_EQ(bool(r.id.status().skipped_mask & (1u << unsigned(IdStep::Modes))), true);
        CHECK_EQ(bool(r.id.status().skipped_mask & (1u << unsigned(IdStep::SinkCap))), true);
        CHECK_EQ(bool((r.id.status().ok_mask | r.id.status().skipped_mask) & (1u << unsigned(IdStep::SinkCapExt))), false);
        for (const TxMsg &m : r.sent) CHECK_EQ(bool((m.header & 0x1F) == kCtlGetSinkCapExt && !(m.header & 0x8000u)), false);
    }

    // ---- Get_Sink_Cap_Extended refused or unanswered: skipped, the run goes on to Get_Status ----
    {
        Rig r;
        r.start();
        r.to_sink_cap();
        r.sink_cap(0x1A01912Cu);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCapExt));
        r.ctl(kCtlNotSupported);
        CHECK_EQ(bool(r.next(100)), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetStatus));
        CHECK_EQ(bool(r.id.status().skipped_mask & (1u << unsigned(IdStep::SinkCapExt))), true);
        CHECK_EQ(int(r.id.status().sink_ext_len), 0);
    }
    {
        Rig r;
        r.start();
        r.to_sink_cap();
        r.sink_cap(0x1A01912Cu);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCapExt));
        CHECK_EQ(bool(r.next()), true);   // silence: asked again, three times in all
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCapExt));
        CHECK_EQ(bool(r.next(1000)), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetStatus));
        CHECK_EQ(bool(r.id.status().skipped_mask & (1u << unsigned(IdStep::SinkCapExt))), true);
    }
    {   // a 21-byte block (no EPR PDPs) is kept as sent; a chunk request is not the answer
        Rig r;
        r.start();
        r.to_sink_cap();
        r.sink_cap(0x1A01912Cu);
        r.next();
        const std::uint8_t req[4] = {0x00, 0x84, 0, 0};   // chunk request, chunk 0
        r.id.on_message(Sop::Sop, make_header(kExtSinkCapsExt, 1, 2, true), req, r.now);
        CHECK_EQ(int(r.id.status().sink_ext_len), 0);
        std::uint8_t b[24] = {0x15, 0x80};
        b[2 + 18] = 5; b[2 + 19] = 45; b[2 + 20] = 65;
        r.id.on_message(Sop::Sop, make_header(kExtSinkCapsExt, 6, 2, true), b, r.now);
        CHECK_EQ(int(r.id.status().sink_ext_len), 21);
        CHECK_EQ(int(r.id.status().sink_ext[19]), 45);
        CHECK_EQ(bool(r.id.status().ok_mask & (1u << unsigned(IdStep::SinkCapExt))), true);
    }

    // ---- EPR_Get_Sink_Cap after Get_Sink_Cap_Extended, only for a sink that reaches 20 V; the list comes in two chunks ----
    {
        Rig r;
        r.start();
        r.to_sink_cap();
        const std::uint32_t pdos[3] = {0x0A01912Cu, 0x0002D12Cu, 0x0006412Cu};   // 5 V, 9 V, 20 V (3 A)
        std::uint8_t p[12];
        for (int i = 0; i < 3; i++) for (int b = 0; b < 4; b++) p[4 * i + b] = std::uint8_t(pdos[i] >> (8 * b));
        r.id.on_message(Sop::Sop, make_header(kDataSinkCap, 3, 2), p, r.now);
        r.next();   // Get_Sink_Cap_Extended: not answered, refused
        r.ctl(kCtlNotSupported);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kExtControl));
        CHECK_EQ(int(r.sent.back().data[2]), int(kEprGetSinkCap));
        // the answer: 11 objects (44 bytes) in two chunks: 7 SPR slots (the 3 listed, zero padded), then 28 V 5 A, 36 V 5 A, EPR AVS
        std::uint32_t objs[11] = {pdos[0], pdos[1], pdos[2], 0, 0, 0, 0, ((28000u / 50) << 10 | 500u),
                                  ((36000u / 50) << 10 | 500u), 0xD0000000u | (480u << 17) | (150u << 8) | 140u, 0};
        std::uint8_t raw[44];
        for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) raw[4 * i + b] = std::uint8_t(objs[i] >> (8 * b));
        std::uint8_t c0[28] = {};
        const std::uint16_t eh0 = std::uint16_t((1u << 15) | 44u);   // chunked, chunk 0, 44 bytes
        c0[0] = std::uint8_t(eh0); c0[1] = std::uint8_t(eh0 >> 8);
        for (int i = 0; i < 26; i++) c0[2 + i] = raw[i];
        r.id.on_message(Sop::Sop, make_header(kExtEprSinkCaps, 7, 2, true), c0, r.now);
        CHECK_EQ(int(r.id.status().num_epr_pdos), 0);   // not done: chunk 1 is asked for
        CHECK_EQ(r.id.chunk_due(), true);               // at once: the driver skips its idle gap for it
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.id.chunk_due(), false);
        CHECK_EQ(int(r.last_type()), int(kExtEprSinkCaps));
        CHECK_EQ(int(r.sent.back().data[1] & 0x84), 0x84);                     // a chunk request
        CHECK_EQ(int((r.sent.back().data[1] >> 3) & 0xF), 1);                 // for chunk 1
        std::uint8_t c1[28] = {};
        const std::uint16_t eh1 = std::uint16_t((1u << 15) | (1u << 11) | 44u);
        c1[0] = std::uint8_t(eh1); c1[1] = std::uint8_t(eh1 >> 8);
        for (int i = 0; i < 18; i++) c1[2 + i] = raw[26 + i];
        r.id.on_message(Sop::Sop, make_header(kExtEprSinkCaps, 5, 2, true), c1, r.now);
        CHECK_EQ(int(r.id.status().num_epr_pdos), 4);
        CHECK_EQ(r.id.status().epr_pdos[0], objs[7]);
        CHECK_EQ(r.id.status().epr_pdos[1], objs[8]);
        CHECK_EQ(r.id.status().epr_pdos[2], objs[9]);
        CHECK_EQ(bool(r.id.status().ok_mask & (1u << unsigned(IdStep::EprSinkCap))), true);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetStatus));   // on with the rest of the questions
    }
    {   // a sink that stops at 9 V is never asked; a refusal is a skip, not an error
        Rig r;
        r.start();
        r.to_sink_cap();
        r.sink_cap(0x0A01912Cu);
        r.next();
        r.ctl(kCtlNotSupported);   // Get_Sink_Cap_Extended
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(int(r.last_type()), int(kCtlGetStatus));
        CHECK_EQ(bool((r.id.status().ok_mask | r.id.status().skipped_mask) & (1u << unsigned(IdStep::EprSinkCap))), false);
        Rig q;
        q.start();
        q.to_sink_cap();
        const std::uint8_t p20[4] = {0x2C, 0x41, 0x06, 0x00};   // 20 V 3 A
        q.id.on_message(Sop::Sop, make_header(kDataSinkCap, 1, 2), p20, q.now);
        q.next();
        q.ctl(kCtlNotSupported);
        q.next();
        CHECK_EQ(int(q.last_type()), int(kExtControl));
        q.ctl(kCtlNotSupported);
        CHECK_EQ(bool(q.id.status().skipped_mask & (1u << unsigned(IdStep::EprSinkCap))), true);
        CHECK_EQ(int(q.id.status().num_epr_pdos), 0);
    }

    // ---- dual-role: the Baseus bank (HW 2026-11-30): toggled before the attach, answered Get_Sink_Cap, bit 29 clear ----
    {
        Rig r;
        r.id.start(2, r.now, true, 0x0A01912Cu);
        CHECK_EQ(int(r.id.status().dual_role), int(kIdDrpToggle));
        r.to_sink_cap();
        r.sink_cap(0x1A01912Cu);
        CHECK_EQ(int(r.id.status().dual_role), int(kIdDrpToggle | kIdDrpSinkPdo));
    }
    {   // no toggle seen (pd attach first): the answered Sink PDO alone marks it
        Rig r;
        r.id.start(2, r.now, false, 0x0A01912Cu);
        r.to_sink_cap();
        r.sink_cap(0x1A01912Cu);
        CHECK_EQ(int(r.id.status().dual_role), int(kIdDrpSinkPdo));
    }
    {   // a wall charger: steady Rp, Get_Sink_Cap refused, no bit 29
        Rig r;
        r.id.start(2, r.now, false, 0x0801912Cu);
        r.to_sink_cap();
        r.ctl(kCtlNotSupported);
        CHECK_EQ(int(r.id.status().dual_role), 0);
        CHECK_EQ(id_sink_side(r.id.status()), false);
    }
    {   // each sign of a sink side counts alone
        IdStatus s;
        CHECK_EQ(id_sink_side(s), false);
        s.dual_role = kIdDrpToggle;
        CHECK_EQ(id_sink_side(s), true);
        s = {};
        s.num_sink_pdos = 1;
        CHECK_EQ(id_sink_side(s), true);
    }
    {   // a phone sourcing: bit 29 in its source PDO1; a 0 A sink PDO is not a real one
        Rig r;
        r.id.start(2, r.now, false, 0x2601905Au);
        CHECK_EQ(int(r.id.status().dual_role), int(kIdDrpBit));
        CHECK_EQ(int(id_sink_pdo_real(0x00019000u)), 0);
        CHECK_EQ(int(id_sink_pdo_real(0x0001912Cu)), 1);
        CHECK_EQ(int(id_sink_pdo_real(0xC8DC213Cu)), 1);   // a PPS APDO
    }

    // ---- Thunderbolt and DisplayPort go first, whatever the list order; a refused SVID records nothing ----
    {
        Rig r;
        r.svids = {0x2717, 0x8087, 0x1234, 0xFF01};
        r.start();
        r.next(); r.vdm(1, 1, 0xFF00, 3);
        r.next(); r.vdm(1, 2, 0xFF00, 1);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF01A003u);
        r.vdm(2, 3, 0xFF01);  // NAK: skipped, and the rest of the modes are given up (existing rule)
        CHECK_EQ(int(r.id.status().num_modes), 0);
    }
    {
        Rig r;
        r.svids = {0x2717, 0x8087, 0x1234, 0xFF01};
        r.start();
        r.next(); r.vdm(1, 1, 0xFF00, 3);
        r.next(); r.vdm(1, 2, 0xFF00, 1);
        r.next();
        CHECK_EQ(r.last_word(), 0xFF01A003u);
        r.modes_ack(0xFF01, 0x00000C45u);
        r.next();
        CHECK_EQ(r.last_word(), 0x8087A003u);
        r.modes_ack(0x8087, 0x00000001u);
        CHECK_EQ(int(r.id.status().num_modes), 2);
        CHECK_EQ(int(r.id.status().mode_svid[1]), 0x8087);
        CHECK_EQ(r.id.status().mode_vdo[1], 1u);
        r.next();  // two SVIDs asked: on to Get_Sink_Cap
        CHECK_EQ(int(r.last_type()), int(kCtlGetSinkCap));
    }

    // ---- never transmits while the CC line is busy ----
    {
        Rig r;
        r.idle = false;
        r.start();
        r.run(500);
        CHECK_EQ(r.sent.size(), 0u);
        r.idle = true;
        CHECK_EQ(bool(r.next(50)), true);
    }

    // ---- silence: retried with backoff, then the step is skipped and the run continues ----
    {
        Rig r;
        r.start();
        CHECK_EQ(bool(r.next()), true);
        const std::uint32_t t1 = r.now;
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(bool(r.now - t1 >= kIdRespMs + kIdBackoffMs), true);
        CHECK_EQ(r.last_word(), 0xFF00A001u);
        const std::uint32_t t2 = r.now;
        CHECK_EQ(bool(r.next()), true);  // third attempt, backoff 80 ms
        CHECK_EQ(bool(r.now - t2 >= kIdRespMs + 2 * kIdBackoffMs), true);
        CHECK_EQ(r.sent.size(), 3u);
        CHECK_EQ(int(r.id.status().retries), 2);
        CHECK_EQ(bool(r.next(1000)), true);  // identity given up, Discover SVIDs goes out
        CHECK_EQ(r.last_word(), 0xFF00A002u);
        CHECK_EQ(bool(r.id.status().skipped_mask & 1u), true);
    }

    // ---- BUSY then ACK ----
    {
        Rig r;
        r.start();
        r.next();
        r.vdm(3, 1, 0xFF00);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF00A001u);
        r.vdm(1, 1, 0xFF00, 3);
        CHECK_EQ(bool(r.next()), true);
        CHECK_EQ(r.last_word(), 0xFF00A002u);
        CHECK_EQ(bool(r.id.status().ok_mask & 1u), true);
        CHECK_EQ(int(r.id.status().retries), 1);
    }

    // ---- NAK skips the step at once ----
    {
        Rig r;
        r.start();
        r.next();
        r.vdm(2, 1, 0xFF00);
        CHECK_EQ(bool(r.next(100)), true);
        CHECK_EQ(r.last_word(), 0xFF00A002u);
        CHECK_EQ(bool(r.id.status().skipped_mask & 1u), true);
    }

    // ---- transmit failure (no GoodCRC) counts as a retry ----
    {
        Rig r;
        r.start();
        r.id.tick(r.now, true, r.svids);
        TxMsg m;
        CHECK_EQ(bool(r.id.take_tx(m)), true);
        r.id.on_tx_result(false, r.now);
        CHECK_EQ(int(r.id.status().retries), 1);
        CHECK_EQ(bool(r.next(200)), true);
        CHECK_EQ(r.last_word(), 0xFF00A001u);
    }

    // ---- unrelated traffic and echoes are ignored; abort stops everything ----
    {
        Rig r;
        r.start();
        r.next();
        r.vdm(0, 1, 0xFF00, 0);  // a REQ, not an answer
        r.ctl(kCtlGoodCrc);
        CHECK_EQ(int(r.id.status().ok_mask), 0);
        r.id.abort();
        r.run(500);
        CHECK_EQ(r.sent.size(), 1u);
        CHECK_EQ(int(r.id.status().state), int(IdState::Aborted));
    }

    // ---- an abort with nothing running leaves the idle state alone (a detach must not leave "Aborted") ----
    {
        Rig r;
        r.id.abort(IdWhy::Detached);
        CHECK_EQ(int(r.id.status().state), int(IdState::Idle));
        CHECK_EQ(int(r.id.status().why), int(IdWhy::None));
        r.start();
        r.id.abort(IdWhy::HardReset);
        CHECK_EQ(int(r.id.status().state), int(IdState::Aborted));
        CHECK_EQ(int(r.id.status().why), int(IdWhy::HardReset));
        r.id.abort(IdWhy::Detached);   // already over: the first reason stays
        CHECK_EQ(int(r.id.status().why), int(IdWhy::HardReset));
    }

    {   // precheck: nothing on CC and VBUS under 3 V = no device to ask; an unknown reading never blocks
        CHECK_EQ(int(identify_no_device(0, 0, 0)), 1);            // the Pixel stopped sourcing
        CHECK_EQ(int(identify_no_device(50, 120, 2900)), 1);
        CHECK_EQ(int(identify_no_device(0, 0, 5000)), 0);         // VBUS is up
        CHECK_EQ(int(identify_no_device(0, 0, 3000)), 0);
        CHECK_EQ(int(identify_no_device(0, 900, 0)), 0);          // Rp on CC2
        CHECK_EQ(int(identify_no_device(200, 0, 0)), 0);          // Rp at the threshold
        CHECK_EQ(int(identify_no_device(-1, -1, 0)), 0);          // no ADC sweep yet
        CHECK_EQ(int(identify_no_device(0, 0, -1)), 0);           // no power monitor
    }
    {   // step names for the "No reply" line
        CHECK_STR(id_step_short(IdStep::Identity), "Identity");
        CHECK_STR(id_step_short(IdStep::Svids), "SVIDs");
        CHECK_STR(id_step_short(IdStep::Modes), "Modes");
        CHECK_STR(id_step_short(IdStep::SinkCap), "Sink caps");
        CHECK_STR(id_step_short(IdStep::Status), "Status");
        CHECK_STR(id_step_short(IdStep::Revision), "Revision");
        CHECK_STR(id_step_short(IdStep::BattMfrInfo), "Batt mfr");
        CHECK_STR(id_step_name(IdStep::BattMfrInfo), "Get_Manufacturer_Info (batt)");
        CHECK_STR(id_step_name(IdStep::SinkCapExt), "Get_Sink_Cap_Extended");
        CHECK_EQ(int(IdStep::SinkCapExt), 10);   // mask bits 0..9 keep their place for the tools
        CHECK_EQ(int(id_next_step(IdStep::SinkCap, 2)), int(IdStep::SinkCapExt));
        CHECK_EQ(int(id_next_step(IdStep::SinkCapExt, 2)), int(IdStep::EprSinkCap));
        CHECK_EQ(int(id_next_step(IdStep::EprSinkCap, 2)), int(IdStep::Status));
        CHECK_STR(id_step_name(IdStep::EprSinkCap), "EPR_Get_Sink_Cap");
        CHECK_EQ(int(id_next_step(IdStep::SinkCap, 1)), int(IdStep::Done));
        CHECK_EQ(int(id_next_step(IdStep::BattMfrInfo, 2)), int(IdStep::Done));
    }

    return test_report("test_pd_identify");
}
