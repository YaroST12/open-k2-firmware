// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A saved result's provenance (k2/chargertest/provenance.hpp): the build id parse, the record codec, what the charger saw, the cell texts,
// and the two carriers: the list sidecar (version 3) and the PD Spec section (wire version 4).
#include <array>
#include <cstring>
#include <string>

#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/fw_id.hpp"
#include "k2/pd/emrec.hpp"
#include "test_util.h"

using namespace k2;
namespace pv = k2::provenance;
namespace rc = k2::report_card;

static_assert(pv::kBytes == rc::kSideProv && pv::kBytes == specsec::kToolProv);

static void test_parse_fw() {
    constexpr FwId a = parse_fw("1.4.2-3-abcd1234");
    static_assert(a.known && a.major == 1 && a.minor == 4 && a.patch == 2 && a.iter == 3 && a.hash == 0xABCD1234u && !a.dirty);
    const FwId d = parse_fw("1.0.0-99999-26b245ac-dirty");
    CHECK_EQ(d.known, 1); CHECK_EQ(d.iter, 99999u); CHECK_EQ(d.hash, 0x26B245ACu); CHECK_EQ(d.dirty, 1);
    CHECK_EQ(parse_fw("0.0.0-0-unknown").known, 0);   // version.cpp's fallback: no build id
    CHECK_EQ(parse_fw("0.0.0-0-1234abc").known, 1);   // an untagged tree still has its commit
    CHECK_EQ(parse_fw("1.4.2-3-abcd1234ef").hash, 0xABCD1234u);
    CHECK_EQ(parse_fw("1.4.2-3-abcd1234-wip").known, 0);
    CHECK_EQ(parse_fw("1.4-3-abcd1234").known, 0);
    CHECK_EQ(parse_fw("").known, 0);
}

static pd::Emarker emk(std::uint32_t vdm, std::uint32_t idh, std::uint32_t product, std::uint32_t vdo1) {
    std::array<std::uint8_t, 20> raw{};
    const std::uint32_t v[5] = {vdm, idh, 0, product, vdo1};
    for (unsigned i = 0; i < 5; ++i)
        for (unsigned b = 0; b < 4; ++b) raw[4 * i + b] = std::uint8_t(v[i] >> (8 * b));
    return pd::parse_emarker(raw, 5);
}
static pd::Emarker builtin(unsigned id) {
    const auto& b = emrec::builtin_info(id);
    return emk(b.vdos[0], b.vdos[1], b.vdos[3], b.vdos[4]);
}

static void test_codec_round_trip() {
    pv::Prov p;
    p.fw = parse_fw("1.4.2-70000-abcd1234-dirty");
    p.seen = pv::Seen::Spoof; p.active = true; p.epr = true;
    p.max_a = 5; p.max_v = 50; p.speed = 4; p.builtin = 3; p.seq = 0x1234;
    p.vid = 0x2717; p.pid = 0x4051; p.vdo1 = 0x000A2640u; p.vdo2 = 0x12345678u;
    std::array<std::uint8_t, pv::kBytes> b{};
    pv::encode(p, b);
    pv::Prov q;
    CHECK_EQ(pv::decode(b, q), 1);
    CHECK_EQ(q == p, 1);
    p.fw.iter = 0x2000000u;   // past 24 bits: saturates
    pv::encode(p, b);
    CHECK_EQ(pv::decode(b, q), 1); CHECK_EQ(q.fw.iter, 0xFFFFFFu);
    CHECK_EQ(pv::decode(std::span<const std::uint8_t>(b).first(29), q), 0);
    b[0] = 2;
    CHECK_EQ(pv::decode(b, q), 0);   // a newer layout is not read as this one
}

