// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote command Cmd::Cards (k2/chargertest/report_card_remote.hpp) over a real Store on a fake flash.
#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "k2/chargertest/report_card_remote.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/mi_unlock.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/pd/emrec.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2;
namespace rc = k2::report_card;
namespace rr = k2::report_card::remote;
namespace ct = k2::charger_test;

// A volume on a RAM disk with a card store on it.
static std::array<std::uint8_t, rc::kWork> g_work;
static std::span<std::uint8_t> work() { return g_work; }
struct FakeFlash {
    k2test::RamDisk disk{32};
    fs::Fs f{disk, 32};
    FakeFlash() { bool fm = false; f.mount_or_format(fm); }
};
struct Store : rc::Store {
    explicit Store(FakeFlash& f) : rc::Store(f.f, work) {}
};

struct Api {
    Store& s;
    size_t numbers(std::span<uint16_t> o, bool every) { return every ? s.all_numbers(o) : s.numbers(o); }
    bool list_of(uint16_t n, uint32_t& sid, rc::ListTag& t) { return s.list_of(n, sid, t); }
    bool get(uint16_t n, rc::Card& c) { return s.get(n, c); }
    rc::Err rename(uint16_t n, std::string_view v) { return s.rename(n, v); }
    rc::Err remove(uint16_t n) { return s.remove(n); }
    rc::Err set_id(uint16_t n, uint16_t v, uint16_t p) { return s.set_id(n, v, p); }
    rc::Err merge_into(uint16_t a, uint16_t b) { return s.merge_into(a, b); }
    rc::Err steps_chunk(uint16_t n, uint8_t chunk, std::size_t chunk_sz, std::span<uint8_t> out, std::size_t& n_out) {
        return s.steps_chunk(n, chunk, chunk_sz, out, n_out);
    }
    rc::Err deep_chunk(uint16_t n, uint8_t chunk, std::size_t chunk_sz, std::span<uint8_t> out, std::size_t& n_out) {
        return s.deep_chunk(n, chunk, chunk_sz, out, n_out);
    }
    bool prov_of(uint16_t n, std::span<uint8_t, rc::kSideProv> o, bool spec) { return spec ? s.spec_prov(n, o) : s.prov_of(n, o); }
    bool ident_of(uint16_t n, std::span<uint8_t, rc::kSideIdent> o) { return s.ident_of(n, o); }
    std::size_t spoof_name(std::span<const uint8_t, rc::kSideProv> b, std::span<uint8_t> out) {   // as remote.cpp, built-ins only
        provenance::Prov p;
        if (!provenance::decode(b, p) || p.seen != provenance::Seen::Spoof || !p.builtin) return 0;
        const std::string_view l = emrec::builtin_info(p.builtin - 1u).label;
        std::size_t n = 0;
        for (; n < l.size() && n < out.size(); ++n) out[n] = uint8_t(l[n]);
        return n;
    }
};

static std::vector<uint8_t> call(Api& api, std::vector<uint8_t> req) {
    std::array<uint8_t, 58> out{};
    const size_t n = rr::handle(api, req, out);
    return {out.begin(), out.begin() + n};
}

static rc::Card card(uint32_t fp) {
    rc::Card c;
    c.id.fp = fp; c.id.vid = 0x05AC; c.id.pid = 0x1234;
    c.fw = 0xABCD; c.num_pdos = 5; c.uptime_s = 99;
    c.group[0] = {rc::GV::Pass, 20000, 0, 0};
    c.group[6] = {rc::GV::Fail, 0, 3, 13};
    c.n_ranges = 1; c.range[0] = {uint8_t(ct::Algorithm::Pps), 0, 33, 110, 110, 0};
    return c;
}

static void test_list_newest_first() {
    FakeFlash f; Store s(f); Api api{s};
    CHECK_EQ(call(api, {rr::kList}).size(), 3u);
    rc::Card a = card(1), b = card(2);
    s.put(a); s.put(b);
    const auto r = call(api, {rr::kList});
    CHECK_EQ(r.size(), 7u);
    CHECK_EQ(r[0], 0); CHECK_EQ(r[1], 2); CHECK_EQ(r[2], 2);
    CHECK_EQ(r[3], 2); CHECK_EQ(r[5], 1);
}

