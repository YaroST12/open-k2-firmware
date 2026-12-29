// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD limiter (k2/pd/pd_limiter.hpp) and comeback store (k2/core/lim_comeback.hpp): per-tech Fixed/PPS/SPR-AVS filtering,
// 0.25 A picker rows, PPS range reduction, Request validity, state-machine recovery, and wire-replayed trigger behavior.
#include <vector>

#include "k2/core/lim_comeback.hpp"
#include "k2/pd/pd_limiter.hpp"
#include "test_util.h"

using namespace k2::pd;
using k2::bootmode::Mode;

namespace {

constexpr std::uint16_t kSrc = 0x0120, kSnk = 0x0000;
constexpr std::uint16_t hdr(std::uint8_t type, std::uint8_t ndo, std::uint8_t rev, std::uint16_t roles, std::uint8_t id,
                            bool ext = false) {
    return std::uint16_t(type | (rev << 6) | roles | ((id & 7) << 9) | (ndo << 12) | (ext ? 0x8000u : 0u));
}
constexpr std::uint32_t fixed(unsigned mv, unsigned ma, std::uint32_t flags = 0) { return flags | (mv / 50) << 10 | ma / 10; }
constexpr std::uint32_t pps(unsigned max_mv, unsigned min_mv, unsigned ma) {
    return 0xC0000000u | (max_mv / 100) << 17 | (min_mv / 100) << 8 | ma / 50;
}
constexpr std::uint32_t spr_avs(unsigned ma15, unsigned ma20) {
    return 0xE0000000u | ((ma15 / 10u) << 10) | (ma20 / 10u);
}
constexpr std::uint32_t kFlags1 = 0x0A000000u;   // unconstrained power, USB communications capable
constexpr std::uint32_t kEprBit = 1u << 23;
// A 100 W charger: 5 / 9 / 12 / 15 V at 3 A, 20 V 5 A, a 3.3-11 V 5 A PPS.
const std::uint32_t kCaps[6] = {fixed(5000, 3000, kFlags1 | kEprBit), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000),
                                fixed(20000, 5000), pps(11000, 3300, 5000)};
constexpr std::uint32_t rq_fixed(unsigned pos, unsigned op_ma, unsigned max_ma, std::uint32_t flags = 0) {
    return flags | (pos << 28) | ((op_ma / 10) << 10) | (max_ma / 10);
}
constexpr std::uint32_t rq_pps(unsigned pos, unsigned mv, unsigned ma) { return pos << 28 | mv / 20 << 9 | ma / 50; }
constexpr std::uint32_t rq_avs(unsigned pos, unsigned mv, unsigned ma) { return pos << 28 | mv / 25 << 9 | ma / 50; }

void put32(std::vector<std::uint8_t>& b, std::uint32_t w) {
    for (int i = 0; i < 4; i++) b.push_back(std::uint8_t(w >> (8 * i)));
}
bool fits(std::span<const std::uint32_t> raw, const LimConfig& cfg) {
    std::vector<Pdo> p;
    for (std::uint32_t w : raw) p.push_back(decode_pdo(w));
    return lim_fits(p, cfg);
}
std::uint32_t word(const TxMsg& m, unsigned i) {
    return m.data[4 * i] | (m.data[4 * i + 1] << 8) | (m.data[4 * i + 2] << 16) | (std::uint32_t(m.data[4 * i + 3]) << 24);
}

struct Rig {
    Limiter lim;
    IqWatch watch;              // the driver's always-fed sniffer: what an arm mid-contract is seeded from
    std::uint32_t now = 10000;
    std::uint8_t last_id = 0;   // the charger's newest MessageID
    std::uint8_t snk_id = 0;    // the sink's next MessageID

    void rx(std::uint16_t header, std::vector<std::uint8_t> payload = {}) {
        watch.on_message(Sop::Sop, header, payload, now);
        lim.on_message(Sop::Sop, header, payload, now);
        now += 1;
    }
    void caps(std::uint8_t id, std::span<const std::uint32_t> list = kCaps, std::uint8_t rev = 2) {
        std::vector<std::uint8_t> p;
        for (std::uint32_t w : list) put32(p, w);
        rx(hdr(1, std::uint8_t(list.size()), rev, kSrc, id), p);
        rx(hdr(1, 0, 1, kSnk, id));
        last_id = id;
    }
    void request(std::uint32_t rdo) {
        std::vector<std::uint8_t> p;
        put32(p, rdo);
        rx(hdr(2, 1, 2, kSnk, snk_id), p);
        rx(hdr(1, 0, 1, kSrc, snk_id));
        snk_id = std::uint8_t((snk_id + 1) & 7);
    }
    void answer(std::uint8_t type, std::uint8_t id) {   // a charger control message and the sink's GoodCRC
        rx(hdr(type, 0, 2, kSrc, id));
        rx(hdr(1, 0, 1, kSnk, id));
        last_id = id;
    }
    void hard_reset() {   // both counters restart
        lim.on_hard_reset(now);
        watch.reset();
        snk_id = 0;
    }
    void accept_ready(std::uint8_t id) {   // Accept id, PS_RDY id + 1
        rx(hdr(3, 0, 2, kSrc, id));
        rx(hdr(1, 0, 1, kSnk, id));
        rx(hdr(6, 0, 2, kSrc, std::uint8_t(id + 1)));
        rx(hdr(1, 0, 1, kSnk, std::uint8_t(id + 1)));
        last_id = std::uint8_t((id + 1) & 7);
    }
    // caps -> Request -> Accept -> PS_RDY, ids from `id0`
    void negotiate(std::uint8_t id0, std::uint32_t rdo, std::span<const std::uint32_t> list = kCaps) {
        caps(id0, list);
        request(rdo);
        accept_ready(std::uint8_t((id0 + 1) & 7));
    }
    // A quiet line, then ask for the frame.
    bool tx(TxMsg& m, std::uint32_t quiet_ms = kLimQuietMs) {
        now += quiet_ms;
        lim.tick(now);
        return lim.take_tx(m, now);
    }
};

}  // namespace