static void test_classify() {
    const FwId fw = parse_fw("1.4.2-3-abcd1234");
    const pd::Emarker mi = builtin(emrec::kXiaomi6aId), epr = builtin(emrec::kEprId), none{};
    pv::Facts f;
    // the spoof answered the charger: its identity, as the charger read it
    f.spoof_run = true; f.asked = 2; f.answered = 2; f.spoof = &mi; f.real = &none; f.builtin = emrec::kXiaomi6aId + 1;
    pv::Prov p = pv::classify(f, fw);
    CHECK_EQ(int(p.seen), int(pv::Seen::Spoof)); CHECK_EQ(p.vid, 0x2717); CHECK_EQ(p.max_a, 5); CHECK_EQ(p.max_v, 20); CHECK_EQ(p.epr, 0);
    CHECK_EQ(p.builtin, emrec::kXiaomi6aId + 1); CHECK_EQ(p.seq, 0); CHECK_EQ(p.fw == fw, 1);
    char t[32];
    pv::cable_short(p, t, sizeof t); CHECK_STR(t, "Spoof Xiaomi 6A");
    // asked and never answered: the charger saw no e-marker, whatever the real cable is
    f.answered = 0; f.real = &epr;
    CHECK_EQ(int(pv::classify(f, fw).seen), int(pv::Seen::NoEmarker));
    // the spoof was never asked: the real cable's e-marker when one was heard
    f.asked = 0;
    p = pv::classify(f, fw);
    CHECK_EQ(int(p.seen), int(pv::Seen::Emarker)); CHECK_EQ(p.vid, 0x2B01); CHECK_EQ(p.epr, 1); CHECK_EQ(p.vdo1, 0x000A2640u); CHECK_EQ(p.builtin, 0);
    pv::cable_short(p, t, sizeof t); CHECK_STR(t, "5A 50V EPR");
    // no spoof, no e-marker: not read (the K2 cannot hear a request without a spoof)
    f = {}; f.real = &none;
    p = pv::classify(f, fw);
    CHECK_EQ(int(p.seen), int(pv::Seen::NotRead)); CHECK_EQ(p.vid, 0);
    pv::cable_short(p, t, sizeof t); CHECK_STR(t, "Not read");
    // no spoof, the real cable read: counters left by an older arm do not count
    f.asked = 5; f.answered = 5; f.real = &epr;
    CHECK_EQ(int(pv::classify(f, fw).seen), int(pv::Seen::Emarker));
    // a saved clone answered
    f = {}; f.spoof_run = true; f.asked = 1; f.answered = 1; f.spoof = &epr; f.seq = 7;
    p = pv::classify(f, fw);
    CHECK_EQ(p.seq, 7); pv::cable_short(p, t, sizeof t); CHECK_STR(t, "Spoof clone");
    p.seen = pv::Seen::NoEmarker; pv::cable_short(p, t, sizeof t); CHECK_STR(t, "No e-marker");
    // the generic built-in is id 0: stored as 1
    p.seen = pv::Seen::Spoof; p.builtin = 1; pv::cable_short(p, t, sizeof t); CHECK_STR(t, "Spoof generic 20V 5A");
    // the session dropped its reading but the run kept the e-marker's limits: a heard e-marker, no identity
    f = {}; f.real = &none; f.kept_mv = 50000; f.kept_ma = 5000;
    p = pv::classify(f, fw);
    CHECK_EQ(int(p.seen), int(pv::Seen::Emarker)); CHECK_EQ(p.vid, 0); CHECK_EQ(p.max_a, 5); CHECK_EQ(p.max_v, 50);
    pv::cable_short(p, t, sizeof t); CHECK_STR(t, "5A 50V");
    f.real = &epr;   // a live reading wins
    CHECK_EQ(pv::classify(f, fw).vid, 0x2B01);
}

static void test_fw_text() {
    char t[40];
    CHECK_EQ(pv::fw_short(parse_fw("1.4.2-3-abcd1234"), t, sizeof t), 7u); CHECK_STR(t, "1.4.2-3");
    pv::fw_long(parse_fw("1.4.2-3-0bcd1234-dirty"), t, sizeof t); CHECK_STR(t, "1.4.2-3-0bcd1234-dirty");
    pv::fw_long(parse_fw("10.20.30-99999-abcd1234-dirty"), t, sizeof t); CHECK_STR(t, "10.20.30-99999-abcd1234-dirty");
    pv::fw_short(FwId{}, t, sizeof t); CHECK_STR(t, "n/a");
}

static rc::ListTag two_pdos() {
    pd::Pdo p[2];
    p[0].raw = 100u << 10 | 300u; p[1].raw = 400u << 10 | 300u; p[1].max_mw = 60000;
    return rc::make_list({p, 2}, 2, 0);
}