// Many cards: LIST pages through them with an offset, newest first.
static void test_list_pages() {
    FakeFlash f; Store s(f); Api api{s};
    for (uint32_t i = 1; i <= 50; ++i) { rc::Card c = card(i); CHECK_EQ(int(s.put(c)), int(rc::Err::Ok)); }
    std::vector<unsigned> got;
    while (got.size() < 50) {
        const auto r = call(api, {rr::kList, uint8_t(got.size())});
        CHECK_EQ(r[0], 0); CHECK_EQ(r[1], 50);
        CHECK_EQ(r[2] > 0 && r[2] <= rr::kListPage, 1);
        for (unsigned i = 0; i < r[2]; ++i) got.push_back(r[3 + 2 * i] | (r[4 + 2 * i] << 8));
        CHECK_EQ(r.size(), 3u + 2u * r[2]);
        if (r[2] == 0) break;
    }
    CHECK_EQ(got.size(), 50u);
    for (unsigned i = 0; i < 50; ++i) CHECK_EQ(got[i], 50u - i);
    CHECK_EQ(call(api, {rr::kList, 60})[2], 0);   // past the end: empty page
}

static void test_get_chunks_reassemble_the_payload() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card c = card(7);
    s.put(c);
    std::vector<uint8_t> got;
    for (uint8_t k = 0; k < rr::kChunks; ++k) {
        const auto r = call(api, {rr::kGet, 1, 0, k});
        CHECK_EQ(r[0], 0); CHECK_EQ(r[1], k);
        got.insert(got.end(), r.begin() + 2, r.end());
    }
    CHECK_EQ(got.size(), size_t(rc::kPayload));
    rc::Card d;
    CHECK_EQ(rc::decode_card(got, d), true);
    CHECK_EQ(d == c, true);
    CHECK_EQ(call(api, {rr::kGet, 1, 0, rr::kChunks})[0], int(rc::Err::Invalid));
    CHECK_EQ(call(api, {rr::kGet, 9, 0, 0})[0], int(rc::Err::NotFound));
}

static void test_rename_and_delete() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card c = card(7);
    s.put(c);
    std::vector<uint8_t> req = {rr::kRename, 1, 0};
    for (char ch : std::string("Desk 65W")) req.push_back(uint8_t(ch));
    auto r = call(api, req);
    CHECK_EQ(r.size(), 3u); CHECK_EQ(r[0], 0); CHECK_EQ(r[1], 1);
    rc::Card d;
    s.get(1, d);
    CHECK_STR(d.name, "Desk 65W");
    CHECK_EQ(d.group[0].max_mv, 20000);
    req = {rr::kRename, 1, 0, '!', '!'};
    CHECK_EQ(call(api, req)[0], int(rc::Err::Invalid));
    req = {rr::kRename, 5, 0, 'a'};
    CHECK_EQ(call(api, req)[0], int(rc::Err::NotFound));
    CHECK_EQ(call(api, {rr::kDelete, 1, 0, 1})[0], 0);
    CHECK_EQ(call(api, {rr::kDelete, 1, 0, 1})[0], int(rc::Err::NotFound));
    CHECK_EQ(call(api, {rr::kList})[1], 0);
}

// MERGE [10, src u16, dst u16, 1] -> [err, dst u16]: two cards of one charger become one row (LIST), both kept (LIST flags bit0).
static void test_merge() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card a = card(7), b = card(8);
    s.put(a); s.put(b);
    CHECK_EQ(call(api, {rr::kList})[1], 2);
    auto r = call(api, {rr::kMerge, 2, 0, 1, 0, 1});
    CHECK_EQ(r.size(), 3u); CHECK_EQ(r[0], 0); CHECK_EQ(r[1], 1);
    CHECK_EQ(call(api, {rr::kList})[1], 1);
    CHECK_EQ(call(api, {rr::kList, 0, 1})[1], 2);
    CHECK_EQ(call(api, {rr::kMerge, 1, 0, 1, 0, 1})[0], int(rc::Err::Invalid));
    CHECK_EQ(call(api, {rr::kMerge, 9, 0, 1, 0, 1})[0], int(rc::Err::NotFound));
}