int main() {
    // ---- request_mw and request_complies ----
    {
        CHECK_EQ(request_mw(rq_fixed(5, 1500, 1500), kCaps), 30000);
        CHECK_EQ(request_mw(rq_fixed(1, 3000, 3000), kCaps), 15000);
        CHECK_EQ(request_mw(rq_pps(6, 9000, 3000), kCaps), 27000);
        CHECK_EQ(request_mw(rq_fixed(7, 1000, 1000), kCaps), 0);
        CHECK_EQ(request_mw(rq_fixed(0, 1000, 1000), kCaps), 0);

        std::uint32_t forged[7]{};
        const LimConfig w30 = lim_config_watts(30000);
        const std::size_t fn = forge_caps(kCaps, w30, forged);
        CHECK_EQ(int(fn), 2);
        CHECK_COND(request_complies(rq_fixed(2, 3000, 3000), kCaps, {forged, fn}, w30));
        // Low-current request on a truncated higher-voltage position (20V 0.5A = 10W) must NOT comply.
        CHECK_COND(!request_complies(rq_fixed(5, 500, 500), kCaps, {forged, fn}, w30));
        // max_ma exceeding forged PDO without GiveBack flag must fail the Request check.
        CHECK_COND(!request_complies(rq_fixed(2, 2000, 3500), kCaps, {forged, fn}, w30));
        CHECK_COND(request_complies(rq_fixed(2, 2000, 3500, 1u << 27), kCaps, {forged, fn}, w30));
    }

    // ---- forge_caps: watt-cap removes higher tiers (no tiny high-V clamping) and keeps mandatory PDO 1 ----
    {
        std::uint32_t out[7]{};
        CHECK_EQ(int(forge_caps(kCaps, 30000, out)), 2);   // 5V 3A (15W) + 9V 3A (27W); 12/15/20V/PPS removed
        CHECK_EQ(out[0], fixed(5000, 3000, kFlags1));      // EPR-capable bit cleared
        CHECK_EQ(out[1], fixed(9000, 3000));

        // The list ends before the first object over the limit: 20V 5A (100W) and the PPS (55W) after it go.
        CHECK_EQ(int(forge_caps(kCaps, 60000, out)), 4);
        CHECK_EQ(out[3], kCaps[3]);

        // 10 W clamps mandatory PDO 1 to 2 A and removes everything higher.
        CHECK_EQ(int(forge_caps(kCaps, 10000, out)), 1);
        CHECK_EQ(out[0], fixed(5000, 2000, kFlags1));

        // 100 W changes nothing except PDO 1's EPR-capable bit.
        CHECK_EQ(int(forge_caps(kCaps, 100000, out)), 6);
        CHECK_EQ(out[4], kCaps[4]);
        CHECK_EQ(out[5], kCaps[5]);
    }

    // ---- per-tech Fixed / PPS / SPR-AVS filtering, 100 mA steps, and PPS range clamping ----
    {
        // Charger with Fixed 5..20V, 5-21V 5A PPS, and 15V/20V SPR AVS
        const std::uint32_t charger[7] = {
            fixed(5000, 3000, kFlags1 | kEprBit), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000),
            fixed(20000, 5000), pps(21000, 5000, 5000), spr_avs(3000, 5000)
        };
        std::uint32_t out[7]{};

        // 1. Fixed capped to 9V 2.5A, PPS/AVS off -> clean tail truncation to 2 PDOs.
        LimConfig fx9{};
        fx9.fixed = {true, 9000, 2500};
        fx9.pps.enabled = false;
        fx9.avs.enabled = false;
        CHECK_EQ(int(forge_caps(charger, fx9, out)), 2);
        CHECK_EQ(out[0], fixed(5000, 2500, kFlags1));
        CHECK_EQ(out[1], fixed(9000, 2500));

        // 2. PPS 5-21V -> 5-11V at 3.0A, Fixed & AVS off: Fixed PDO1 clamped to 100 mA, the 9 V object ends the list (no fit).
        LimConfig pps11{};
        pps11.fixed.enabled = false;
        pps11.pps = {true, 11000, 3000};
        pps11.avs.enabled = false;
        CHECK_EQ(int(forge_caps(charger, pps11, out)), 1);
        CHECK_EQ(out[0], fixed(5000, 100, kFlags1));
        CHECK_COND(!fits(charger, pps11));
        CHECK_COND(!request_complies(rq_fixed(1, 500, 500), charger, {out, 1}, pps11));
        // the same PPS straight after 5 V: clamped in place
        const std::uint32_t lead[2] = {charger[0], charger[5]};
        CHECK_EQ(int(forge_caps(lead, pps11, out)), 2);
        CHECK_EQ(out[1], pps(11000, 5000, 3000));
        CHECK_COND(request_complies(rq_pps(2, 11000, 3000), lead, {out, 2}, pps11));
        CHECK_COND(!request_complies(rq_pps(2, 12000, 3000), lead, {out, 2}, pps11));

        // 3. PPS max_mv below PPS vmin -> drops PPS cleanly.
        LimConfig pps_drop{};
        pps_drop.fixed.max_mv = 9000;
        pps_drop.pps = {true, 4000, 0};   // < 5000 mV vmin -> dropped
        pps_drop.avs.enabled = false;
        CHECK_EQ(int(forge_caps(charger, pps_drop, out)), 2);

        // 4. SPR AVS capped to 15V 2.5A (both 20V field zeroed and 15V field clamped); 20V @ 3.2A keeps 15V<=3.0A, 20V<=3.2A.
        LimConfig avs15{};
        avs15.avs = {true, 15000, 2500};
        CHECK_EQ(int(forge_caps(charger, avs15, out)), 7);
        CHECK_EQ(out[6], spr_avs(2500, 0));
        CHECK_COND(request_complies(rq_avs(7, 15000, 2500), charger, {out, 7}, avs15));
        CHECK_COND(!request_complies(rq_avs(7, 20000, 2000), charger, {out, 7}, avs15));
        CHECK_COND(!request_complies(rq_avs(7, 5000, 2000), charger, {out, 7}, avs15));

        LimConfig avs20{};
        avs20.avs = {true, 20000, 3200};
        CHECK_EQ(int(forge_caps(charger, avs20, out)), 7);
        CHECK_EQ(out[6], spr_avs(3000, 3200));
        CHECK_COND(request_complies(rq_avs(7, 20000, 3200), charger, {out, 7}, avs20));
        CHECK_COND(!request_complies(rq_avs(7, 20000, 3300), charger, {out, 7}, avs20));
    }

    // ---- LimConfig validation and labels ----
    {
        LimConfig c{};
        CHECK_COND(!lim_config_valid(c));   // inactive
        c.fixed.enabled = false; c.pps.enabled = false; c.avs.enabled = false;
        CHECK_COND(!lim_config_valid(c));   // all off
        c = {}; c.fixed.max_ma = 255;       // not a 10 mA multiple
        CHECK_COND(!lim_config_valid(c));
        c = {}; c.fixed.max_ma = 50;        // under 100 mA
        CHECK_COND(!lim_config_valid(c));
        c = {}; c.fixed.max_ma = 5010;      // over 5 A
        CHECK_COND(!lim_config_valid(c));
        c = {}; c.fixed.max_ma = 3250;      // a 0.25 A step
        CHECK_COND(lim_config_valid(c));
        c = {}; c.pps.max_ma = 4800;        // an offer's exact maximum
        CHECK_COND(lim_config_valid(c));
        c = {}; c.fixed.max_ma = 2500;
        CHECK_COND(lim_config_valid(c));
        c = {}; c.avs.max_mv = 18000;       // only 15V/20V valid
        CHECK_COND(!lim_config_valid(c));
        c = {}; c.avs.max_mv = 15000;
        CHECK_COND(lim_config_valid(c));

        // The Fixed row's note follows the limit picked (a static "5-20V" read wrong after Max V 12V).
        {
            char nb[kLimNoteMax + 1]{};
            const auto note = [&](LimTech t) { return std::string(nb, lim_fixed_note(t, nb)); };
            CHECK_STR(note({}).c_str(), "fixed 5-20V offers");
            CHECK_STR(note({true, 12000, 0}).c_str(), "fixed 5-12V offers");
            CHECK_STR(note({true, 5000, 0}).c_str(), "fixed 5V offers");
            CHECK_STR(note({true, 15000, 3250}).c_str(), "fixed 5-15V offers, 3.25A");
            CHECK_STR(note({true, 0, 1500}).c_str(), "fixed 5-20V offers, 1.5A");
            CHECK_STR(note({false, 0, 0}).c_str(), "fixed offers left out");
            CHECK_EQ(note({true, 20000, 4750}).size() <= kLimNoteMax, true);
        }
        char buf[8]{};
        std::size_t n = lim_label(lim_config_watts(27000), buf);
        CHECK_STR(std::string(buf, n).c_str(), "27W");
        LimConfig l1{}; l1.fixed = {true, 9000, 2500}; l1.pps.enabled = false; l1.avs.enabled = false;
        n = lim_label(l1, buf);
        CHECK_EQ(n <= kLimLabelMax, true);
        LimConfig l2{}; l2.fixed.enabled = false; l2.pps = {true, 11000, 0}; l2.avs.enabled = false;
        n = lim_label(l2, buf);
        CHECK_STR(std::string(buf, n).c_str(), "PPS11");
        LimConfig l3{}; l3.avs = {true, 15000, 0};
        n = lim_label(l3, buf);
        CHECK_STR(std::string(buf, n).c_str(), "AVS15");
        // Fixed alone: volts and amps, the 'A' dropped when one over, the volts alone when longer.
        const auto fixed_label = [&](std::uint16_t mv, std::uint16_t ma) {
            LimConfig c{};
            c.fixed = {true, mv, ma};
            return std::string(buf, lim_label(c, buf));
        };
        CHECK_STR(fixed_label(9000, 3000).c_str(), "9V3A");
        CHECK_STR(fixed_label(9000, 1500).c_str(), "9V1.5");
        CHECK_STR(fixed_label(20000, 1500).c_str(), "20V");
        CHECK_STR(fixed_label(9000, 3250).c_str(), "9V");      // 3.25 A does not fit beside the volts and is never rounded up
        CHECK_STR(fixed_label(0, 3250).c_str(), "3.25A");
        CHECK_STR(fixed_label(0, 4800).c_str(), "4.8A");
        LimConfig l4{}; l4.fixed.enabled = false;
        CHECK_STR(std::string(buf, lim_label(l4, buf)).c_str(), "FIX");   // Fixed off: the one constrained
        l4.avs.enabled = false;
        CHECK_STR(std::string(buf, lim_label(l4, buf)).c_str(), "PPS");   // only PPS on
        LimConfig l5{}; l5.fixed.max_mv = 9000; l5.pps.max_ma = 1500;
        CHECK_STR(std::string(buf, lim_label(l5, buf)).c_str(), "9V");    // two constrained, no watts: the Fixed volts
        l5.limit_mw = 27000;
        CHECK_STR(std::string(buf, lim_label(l5, buf)).c_str(), "27W");
        LimConfig l6{}; l6.pps.max_ma = 1500;
        CHECK_STR(std::string(buf, lim_label(l6, buf)).c_str(), "PPS2");
    }

    // ---- the shared 17-byte form (Cmd::PdLimit op 3 and /lim.rec) ----
    {
        LimConfig c{};
        c.fixed = {true, 9000, 2500}; c.pps = {false, 0, 0}; c.avs = {true, 15000, 3000}; c.limit_mw = 45000;
        std::array<std::uint8_t, kLimPackBytes> b{};
        lim_pack(c, b);
        const std::array<std::uint8_t, kLimPackBytes> want{0x05, 0x28, 0x23, 0xC4, 0x09, 0, 0, 0, 0,
                                                           0x98, 0x3A, 0xB8, 0x0B, 0xC8, 0xAF, 0x00, 0x00};
        CHECK_COND(b == want);
        LimConfig d{};
        CHECK_COND(lim_unpack(b, d));
        CHECK_COND(d == c);
        b[0] |= 0x10;
        CHECK_COND(!lim_unpack(b, d));   // an unknown flag bit (bit 3 is keep_cut)
        b[0] = 0;
        CHECK_COND(!lim_unpack(b, d));   // every tech off
    }

    // ---- lim_comeback pure encode/decode/restore ----
    {
        LimConfig cfg{};
        cfg.fixed = {true, 9000, 2500};
        cfg.pps = {true, 11000, 3000};
        cfg.avs = {false, 0, 0};
        const auto enc = k2::limcomeback::encode(cfg);
        const auto dec = k2::limcomeback::decode(enc);
        CHECK_COND(dec.has_value());
        CHECK_COND(*dec == cfg);
        auto bad = enc; bad[9] ^= 1;
        CHECK_COND(!k2::limcomeback::decode(bad).has_value());
        CHECK_COND(k2::limcomeback::should_restore(Mode::Plain, false, true, true));
        CHECK_COND(!k2::limcomeback::should_restore(Mode::Plain, false, true, false));   // stale canary
        CHECK_COND(!k2::limcomeback::should_restore(Mode::Plain, true, true, true));     // warm reset
        CHECK_COND(!k2::limcomeback::should_restore(Mode::OkRdCc1, false, true, true));  // key held
    }

    // ---- arming: the limit is a plain SPR config ----
    {
        Limiter l;
        CHECK_EQ(int(l.status().state), int(LimState::Off));
        CHECK_COND(!l.arm(4999, 0));
        CHECK_COND(!l.arm(100001, 0));
        CHECK_COND(!l.armed());
        CHECK_COND(l.arm(30000, 0));
        CHECK_COND(l.armed());
        CHECK_EQ(int(l.status().state), int(LimState::Armed));
        CHECK_EQ(l.status().limit_mw, 30000);
        l.disarm();
        CHECK_COND(!l.armed());
        CHECK_EQ(int(l.status().why), int(LimWhy::User));
    }

    // ---- a first contract that asks for too much: wait for PS_RDY and quiet line, then forge ----
    {
        Rig r;
        r.lim.arm(30000, r.now);
        r.caps(3);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Negotiating));
        r.request(rq_fixed(5, 5000, 5000));                              // 100 W
        TxMsg m;
        CHECK_COND(!r.tx(m));                                            // no PS_RDY yet
        r.accept_ready(4);                                               // Accept id 4, PS_RDY id 5
        CHECK_EQ(int(r.lim.status().state), int(LimState::Pending));
        r.now += 20;
        r.lim.tick(r.now);
        CHECK_COND(!r.lim.take_tx(m, r.now));                            // quiet time is 50 ms
        CHECK_COND(r.tx(m));
        CHECK_EQ(int(r.lim.status().state), int(LimState::Injected));
        CHECK_EQ(m.len, 8);                                              // 5V3A, 9V3A (higher levels removed)
        CHECK_EQ((m.header >> 9) & 7, 0);                                // the sink's newest MessageID (its Request)
        CHECK_EQ(m.header & 0x0120, 0x0120);                             // spoken as the source
        CHECK_EQ(word(m, 0), fixed(5000, 3000, kFlags1));
        CHECK_EQ(word(m, 1), fixed(9000, 3000));
        CHECK_EQ(r.lim.status().forged_n, 2);
        CHECK_COND(r.lim.status().forged_dup);
        // the sink obeys at pos 2 (9V 3A = 27W): only the charger's Accept and PS_RDY make it Limited
        r.request(rq_fixed(2, 3000, 3000));
        CHECK_EQ(int(r.lim.status().state), int(LimState::Injected));
        r.answer(kCtlAccept, 6);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Injected));
        r.answer(kCtlPsRdy, 7);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));
        CHECK_EQ(r.lim.status().refusals, 0);
        CHECK_COND(!r.tx(m));
    }

    // ---- a strict charger refuses the re-offered Request (hardware 2026-11-24: 5/9/12/15 V, 20 V 5 A, PPS charger -> K2 ->
    // camera charger). After the Reset link: two real lists, our 5/9/12 V list, the sink's Request for 12 V, then the charger's
    // Not_Supported and no Accept; VBUS stayed 15 V while the status said limited. Now: refused, the other ID scheme, give-up.
    {
        LimConfig f12{};
        f12.fixed.max_mv = 12000;
        Rig r;
        r.lim.arm(f12, r.now);
        r.negotiate(0, rq_fixed(4, 3000, 3000));   // Caps 0, Request 0 (15 V), Accept 1, PS_RDY 2
        r.now += 15;
        r.negotiate(3, rq_fixed(4, 3000, 3000));   // the charger's second list: Caps 3, Request 1, Accept 4, PS_RDY 5
        TxMsg m;
        CHECK_COND(r.tx(m));
        CHECK_EQ(unsigned(m.len / 4), 3u);
        CHECK_EQ((m.header >> 9) & 7, 1);          // the sink's Request id 1: the charger drops our list as a retry
        r.rx(hdr(1, 0, 1, kSnk, 1));               // the sink's GoodCRC
        r.request(rq_fixed(3, 3000, 3000));        // Request id 2: 12 V, valid
        CHECK_EQ(int(r.lim.status().state), int(LimState::Injected));   // not limited on the sink's word alone
        r.answer(kCtlNotSupported, 6);
        CHECK_EQ(r.lim.status().refusals, 1);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Pending));
        CHECK_COND(!r.tx(m));                      // the gap between two lists
        CHECK_COND(r.tx(m, kLimGapMs));
        CHECK_COND(!r.lim.status().forged_dup);
        CHECK_EQ((m.header >> 9) & 7, 0);          // fresh: past the charger's 6 and its next (7)
        r.request(rq_fixed(3, 3000, 3000));        // id 3
        r.answer(kCtlNotSupported, 7);
        CHECK_COND(!r.lim.armed());
        CHECK_EQ(int(r.lim.status().why), int(LimWhy::ChargerRefuses));
        CHECK_EQ(r.lim.status().refusals, 2);
        CHECK_COND(r.lim.sink_holds_forged());     // the off path's reset hands the sink the real list
        CHECK_STR(lim_why_name(LimWhy::ChargerRefuses), "the charger refuses re-offers");
    }

    // ---- a refusal by Reject, by silence, by an Accept without PS_RDY; a Not_Supported before the Request is not one ----
    {
        TxMsg m;
        Rig rj;
        rj.lim.arm(30000, rj.now);
        rj.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(rj.tx(m));
        rj.request(rq_fixed(2, 3000, 3000));
        rj.answer(kCtlReject, 3);
        CHECK_EQ(rj.lim.status().refusals, 1);
        CHECK_EQ(int(rj.lim.status().state), int(LimState::Pending));

        Rig si;
        si.lim.arm(30000, si.now);
        si.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(si.tx(m));
        si.request(rq_fixed(2, 3000, 3000));
        si.now += kLimVerifyMs - 5;
        si.lim.tick(si.now);
        CHECK_EQ(si.lim.status().refusals, 0);
        si.now += 10;
        si.lim.tick(si.now);
        CHECK_EQ(si.lim.status().refusals, 1);
        CHECK_EQ(si.lim.status().ignores, 0);      // the sink did answer

        Rig ps;
        ps.lim.arm(30000, ps.now);
        ps.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(ps.tx(m));
        ps.request(rq_fixed(2, 3000, 3000));
        ps.answer(kCtlAccept, 3);
        ps.now += kLimNegMs + 2;
        ps.lim.tick(ps.now);
        CHECK_EQ(ps.lim.status().refusals, 1);

        Rig ma;                                    // the sniffer missed the Accept: PS_RDY still proves it
        ma.lim.arm(30000, ma.now);
        ma.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(ma.tx(m));
        ma.request(rq_fixed(2, 3000, 3000));
        ma.answer(kCtlPsRdy, 4);
        CHECK_EQ(int(ma.lim.status().state), int(LimState::Limited));

        Rig ns;                                    // the charger answers our list itself, then accepts the Request
        ns.lim.arm(30000, ns.now);
        ns.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(ns.tx(m));
        ns.answer(kCtlNotSupported, 3);
        ns.request(rq_fixed(2, 3000, 3000));
        ns.answer(kCtlAccept, 4);
        ns.answer(kCtlPsRdy, 5);
        CHECK_EQ(int(ns.lim.status().state), int(LimState::Limited));
        CHECK_EQ(ns.lim.status().refusals, 0);
    }

    // ---- the sink's newest ID cannot be used: the sink holds it already, or the charger's Accept would carry it ----
    {
        TxMsg m;
        Rig same;
        same.lim.arm(30000, same.now);
        same.snk_id = 5;
        same.negotiate(3, rq_fixed(5, 5000, 5000));   // Caps 3, Request 5, Accept 4, PS_RDY 5: the sink holds 5
        CHECK_COND(same.tx(m));
        CHECK_COND(!same.lim.status().forged_dup);
        CHECK_EQ((m.header >> 9) & 7, 7);             // past 5 and its next (6, which the sink's next Request also takes)
        Rig next;
        next.lim.arm(30000, next.now);
        next.snk_id = 6;
        next.negotiate(3, rq_fixed(5, 5000, 5000));   // Request 6 = the charger's next (its Accept)
        CHECK_COND(next.tx(m));
        CHECK_COND(!next.lim.status().forged_dup);
        CHECK_EQ((m.header >> 9) & 7, 0);             // 6 the Accept's, 7 the sink's next Request's
    }

    // ---- no-op real list (already equals forged): skips injection straight to Limited ----
    {
        const std::uint32_t small_caps[2] = {fixed(5000, 3000, kFlags1), fixed(9000, 3000)};
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(2, 3000, 3000), small_caps);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));
        TxMsg m;
        CHECK_COND(!r.tx(m));
        CHECK_EQ(r.lim.status().injections, 0);
    }

    // ---- seeded mid-contract: differs -> Pending (forged immediately); identical -> Limited ----
    {
        Rig r;
        r.negotiate(2, rq_fixed(4, 3000, 3000));   // 15 V 3 A
        r.now += 60;
        CHECK_COND(r.lim.arm(10000, r.now, &r.watch));
        CHECK_EQ(int(r.lim.status().state), int(LimState::Pending));
        TxMsg m;
        CHECK_COND(r.tx(m));
        CHECK_EQ(m.len, 4);
        CHECK_EQ(word(m, 0), fixed(5000, 2000, kFlags1));
        CHECK_COND(r.lim.status().forged_dup);     // the seed carries the sink's newest ID too
        CHECK_EQ((m.header >> 9) & 7, 0);
        r.request(rq_fixed(1, 2000, 2000));
        r.answer(kCtlAccept, 5);
        r.answer(kCtlPsRdy, 6);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));

        // Even if current draw is 9V 1A (<10W), charger's cached caps differ (contain 20V 5A), so seed still forges!
        Rig idle_sink;
        idle_sink.negotiate(0, rq_fixed(2, 1000, 1000));
        idle_sink.lim.arm(10000, idle_sink.now, &idle_sink.watch);
        CHECK_EQ(int(idle_sink.lim.status().state), int(LimState::Pending));

        // Charger caps with nothing differing -> Limited immediately.
        const std::uint32_t small_caps[1] = {fixed(5000, 2000, kFlags1)};
        Rig w;
        w.negotiate(0, rq_fixed(1, 2000, 2000), small_caps);
        w.lim.arm(10000, w.now, &w.watch);
        CHECK_EQ(int(w.lim.status().state), int(LimState::Limited));
    }

    // ---- Injected timeout retries (never deadlocks in Armed) with an ID the sink does not hold yet ----
    {
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(5, 5000, 5000));   // last charger ID = 2
        TxMsg m1, m2;
        CHECK_COND(r.tx(m1));
        CHECK_EQ((m1.header >> 9) & 7, 0);   // the sink's newest (its Request)
        r.now += kLimVerifyMs + 5;
        r.lim.tick(r.now);
        CHECK_EQ(r.lim.status().ignores, 1);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Pending));   // NOT Armed deadlock!
        r.now += kLimGapMs;
        CHECK_COND(r.tx(m2));
        CHECK_EQ((m2.header >> 9) & 7, 4);   // the sink holds 0 now: fresh, past the charger's 2, its next 3 and the sink's next 1
        r.now += kLimVerifyMs + 5;
        r.lim.tick(r.now);
        CHECK_COND(!r.lim.armed());
        CHECK_EQ(int(r.lim.status().why), int(LimWhy::SinkIgnores));
    }

    // ---- Sink Get_Source_Cap followed by charger caps does NOT falsely blame ChargerResets ----
    {
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(5, 5000, 5000));
        TxMsg m;
        CHECK_COND(r.tx(m));
        r.rx(hdr(kCtlGetSourceCap, 0, 2, kSnk, 3));
        r.now += 20;
        r.caps(6);   // charger answers Get_Source_Cap within kLimBlameMs
        CHECK_EQ(r.lim.status().rejects, 0);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Negotiating));
    }

    // ---- Hard Reset and Soft Reset rejection attribution ----
    {
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(5, 5000, 5000));
        TxMsg m;
        CHECK_COND(r.tx(m));
        r.request(rq_fixed(2, 3000, 3000));
        r.now += 40;
        r.lim.on_hard_reset(r.now);
        CHECK_EQ(r.lim.status().rejects, 1);
        r.now += 1500;
        r.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(r.tx(m));
        r.now += 30;
        r.lim.on_hard_reset(r.now);
        CHECK_COND(!r.lim.armed());
        CHECK_EQ(int(r.lim.status().why), int(LimWhy::SinkResets));

        Rig sc;
        sc.lim.arm(30000, sc.now);
        for (int k = 0; k < 2; k++) {
            sc.negotiate(0, rq_fixed(5, 5000, 5000));
            CHECK_COND(sc.tx(m));
            sc.now += 10;
            sc.rx(hdr(13, 0, 2, kSrc, 7));
            sc.now += 1500;
        }
        CHECK_COND(!sc.lim.armed());
        CHECK_EQ(int(sc.lim.status().why), int(LimWhy::ChargerResets));
    }

    // ---- rate cap, EPR exit, detach, gate, picks ----
    {
        Rig r;
        r.lim.arm(30000, r.now);
        TxMsg m;
        for (int i = 0; i < 40 && r.lim.armed(); i++) {
            r.negotiate(0, rq_fixed(5, 5000, 5000));
            r.tx(m);
            r.request(rq_fixed(2, 3000, 3000));
            r.accept_ready(3);
            r.now += 1200;
            r.lim.tick(r.now);
        }
        CHECK_COND(!r.lim.armed());
        CHECK_EQ(int(r.lim.status().why), int(LimWhy::Rate));
        CHECK_EQ(r.lim.status().injections, kLimMaxInjections);

        Rig epr;
        epr.lim.arm(30000, epr.now);
        epr.rx(hdr(0x11, 1, 2, kSrc, 0, true), {0x00, 0x80, 0, 0});
        CHECK_EQ(int(epr.lim.status().why), int(LimWhy::Epr));

        Rig dt;
        dt.lim.arm(10000, dt.now);
        dt.negotiate(0, rq_fixed(4, 3000, 3000));
        CHECK_COND(dt.tx(m));
        dt.request(rq_fixed(1, 2000, 2000));
        dt.lim.on_detach();
        CHECK_EQ(int(dt.lim.status().state), int(LimState::Armed));
        CHECK_EQ(dt.lim.status().req_pos, 0);
        CHECK_EQ(dt.lim.status().forged_n, 0);

        CHECK_EQ(int(lim_gate({false}, 30000)), int(LimRefusal::None));
        CHECK_EQ(int(lim_gate({false}, kLimMinMw - 1)), int(LimRefusal::BadLimit));
        CHECK_EQ(int(lim_gate({true}, 30000)), int(LimRefusal::Busy));
    }

    // ---- the forged list ends before the first object above the limit (hardware 2026-11-24, 100 W charger -> K2 -> bank) ----
    // From a 9 V contract, re-armed Fixed 15V/3A: a 0 mA placeholder kept 20 V at position 4 for the PPS behind it, and the bank
    // asked for it at 0 mA (RDO 0x41000000): the charger served 20 V. No placeholder is ever offered now; the PPS goes with the cut.
    {
        const std::uint32_t bank[5] = {fixed(5000, 3000, kFlags1), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                                       pps(21000, 3300, 5000)};
        LimConfig f15{};
        f15.fixed.max_mv = 15000;
        f15.fixed.max_ma = 3000;
        Rig r;
        r.negotiate(0, rq_fixed(2, 3000, 3000), bank);   // the 9 V contract the 30 W limit left
        CHECK_COND(r.lim.arm(f15, r.now, &r.watch));
        TxMsg m;
        CHECK_COND(r.tx(m));
        CHECK_EQ(unsigned(m.len / 4), 3u);                // 5 / 9 / 15 V: nothing above the limit to take
        CHECK_EQ(word(m, 2), fixed(15000, 3000));
        r.request(rq_fixed(3, 3000, 3000));
        r.answer(kCtlAccept, 3);
        r.answer(kCtlPsRdy, 4);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));
        // position 4 is outside the list the sink holds: never valid, re-offered, then counted
        r.request(0x41000000u);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Negotiating));
        r.accept_ready(5);
        CHECK_COND(r.tx(m, kLimGapMs));
        CHECK_EQ(unsigned(m.len / 4), 3u);
        r.request(0x41000000u);
        CHECK_EQ(r.lim.status().ignores, 1);
    }

    // ---- Fixed off on a charger whose fixed objects come before its APDOs: no list without placeholders, so the limit stops ----
    {
        const std::uint32_t lead5[3] = {fixed(5000, 3000, kFlags1), pps(11000, 3300, 5000), fixed(9000, 3000)};
        const std::uint32_t ord[3] = {fixed(5000, 3000, kFlags1), fixed(9000, 3000), pps(11000, 3300, 5000)};
        LimConfig ppsonly{};
        ppsonly.fixed.enabled = false;
        ppsonly.pps = {true, 9000, 0};
        CHECK_COND(fits(lead5, ppsonly));             // 5 V then the APDO: PPS only works
        CHECK_COND(!fits(ord, ppsonly));              // 9 V before it: only 5 V 100 mA would be left
        CHECK_COND(fits(ord, lim_config_watts(10000)));   // a low Fixed limit leaving 5 V alone is still a limit
        Rig r;
        r.lim.arm(ppsonly, r.now);
        r.negotiate(0, rq_fixed(2, 3000, 3000), ord);
        CHECK_COND(!r.lim.armed());
        CHECK_EQ(int(r.lim.status().why), int(LimWhy::NoFit));
        TxMsg m;
        CHECK_COND(!r.tx(m));
        Rig s;                                            // seeded on that list: stops at once
        s.negotiate(0, rq_fixed(2, 3000, 3000), ord);
        CHECK_COND(s.lim.arm(ppsonly, s.now, &s.watch));
        CHECK_EQ(int(s.lim.status().why), int(LimWhy::NoFit));
        CHECK_COND(!s.lim.sink_holds_forged());
    }

    // ---- the sink keeps a forged list past a stop: only a real list, a Hard Reset or a detach hands the charger's back ----
    {
        TxMsg m;
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(!r.lim.sink_holds_forged());
        CHECK_COND(r.tx(m));
        CHECK_COND(r.lim.sink_holds_forged());
        r.request(rq_fixed(2, 3000, 3000));
        r.lim.disarm();
        CHECK_COND(r.lim.sink_holds_forged());          // off, yet the sink is still on 9 V 3 A from our list
        r.caps(3);
        CHECK_COND(!r.lim.sink_holds_forged());         // the charger's own list reached it

        Rig g;                                            // a give-up leaves the last list with the sink too
        g.lim.arm(30000, g.now);
        g.negotiate(0, rq_fixed(5, 5000, 5000));
        for (int i = 0; i < 4 && g.lim.armed(); i++) {
            g.tx(m, kLimGapMs);
            g.now += kLimVerifyMs + 1;
            g.lim.tick(g.now);
        }
        CHECK_EQ(int(g.lim.status().why), int(LimWhy::SinkIgnores));
        CHECK_COND(g.lim.sink_holds_forged());
        g.lim.on_hard_reset(g.now);
        CHECK_COND(!g.lim.sink_holds_forged());

        Rig d;
        d.lim.arm(30000, d.now);
        d.negotiate(0, rq_fixed(5, 5000, 5000));
        CHECK_COND(d.tx(m));
        d.lim.disarm();
        d.lim.on_detach();
        CHECK_COND(!d.lim.sink_holds_forged());
    }

    // ---- re-armed to a limit the charger's list already meets: the sink, still on the old forged list, gets the real one ----
    {
        const std::uint32_t c45[3] = {fixed(5000, 3000, kFlags1), fixed(9000, 3000), fixed(15000, 3000)};
        TxMsg m;
        Rig r;
        r.lim.arm(30000, r.now);
        r.negotiate(0, rq_fixed(3, 3000, 3000), c45);
        CHECK_COND(r.tx(m));
        CHECK_EQ(unsigned(m.len / 4), 2u);
        r.request(rq_fixed(2, 3000, 3000));
        r.accept_ready(3);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));
        CHECK_COND(r.lim.arm(45000, r.now, &r.watch));   // nothing left to clamp
        CHECK_COND(r.tx(m, kLimGapMs));
        CHECK_EQ(unsigned(m.len / 4), 3u);
        CHECK_EQ(word(m, 2), c45[2]);
        r.request(rq_fixed(3, 3000, 3000));
        r.answer(kCtlAccept, 5);
        r.answer(kCtlPsRdy, 6);
        CHECK_EQ(int(r.lim.status().state), int(LimState::Limited));
        CHECK_COND(!r.lim.sink_holds_forged());          // it was the charger's own list: off has nothing to undo
    }

    // ---- the Max A picker: Max, then 0.25 A up in 0.25 A steps to the offer, the offer's exact maximum last ----
    {
        const auto amps = [](std::uint16_t offer) {
            std::string s;
            for (int i = 0; i < lim_amp_count(offer); i++) s += std::to_string(lim_amp_at(offer, i)) + " ";
            return s;
        };
        CHECK_STR(amps(3000).c_str(), "0 250 500 750 1000 1250 1500 1750 2000 2250 2500 2750 3000 ");
        CHECK_STR(amps(3250).c_str(), "0 250 500 750 1000 1250 1500 1750 2000 2250 2500 2750 3000 3250 ");
        CHECK_STR(amps(4800).c_str(), "0 250 500 750 1000 1250 1500 1750 2000 2250 2500 2750 3000 3250 3500 3750 4000 4250 4500 4750 4800 ");
        CHECK_STR(amps(1000).c_str(), "0 250 500 750 1000 ");
        CHECK_STR(amps(600).c_str(), "0 250 500 600 ");
        CHECK_STR(amps(200).c_str(), "0 200 ");   // under the 0.25 A floor: the offer alone
        CHECK_STR(amps(0).c_str(), "0 ");
        CHECK_EQ(lim_amp_count(5000), 21);

        // The offer current behind a voltage. Fixed: that voltage's object (0 V: the highest fixed current).
        const std::uint32_t raw[] = {fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3250), fixed(20000, 5000),
                                     pps(11000, 5000, 5000), pps(21000, 3300, 3000)};
        Pdo p[std::size(raw)];
        for (std::size_t i = 0; i < std::size(raw); i++) p[i] = decode_pdo(raw[i]);
        CHECK_EQ(lim_fixed_offer_ma(p, 5000), 3000);
        CHECK_EQ(lim_fixed_offer_ma(p, 15000), 3250);
        CHECK_EQ(lim_fixed_offer_ma(p, 20000), 5000);
        CHECK_EQ(lim_fixed_offer_ma(p, 0), 5000);
        CHECK_EQ(lim_fixed_offer_ma(p, 12000), 0);   // no such offer
        // PPS: the highest current among the APDOs whose range covers the voltage (0 V: the highest PPS current).
        CHECK_EQ(lim_pps_offer_ma(p, 5000), 5000);
        CHECK_EQ(lim_pps_offer_ma(p, 11000), 5000);
        CHECK_EQ(lim_pps_offer_ma(p, 4000), 3000);    // only the 3.3-21 V object covers 4 V
        CHECK_EQ(lim_pps_offer_ma(p, 15000), 3000);
        CHECK_EQ(lim_pps_offer_ma(p, 0), 5000);
        CHECK_EQ(lim_pps_offer_ma(std::span<const Pdo>(p, 4), 9000), 0);   // no PPS at all
        // SPR AVS: 15 V the 9-15 V field, Max the 15-20 V field, the highest over two APDOs; an EPR AVS never counts.
        const Pdo a[] = {decode_pdo(spr_avs(3000, 2250)), decode_pdo(spr_avs(3250, 0)), decode_pdo(0xD0000000u | (280u << 17) | (150u << 8) | 140u),
                         decode_pdo(fixed(5000, 3000))};
        CHECK_EQ(lim_avs_offer_ma(a, 15000), 3250);
        CHECK_EQ(lim_avs_offer_ma(std::span<const Pdo>(a, 1), 15000), 3000);
        CHECK_EQ(lim_avs_offer_ma(std::span<const Pdo>(a, 1), 0), 2250);
        CHECK_EQ(lim_avs_offer_ma(a, 0), 3250);      // the 15 V-only object's Max is its 15 V current
        CHECK_EQ(lim_avs_offer_ma(std::span<const Pdo>(a + 2, 2), 0), 0);
    }
    {
        // Hardware 2026-11-26: Fixed capped at 15 V with PPS left at Max forged 4 PDOs and no PPS. Positions are kept (the charger
        // reads the Request against its real list), so the 20 V object at position 5 ends the list and the PPS at 6 goes with it.
        // Pinned on purpose: keeping PPS would need position 5 kept as 20 V (no voltage cap) or a placeholder (never offered).
        LimConfig c{};
        c.fixed.max_mv = 15000;
        std::uint32_t f[7]{};
        CHECK_EQ(forge_caps(kCaps, c, f), 4u);
        CHECK_EQ(f[3], fixed(15000, 3000));
        c.fixed.max_mv = 20000;   // nothing above the cut: the PPS stays
        CHECK_EQ(forge_caps(kCaps, c, f), 6u);
        // keep_cut: the cutting fixed object stays at one current step, so the PPS keeps its position
        c.fixed.max_mv = 15000;
        c.keep_cut = true;
        CHECK_EQ(forge_caps(kCaps, c, f), 6u);
        CHECK_EQ(f[3], fixed(15000, 3000));
        CHECK_EQ(f[4], fixed(20000, kLimStepMa));
        CHECK_EQ(f[5], kCaps[5]);
        CHECK_COND(request_complies(rq_fixed(5, kLimStepMa, kLimStepMa), kCaps, {f, 6}, c));
        CHECK_COND(!request_complies(rq_fixed(5, 500, 500), kCaps, {f, 6}, c));
        CHECK_COND(request_complies(rq_pps(6, 9000, 3000), kCaps, {f, 6}, c));
        std::array<std::uint8_t, kLimPackBytes> pk{};
        LimConfig back{};
        lim_pack(c, pk);
        CHECK_COND(lim_unpack(pk, back) && back == c);
        // nothing behind the cut to keep: the list still ends there
        const std::uint32_t fx_only[] = {kCaps[0], kCaps[1], kCaps[2], kCaps[3], kCaps[4]};
        CHECK_EQ(forge_caps(fx_only, c, f), 4u);
    }
    {
        // The power picker: the fixed offers' whole watts, ascending, no doubles, all below the charger's best.
        std::vector<Pdo> p;
        for (std::uint32_t w : {fixed(5000, 3000), fixed(20000, 5000), fixed(9000, 3000), fixed(15000, 1800), fixed(12000, 3000),
                                fixed(5000, 500), pps(11000, 3300, 5000)})
            p.push_back(decode_pdo(w));
        LimPick k[4]{};
        CHECK_EQ(lim_picks(p, k), 3u);   // 2.5 W is under the floor, 100 W is the best, 27 W is there once
        CHECK_EQ(k[0].mw, 15000u); CHECK_EQ(k[0].mv, 5000); CHECK_EQ(k[0].ma, 3000);
        CHECK_EQ(k[1].mw, 27000u); CHECK_EQ(k[1].mv, 9000);
        CHECK_EQ(k[2].mw, 36000u); CHECK_EQ(k[2].mv, 12000);
        CHECK_EQ(lim_picks(p, std::span(k).first(1)), 1u);
        CHECK_EQ(lim_picks({}, k), 0u);
    }
    {
        // Battery and Variable objects: a battery Request asks for power (250 mW units), a variable one for current; caps clamp both.
        const std::uint32_t batt = 0x40000000u | (12000 / 50) << 20 | (5000 / 50) << 10 | 30000 / 250;
        const std::uint32_t var = 0x80000000u | (12000 / 50) << 20 | (5000 / 50) << 10 | 3000 / 10;
        const std::uint32_t caps[] = {fixed(5000, 3000), batt, var};
        CHECK_EQ(request_mw(2u << 28 | (20000 / 250) << 10 | 30000 / 250, caps), 20000u);
        CHECK_EQ(request_mw(rq_fixed(1, 2000, 3000), caps), 10000u);
        CHECK_EQ(request_mw(rq_fixed(4, 2000, 3000), caps), 0u);   // past the list
        CHECK_EQ(request_mw(rq_fixed(0, 2000, 3000), caps), 0u);
        LimConfig c{};
        c.fixed.max_ma = 1000;
        std::uint32_t f[7]{};
        CHECK_EQ(forge_caps(caps, c, f), 3u);
        CHECK_EQ(f[1] & 0x3FFu, 12000u * 1000 / 1000 / 250);   // 12 V x 1 A in 250 mW units
        CHECK_EQ(f[1] & ~0x3FFu, batt & ~0x3FFu);
        CHECK_EQ(f[2], (var & ~0x3FFu) | 100u);
        CHECK_COND(request_complies(2u << 28 | 48 << 10 | 48, caps, {f, 3}, c));
        CHECK_COND(!request_complies(2u << 28 | 49 << 10 | 49, caps, {f, 3}, c));
        CHECK_COND(!request_complies(2u << 28 | 48 << 10 | 49, caps, {f, 3}, c));                // the maximum counts too ...
        CHECK_COND(request_complies(2u << 28 | 1u << 27 | 48 << 10 | 49, caps, {f, 3}, c));      // ... but not as a GiveBack minimum
    }
    return test_report("test_pd_limiter");
}