static void test_sidecar_v3() {
    const rc::ListTag t = two_pdos();
    std::array<std::uint8_t, pv::kBytes> prov{};
    pv::Prov p; p.fw = parse_fw("1.4.2-3-abcd1234"); p.seen = pv::Seen::NoEmarker;
    pv::encode(p, prov);
    std::array<std::uint8_t, rc::kSideMaxV3> b{};
    const std::size_t n = rc::side_encode(0x1111, 9, t, b, prov);
    CHECK_EQ(n, rc::kSideHead + 8 + pv::kBytes); CHECK_EQ(b[0], 3);
    std::uint32_t fp = 0, sid = 0; rc::ListTag back; std::span<const std::uint8_t> got;
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, back, &got), 1);
    CHECK_EQ(fp, 0x1111u); CHECK_EQ(sid, 9u); CHECK_EQ(back.same_list(t), 1); CHECK_EQ(got.size(), pv::kBytes);
    CHECK_EQ(std::memcmp(got.data(), prov.data(), pv::kBytes), 0);
    CHECK_EQ(rc::side_prov(std::span<const std::uint8_t>(b).first(n), 0x1111).size(), pv::kBytes);
    CHECK_EQ(rc::side_prov(std::span<const std::uint8_t>(b).first(n), 0x2222).size(), 0u);   // another card's: none
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n - 1), fp, sid, back), 0);
    // a v2 sidecar reads on with no provenance, and takes one in place
    const std::size_t n2 = rc::side_encode(0x1111, 9, t, b);
    CHECK_EQ(b[0], 2);
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n2), fp, sid, back, &got), 1); CHECK_EQ(got.size(), 0u);
    CHECK_EQ(rc::side_prov(std::span<const std::uint8_t>(b).first(n2), 0x1111).size(), 0u);
    CHECK_EQ(rc::side_with_prov(b, n2, 0x1111, prov), int(n));
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, back, &got), 1);
    CHECK_EQ(sid, 9u); CHECK_EQ(back.same_list(t), 1); CHECK_EQ(got.size(), pv::kBytes);
    CHECK_EQ(rc::side_with_prov(b, n, 0x2222, prov), 0);   // not this card's
    b[0] = 1;
    CHECK_EQ(rc::side_with_prov(b, n2, 0x1111, prov), -1);   // a legacy clamped list stays as it is
    // the provenance alone: sid 0, no list
    const std::size_t n0 = rc::side_encode(0x3333, 0, rc::ListTag{}, b, prov);
    CHECK_EQ(n0, rc::kSideHead + pv::kBytes);
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n0), fp, sid, back, &got), 1); CHECK_EQ(sid, 0u); CHECK_EQ(back.n, 0);
}

// Version 4 / 5: the provenance, then the identity record. side_prov reads the first part of either tail, side_ident only a v4 / v5 one;
// a v3 sidecar grows into a v5 in place; an unknown version is refused.
static void test_sidecar_v4() {
    const rc::ListTag t = two_pdos();
    std::array<std::uint8_t, rc::kSideTail> tail{};
    for (std::size_t i = 0; i < pv::kBytes; ++i) tail[i] = std::uint8_t(i + 1);
    const std::uint32_t vdos[4] = {0x18000000u | 0x2B01u, 0, 0x00100200u, 0x11u};
    rc::ident_encode(k2::pd::IdOut::Ack, vdos, std::span<std::uint8_t, rc::kSideIdent>(tail.data() + pv::kBytes, rc::kSideIdent));
    CHECK_EQ(tail[pv::kBytes], rc::kIdentVersion); CHECK_EQ(tail[pv::kBytes + 1], 1); CHECK_EQ(tail[pv::kBytes + 2], 4);
    std::array<std::uint8_t, rc::kSideMaxV4> b{};
    const std::size_t n = rc::side_encode(0x1111, 9, t, b, tail);
    CHECK_EQ(n, rc::kSideHead + 8 + rc::kSideTail); CHECK_EQ(b[0], 5);   // v5: the v4 layout, the list may be a whole EPR list
    const auto in = std::span<const std::uint8_t>(b).first(n);
    std::uint32_t fp = 0, sid = 0; rc::ListTag back; std::span<const std::uint8_t> got;
    CHECK_EQ(rc::side_decode(in, fp, sid, back, &got), 1);
    CHECK_EQ(sid, 9u); CHECK_EQ(back.same_list(t), 1); CHECK_EQ(got.size(), pv::kBytes); CHECK_EQ(got[0], 1);
    CHECK_EQ(rc::side_prov(in, 0x1111).size(), pv::kBytes);
    CHECK_EQ(rc::side_ident(in, 0x1111).size(), rc::kSideIdent);
    CHECK_EQ(rc::side_ident(in, 0x1111)[5], 0x2B);                 // the ID header's VID high byte (VDO 0 at offset 4)
    CHECK_EQ(rc::side_ident(in, 0x2222).size(), 0u);               // another card's
    CHECK_EQ(rc::side_decode(in.first(n - 1), fp, sid, back), 0);
    b[0] = 4;
    CHECK_EQ(rc::side_decode(in, fp, sid, back), 1);               // a v4 one (1.4.2) reads the same
    CHECK_EQ(rc::side_ident(in, 0x1111).size(), rc::kSideIdent);
    b[0] = 6;
    CHECK_EQ(rc::side_decode(in, fp, sid, back), 0);               // a later version this build does not know
    b[0] = 5;
    // a v3 sidecar has provenance and no identity, and grows into a v4 in place
    const std::size_t n3 = rc::side_encode(0x1111, 9, t, b, std::span<const std::uint8_t>(tail).first(pv::kBytes));
    CHECK_EQ(b[0], 3);
    CHECK_EQ(rc::side_ident(std::span<const std::uint8_t>(b).first(n3), 0x1111).size(), 0u);
    CHECK_EQ(rc::side_with_prov(b, n3, 0x1111, tail), int(n));
    CHECK_EQ(b[0], 5);
    CHECK_EQ(rc::side_ident(std::span<const std::uint8_t>(b).first(n), 0x1111).size(), rc::kSideIdent);
    // outcomes other than an ACK keep no VDOs
    std::array<std::uint8_t, rc::kSideIdent> rec{};
    rc::ident_encode(k2::pd::IdOut::NoReply, vdos, rec);
    CHECK_EQ(rec[1], std::uint8_t(k2::pd::IdOut::NoReply)); CHECK_EQ(rec[2], 0); CHECK_EQ(rec[4], 0);
}