// SET_ID [4, no u16, vid u16, pid u16] -> [err, no u16]: fills a card saved without a charger identity.
static void test_set_id() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card c = card(7);
    c.id.vid = 0; c.id.pid = 0;
    s.put(c);
    auto r = call(api, {rr::kSetId, 1, 0, 0x01, 0x2B, 0x42, 0x00});
    CHECK_EQ(r.size(), 3u); CHECK_EQ(r[0], 0); CHECK_EQ(r[1], 1); CHECK_EQ(r[2], 0);
    rc::Card d;
    s.get(1, d);
    CHECK_EQ(d.id.vid, 0x2B01); CHECK_EQ(d.id.pid, 0x0042);
    CHECK_EQ(call(api, {rr::kSetId, 1, 0, 0x17, 0x27, 0, 0})[0], int(rc::Err::Invalid));   // already set
    CHECK_EQ(call(api, {rr::kSetId, 4, 0, 0x17, 0x27, 0, 0})[0], int(rc::Err::NotFound));
}

static void test_steps_chunks() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card c = card(7), prev;
    bool had = false;
    std::array<rc::ct::Step, 3> st{};
    st[0].algorithm = rc::ct::Algorithm::Pd3Fixed; st[0].group = rc::ct::Group::Pd; st[0].pos = 1;
    st[0].mv = 5000; st[0].measured_mv = 5020; st[0].ma = 3000; st[0].verdict = rc::ct::Verdict::Pass;
    st[1] = st[0]; st[1].pos = 2; st[1].mv = 9000; st[1].measured_mv = 9010;
    st[2].algorithm = rc::ct::Algorithm::Qc2; st[2].group = rc::ct::Group::Qc2;
    st[2].mv = 9000; st[2].measured_mv = 9020; st[2].verdict = rc::ct::Verdict::Pass;
    CHECK_EQ(int(s.put(c, prev, had, {}, st)), int(rc::Err::Ok));
    std::vector<uint8_t> blob;
    for (uint8_t k = 0;; ++k) {
        auto r = call(api, {rr::kSteps, 1, 0, k});
        CHECK_EQ(r[0], 0);
        CHECK_EQ(r[1], k);
        blob.insert(blob.end(), r.begin() + 2, r.end());
        if (r.size() - 2 < rr::kChunk) break;
    }
    std::array<rc::ct::Step, 4> dec{};
    CHECK_EQ(rc::steps::decode(blob, dec), 3u);
    for (size_t i = 0; i < 3; ++i) CHECK_EQ(rc::steps::same(st[i], dec[i]), true);
    CHECK_EQ(call(api, {rr::kSteps, 99, 0, 0})[0], int(rc::Err::NotFound));
}

// DEEP reads the card's Deep block in STEPS-sized chunks: a block from the firmware's own writer (deep::build over two sweep ranges and
// the Xiaomi rows, the shapes the Runner records), byte for byte; a card without one is NotFound, a chunk past its end Invalid.
static void test_deep_chunks() {
    FakeFlash f; Store s(f); Api api{s};
    rc::Card c = card(9), prev;
    c.level = ct::Level::Deep;
    c.n_ranges = 2;
    c.range[0] = {uint8_t(ct::Algorithm::Pps), 1, 33, 110, 110, 0, 100};
    c.range[1] = {uint8_t(ct::Algorithm::Pps), 2, 33, 210, 210, 0, 100};
    std::vector<std::int16_t> pts;
    std::vector<ctsweep::RowView> rows;
    for (unsigned r = 0; r < 2; ++r) {
        ctsweep::RowView rv{};
        rv.pos = std::uint8_t(r + 1); rv.alg = std::uint8_t(ct::Algorithm::Pps);
        rv.lo_mv = 3300; rv.hi_mv = std::uint16_t(r ? 21000 : 11000);
        rv.first = std::uint16_t(pts.size()); rv.n = std::uint16_t((rv.hi_mv - rv.lo_mv) / 100 + 1);
        for (unsigned i = 0; i < rv.n; ++i) pts.push_back(std::int16_t(int(i * 37 % 90) - 45));
        rows.push_back(rv);
    }
    std::vector<ct::Step> st(2);
    st[0].group = ct::Group::Pd; st[0].algorithm = ct::Algorithm::Pd3Fixed; st[0].hunt = true;
    st[0].verdict = ct::Verdict::Pass; st[0].detail = k2::mi_unlock::kCodeVerified;
    st[1].group = ct::Group::Pd; st[1].algorithm = ct::Algorithm::Pps; st[1].hunt = true; st[1].pos = 6;
    st[1].pdo = 0xC0DC3264u; st[1].mv = 11000; st[1].ma = 5000; st[1].verdict = ct::Verdict::Pass;
    ct::Evidence ev{};
    ev.mi_chain = k2::mi_unlock::kCodeVerified; ev.mi_n = 1; ev.mi[0] = {0xC0DC323Cu, 0xC0DC3264u, 6};
    std::vector<uint8_t> blk(rc::deep::kMaxBlob);
    blk.resize(rc::deep::build(c, st, ev, {{rows.data(), rows.size()}, {pts.data(), pts.size()}}, blk));
    CHECK_EQ(rc::deep::blob_valid(blk), true);
    CHECK_EQ(blk.size() > rr::kChunk, true);   // more than one chunk
    bool had = false;
    CHECK_EQ(int(s.put(c, prev, had, blk, {})), int(rc::Err::Ok));
    std::vector<uint8_t> got;
    uint8_t k = 0;
    for (;; ++k) {
        auto r = call(api, {rr::kDeep, 1, 0, k});
        CHECK_EQ(r[0], 0);
        CHECK_EQ(r[1], k);
        got.insert(got.end(), r.begin() + 2, r.end());
        if (r.size() - 2 < rr::kChunk) break;
    }
    CHECK_EQ(got == blk, true);
    CHECK_EQ(call(api, {rr::kDeep, 1, 0, uint8_t(k + 1)})[0], int(rc::Err::Invalid));
    CHECK_EQ(call(api, {rr::kDeep, 99, 0, 0})[0], int(rc::Err::NotFound));
    rc::Card plain = card(10);
    CHECK_EQ(int(s.put(plain, prev, had, {}, {})), int(rc::Err::Ok));
    CHECK_EQ(call(api, {rr::kDeep, 2, 0, 0})[0], int(rc::Err::NotFound));
}