static void test_spec_wire_v4() {
    std::array<specsec::sc::Agg, specsec::sc::kChecks> agg{};
    specsec::ToolWire w{};
    std::size_t n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    CHECK_EQ(n, specsec::kToolWireV5);
    specsec::ToolResult a;
    CHECK_EQ(specsec::from_wire(w.data(), n, a), 1);
    CHECK_EQ(specsec::wire_prov(w.data(), n).size(), 0u);
    std::array<std::uint8_t, pv::kBytes> prov{};
    pv::Prov p; p.fw = parse_fw("1.4.2-3-abcd1234"); p.seen = pv::Seen::Spoof; p.builtin = 2;
    pv::encode(p, prov);
    const std::size_t n4 = specsec::put_prov(w, n, prov);
    CHECK_EQ(n4, n + pv::kBytes); CHECK_EQ(specsec::wire_version(w.data(), n4), 6u);
    CHECK_EQ(specsec::wire_valid(w.data(), n4), 1);
    specsec::ToolResult b;
    CHECK_EQ(specsec::from_wire(w.data(), n4, b), 1);
    CHECK_EQ(b.same(a), 1); CHECK_EQ(int(b.meta.ver), 3);   // the cells read as version 3 (the QR record keeps its form)
    specsec::put_seq(w.data(), n4, 77);
    CHECK_EQ(specsec::get_seq(w.data(), n4), 77);
    pv::Prov q;
    CHECK_EQ(pv::decode(specsec::wire_prov(w.data(), n4), q), 1); CHECK_EQ(q == p, 1);
    CHECK_EQ(specsec::put_prov(w, n4, prov), n4);   // already v6: unchanged
    // with long counts
    agg[0].fails = 300;
    n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    CHECK_EQ(n, specsec::kToolWireV5 + 2);
    const std::size_t m = specsec::put_prov(w, n, prov);
    CHECK_EQ(m, specsec::kToolWireBytes - 2 * (specsec::kToolExtMax - 1));
    CHECK_EQ(specsec::wire_valid(w.data(), m), 1);
    CHECK_EQ(specsec::get_fails(w.data(), m, 0), 0u + specsec::get_fails(w.data(), n, 0));
    CHECK_EQ(specsec::wire_valid(w.data(), m - 2), 0);
}

int main() {
    test_parse_fw();
    test_codec_round_trip();
    test_classify();
    test_fw_text();
    test_sidecar_v3();
    test_sidecar_v4();
    test_spec_wire_v4();
    return test_report("test_provenance");
}