// LIST names every list of a charger, TAG says which is which: [6, no] -> [0, cls, n, 0, fp u32, sid u32, w u16, pdo u32 * n].
static void test_tag() {
    FakeFlash f; Store s(f); Api api{s};
    pd::Pdo p[2];
    p[0].raw = 100u << 10 | 300u;
    p[1].raw = (1100u / 10) << 10 | 450u;   // 22 V 4.5 A: the cable's 4.5 A clamps at 3 A
    p[1].max_mw = 99000;
    const rc::ListTag t = rc::make_list({p, 2}, 2, rc::kClsFiveA);
    rc::Card c = card(7), plain = card(9);
    c.id.sid = 0xABCD; c.id.list = &t;
    CHECK_EQ(int(s.put(c)), 0);
    CHECK_EQ(int(s.put(plain)), 0);                 // no list: no tag
    auto r = call(api, {rr::kTag, uint8_t(c.card_no), 0});
    CHECK_EQ(r.size(), size_t(14 + 8));
    CHECK_EQ(r[0], 0); CHECK_EQ(r[1], rc::kClsFiveA); CHECK_EQ(r[2], 2); CHECK_EQ(r[3], 0);
    CHECK_EQ(r[4], 7); CHECK_EQ(r[8], 0xCD); CHECK_EQ(r[9], 0xAB);   // fp, sid (little endian)
    CHECK_EQ(r[13], uint8_t(t.w >> 8)); CHECK_EQ(r[12], uint8_t(t.w));
    CHECK_EQ(r[14], uint8_t(t.pdo[0])); CHECK_EQ(r[18], uint8_t(t.pdo[1]));
    CHECK_EQ(call(api, {rr::kTag, uint8_t(plain.card_no), 0})[0], int(rc::Err::NotFound));
    CHECK_EQ(call(api, {rr::kTag, 99, 0})[0], int(rc::Err::NotFound));
    {   // a Light run's EPR list heard in SPR mode: 9 words, byte 3 bit 0 says listed only (k2_remote / chargerfile.js read it)
        static constexpr uint32_t w9[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 0x0008C1F4u, 0xD230968Cu};
        pd::Pdo e[9];
        for (int i = 0; i < 9; ++i) e[i] = pd::decode_pdo(w9[i]);
        rc::ListTag l = rc::make_list({e, 9}, 9, rc::kClsPlain);
        l.listed = true;
        rc::Card lc = card(11);
        lc.id.sid = 0xBEEF; lc.id.list = &l;
        CHECK_EQ(int(s.put(lc)), 0); CHECK_EQ(int(s.flush_tag()), 0);
        auto lr = call(api, {rr::kTag, uint8_t(lc.card_no), 0});
        CHECK_EQ(lr.size(), size_t(14 + 36)); CHECK_EQ(lr[2], 9); CHECK_EQ(lr[3], 1); CHECK_EQ(lr[12], 140);
        CHECK_EQ(int(s.remove(lc.card_no)), 0);
    }
    // a second list of the charger: LIST shows both entries
    pd::Pdo q[2] = {p[0], p[1]};
    q[1].raw = (1100u / 10) << 10 | 225u;
    q[1].max_mw = 45000;
    const rc::ListTag t2 = rc::make_list({q, 2}, 2, 0);
    rc::Card c2 = card(8);
    c2.id.sid = 0xABCD; c2.id.list = &t2;
    CHECK_EQ(int(s.put(c2)), 0);
    CHECK_EQ(call(api, {rr::kList})[1], 2);         // a client that sends no flags sees one card per charger (its lead) and the other card
    const auto all = call(api, {rr::kList, 0, 1});
    CHECK_EQ(all[1], 3);                            // flags bit0: every list
    // the entry that is not the lead is a card of its own for get, rename and delete
    const auto leads = call(api, {rr::kList});
    unsigned lead_of_pair = 0, other = 0;
    for (unsigned i = 0; i < all[2]; ++i) {
        const unsigned no = all[3 + 2 * i] | all[4 + 2 * i] << 8;
        bool lead = false;
        for (unsigned k = 0; k < leads[2]; ++k) lead = lead || no == unsigned(leads[3 + 2 * k] | leads[4 + 2 * k] << 8);
        if (!lead) other = no;
        if (lead && no != plain.card_no) lead_of_pair = no;
    }
    CHECK_EQ(other != 0, true); CHECK_EQ(lead_of_pair != 0, true);
    CHECK_EQ(call(api, {rr::kGet, uint8_t(other), uint8_t(other >> 8), 0})[0], 0);
    const std::string nm = "Second list";
    std::vector<uint8_t> req{rr::kRename, uint8_t(other), uint8_t(other >> 8)};
    req.insert(req.end(), nm.begin(), nm.end());
    CHECK_EQ(call(api, req)[0], 0);
    rc::Card got; CHECK_EQ(s.get(uint16_t(other), got), true); CHECK_STR(got.name, "Second list");
    CHECK_EQ(call(api, {rr::kDelete, uint8_t(other), uint8_t(other >> 8), 1})[0], 0);
    CHECK_EQ(call(api, {rr::kList, 0, 1})[1], 2);   // one list goes, the charger and its other list stay
    CHECK_EQ(call(api, {rr::kGet, uint8_t(other), uint8_t(other >> 8), 0})[0], int(rc::Err::NotFound));
    CHECK_EQ(call(api, {rr::kGet, uint8_t(lead_of_pair), uint8_t(lead_of_pair >> 8), 0})[0], 0);
    CHECK_EQ(call(api, {rr::kDelete, uint8_t(lead_of_pair), uint8_t(lead_of_pair >> 8), 1})[0], 0);   // the last list: the charger goes
    CHECK_EQ(call(api, {rr::kList, 0, 1})[1], 1);
    CHECK_EQ(call(api, {rr::kGet, uint8_t(plain.card_no), uint8_t(plain.card_no >> 8), 0})[0], 0);
}

// PROV (op 8): each part's record and the spoof's name; NotFound for a card or a part without one.
// IDENT (op 9): the test's identity record; NotFound for a card saved without one.
static void test_ident() {
    FakeFlash f; Store s(f); Api api{s};
    std::array<uint8_t, rc::kSideTail> tail{};
    tail[0] = 1;
    const uint32_t vdos[3] = {0x18002B01u, 0, 0x00100200u};
    rc::ident_encode(pd::IdOut::Ack, vdos, std::span<uint8_t, rc::kSideIdent>(tail.data() + rc::kSideProv, rc::kSideIdent));
    rc::Card c = card(7), prev; bool had = false;
    CHECK_EQ(int(s.put(c, prev, had, {}, {}, tail)), 0);
    CHECK_EQ(int(s.flush_tag()), 0);
    auto r = call(api, {rr::kIdent, uint8_t(c.card_no), 0});
    CHECK_EQ(r[0], 0); CHECK_EQ(r.size(), 1 + rc::kSideIdent);
    CHECK_EQ(std::memcmp(&r[1], tail.data() + rc::kSideProv, rc::kSideIdent), 0);
    rc::Card old = card(9);
    CHECK_EQ(int(s.put(old)), 0); CHECK_EQ(int(s.flush_tag()), 0);
    CHECK_EQ(call(api, {rr::kIdent, uint8_t(old.card_no), 0})[0], int(rc::Err::NotFound));
}

static void test_prov() {
    FakeFlash f; Store s(f); Api api{s};
    pd::Pdo p[2];
    p[0].raw = 100u << 10 | 300u; p[1].raw = 400u << 10 | 300u; p[1].max_mw = 60000;
    const rc::ListTag t = rc::make_list({p, 2}, 2, 0);
    provenance::Prov pv;
    pv.fw = parse_fw("1.4.2-3-abcd1234"); pv.seen = provenance::Seen::Spoof; pv.builtin = emrec::kXiaomi6aId + 1; pv.vid = 0x2717;
    std::array<uint8_t, rc::kSideProv> b{};
    provenance::encode(pv, b);
    rc::Card c = card(7), prev; bool had = false;
    c.id.sid = 0xABCD; c.id.list = &t;
    CHECK_EQ(int(s.put(c, prev, had, {}, {}, b)), 0);
    CHECK_EQ(int(s.flush_tag()), 0);
    auto r = call(api, {rr::kProv, uint8_t(c.card_no), 0, 0});
    CHECK_EQ(r[0], 0);
    CHECK_EQ(r.size(), 1 + rc::kSideProv + 9);
    CHECK_EQ(std::memcmp(&r[1], b.data(), b.size()), 0);
    CHECK_STR(std::string(r.begin() + 31, r.end()).c_str(), "Xiaomi 6A");
    CHECK_EQ(call(api, {rr::kTag, uint8_t(c.card_no), 0}).size(), size_t(14 + 8));   // TAG keeps its v2 form
    CHECK_EQ(call(api, {rr::kProv, uint8_t(c.card_no), 0, 1})[0], int(rc::Err::NotFound));   // no PD Spec section yet
    // a PD Spec section of version 4 carries its own (a real e-marker here: no name)
    provenance::Prov sp = pv; sp.seen = provenance::Seen::Emarker; sp.builtin = 0;
    std::array<uint8_t, rc::kSideProv> sb{};
    provenance::encode(sp, sb);
    specsec::ToolWire w{};
    std::array<pdspec::Agg, pdspec::kChecks> agg{};
    std::size_t wn = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    wn = specsec::put_prov(w, wn, sb);
    rc::Card seed = card(7);
    CHECK_EQ(int(s.put_spec(seed, std::span<const uint8_t>(w.data(), wn))), 0);
    r = call(api, {rr::kProv, uint8_t(c.card_no), 0, 1});
    CHECK_EQ(r[0], 0); CHECK_EQ(r.size(), 1 + rc::kSideProv);
    CHECK_EQ(std::memcmp(&r[1], sb.data(), sb.size()), 0);
    r = call(api, {rr::kProv, uint8_t(c.card_no), 0, 0});   // the test's stays
    CHECK_EQ(std::memcmp(&r[1], b.data(), b.size()), 0);
    rc::Card old = card(9);
    CHECK_EQ(int(s.put(old)), 0); CHECK_EQ(int(s.flush_tag()), 0);
    CHECK_EQ(call(api, {rr::kProv, uint8_t(old.card_no), 0, 0})[0], int(rc::Err::NotFound));
    CHECK_EQ(call(api, {rr::kProv, 99, 0, 0})[0], int(rc::Err::NotFound));
}

int main() {
    test_prov();
    test_ident();
    test_tag();
    test_steps_chunks();
    test_deep_chunks();
    test_set_id();
    test_merge();
    test_list_newest_first();
    test_list_pages();
    test_get_chunks_reassemble_the_payload();
    test_rename_and_delete();
    return test_report(__FILE__);
}
