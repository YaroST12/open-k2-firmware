// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// QR share records (k2/ui/qrshare_records.hpp): the builders for every record type, the golden vectors in
// tests/fixtures/qrshare.tsv (which tests/test_k2_qr.py decodes with the independent Python reader), and that the firmware's
// own parsers read each record back.
//
// The golden file has one row per fixture: name, type, schema, record hex, then the text of each part, tab separated.
// `K2_QRSHARE_WRITE=<path> host-build/test_qrshare_records` rewrites it from the builders (review the diff before committing).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <cstdarg>

#include "k2/battery/battery.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/binlog.hpp"
#include "k2/core/bootinfo.hpp"
#include "k2/core/lz.hpp"
#include "k2/loopprobe/loop_probe.hpp"
#include "k2/ui/qr.hpp"
#include "k2/ui/qrshare.hpp"
#include "k2/ui/qrshare_link.hpp"
#include "k2/ui/qrshare_records.hpp"
#include "qr_decode.hpp"
#include "qrshare_fixtures.h"
#include "test_util.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2;
namespace qs = k2::qrshare;
namespace rc = k2::report_card;
namespace ct = k2::charger_test;
using Bytes = std::vector<std::uint8_t>;

struct Fixture {
    std::string name;
    qs::Type type;
    std::uint8_t schema;
    Bytes rec;               // as sent: the LZ4 block when `packed`
    bool packed = false;
};

static std::string hex(const Bytes& b) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (auto v : b) { s += d[v >> 4]; s += d[v & 15]; }
    return s;
}

static Bytes unhex(const std::string& s) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(std::uint8_t(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}

static std::string slurp(const char* path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    std::string t = s.str();
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
    return t;
}

template <typename F>
static Bytes build(F f, std::size_t cap) {
    Bytes b(cap);
    const std::size_t n = f(std::span<std::uint8_t>(b));
    b.resize(n);
    return b;
}

using qsfx::boot_snapshot;
using qsfx::caps_epr;
using qsfx::caps_spr;
using qsfx::oneplus_mag_clone;
// An e-marker clone with eight response rows: the biggest record (510 bytes, two parts).
static emk_quirk::Quirks eight_rows() { return qsfx::quirk_rows(emk_quirk::kMaxRows); }

static rc::Card card_v5() {
    const std::string h = slurp("tests/fixtures/report_card_sample.hex");
    std::array<std::uint8_t, rc::kPayload> raw{};
    for (std::size_t i = 0; i < raw.size() && 2 * i + 1 < h.size(); ++i) raw[i] = std::uint8_t(std::stoi(h.substr(2 * i, 2), nullptr, 16));
    rc::Card c;
    rc::decode_card(raw, c);
    rc::migrate_to_current(c);
    return c;
}

// A realistic Deep block for the golden link: mixed spec verdicts, a stopped ceiling stage, a PPS and an AVS sweep. A fixed block
// (tests/fixtures/qrshare_deep_blob.hex): the firmware no longer writes a spec part, the golden card keeps the one it was made with. The
// error of PPS point i is (i % 9) * 10 - 20 mV; the AVS one is a steady +35 mV (tests/test_k2_qr.py recomputes the graph from these).
static Bytes deep_blob() {
    std::string h;
    std::ifstream("tests/fixtures/qrshare_deep_blob.hex") >> h;
    return unhex(h);
}

static void bin_push(BinLog<30>& ring, std::uint32_t ms, std::uint16_t id, std::uint32_t sig, ...) {
    std::va_list ap;
    va_start(ap, sig);
    ring.push(ms, id, sig, ap);
    va_end(ap);
}

// A log ring that wrapped: ids from tools/logdb.json ([BOOT] %s, [BBSTORE] entries=%d used=%u free=%u, [BOOT] trace done: %d
// samples, [ADC] raw sweep failed); the oldest entry has been dropped, so base_ms is not 0.
static Bytes log_record(std::size_t* entries_out = nullptr) {
    using logfmt::kSigned;
    using logfmt::kString;
    using logfmt::kUnsigned;
    BinLog<30> ring;   // holds the last four of the five entries below (26 bytes)
    bin_push(ring, 120, 6, kString, "OK");
    bin_push(ring, 125, 5, kSigned | kUnsigned << 2 | kUnsigned << 4, 3, 0x2A0, 0x1500);
    bin_push(ring, 900, 8, kSigned, 1234);
    bin_push(ring, 905, 2, 0);
    bin_push(ring, 1500, 6, kString, "a b%");
    Bytes b(qs::records::kLogHeadMax + 30);
    const BinLogSnapshot s = ring.snapshot(std::span(b).subspan(qs::records::kLogHeadMax));
    if (entries_out) *entries_out = s.len;
    b.resize(qs::records::log("fcb3128-dirty", 4321, s.base_ms, s.older, s.len, b));
    return b;
}

// A battery recorder round trip (k2/battery/battery.hpp), same port: an hour of 10 W in, the 61 s quiet that ends it, then an
// hour of 8 W out ended by hand. tests/test_k2_qr.py and tests/test_k2_remote_battery.py read the fields back.
static Bytes battery_record() {
    namespace bt = k2::battery;
    bt::Recorder r;
    r.start(bt::Mode::RoundTrip, bt::Wiring::SamePort, bt::Config{}, 7);
    std::uint32_t t = 0;
    const auto feed = [&](std::uint32_t ms, std::int32_t mv, std::int32_t ma) {
        for (std::uint32_t e = 0; e < ms; e += 1000, t += 1000) r.sample(t, mv, ma, true);
    };
    feed(3601'000, 5000, 2000);
    feed(61'000, 5000, 0);
    r.next();
    feed(3600'000, 5000, -1600);
    r.finish();
    bt::Record rec;
    r.to_record(rec);
    Bytes b(bt::kRecordBytes);
    b.resize(bt::encode(rec, b));
    return b;
}

// A loop probe result (k2/loopprobe/loop_probe.hpp) as the run leaves it: every step done but the e-marker (none sniffed),
// readings of a 5 V charger behind a C-to-C cable into the HID port. tests/test_k2_qr.py reads the fields back.
static Bytes loop_record() {
    namespace lp = k2::loopprobe;
    lp::Record r;
    std::memcpy(r.fw.data(), "1.0.0-515-67ce114d", 18);
    r.start_ms = 61234;
    const lp::Record::StepRec steps[lp::kSteps] = {
        {std::uint8_t(lp::Status::Done), 0, 0, 640},
        {std::uint8_t(lp::Status::Done), 0, 640, 2810},
        {std::uint8_t(lp::Status::Done), 0, 3450, 1350},
        {std::uint8_t(lp::Status::Skipped), std::uint8_t(lp::Why::NoEmarker), 4800, 0},
        {std::uint8_t(lp::Status::Done), 0, 4800, 260},
    };
    std::copy(std::begin(steps), std::end(steps), r.step.begin());
    r.base_n = 16;
    r.base = {{{5061, 5048, 5072}, {-212, -230, -190}, {5012, 4990, 5030}, {598, 590, 605}, {601, 595, 609},
               {412, 405, 420}, {3, 0, 9}}};
    r.hid0 = {lp::kHidCore | lp::kHidRxDp | lp::kHidPinDp, 0x2A5, 1};
    r.hid1 = {lp::kHidCore | lp::kHidRxDp | lp::kHidPinDp, 0x2A5, 1};
    r.link = {1, lp::kLinkInline, 2};
    r.bc = 0x12;
    r.drop_n = 8;
    const std::int16_t vb[8] = {5060, 5068, 5066, 5057, 5056, 5065, 5067, 5061};
    const std::int16_t ib[8] = {-212, -160, -175, -228, -229, -176, -161, -211};
    for (std::size_t i = 0; i < 8; i++)
        r.drop[i] = {std::uint8_t(lp::kDropPlan[i]), 6, {vb[i], std::int16_t(vb[i] - 4), std::int16_t(vb[i] + 4)},
                     {ib[i], std::int16_t(ib[i] - 6), std::int16_t(ib[i] + 6)}, std::int16_t(vb[i] - 50)};
    r.dp_n = 6;
    const std::int16_t dpv[6] = {3, 2, 598, 3290, 4, 3};
    const std::int16_t dmv[6] = {2, 1, 3, 2, 596, 3288};
    const std::uint8_t hid[6] = {0, 0, 0, lp::kHidRxDp, 0, lp::kHidRxDm};
    for (std::size_t i = 0; i < 6; i++)
        r.dp[i] = {std::uint8_t(unsigned(lp::kDpPlan[i].dp) << 4 | unsigned(lp::kDpPlan[i].dm)), dpv[i], dmv[i], hid[i], 5070};
    r.pull_method = std::uint8_t(lp::PullMethod::CorePullup);
    r.pull_n = 2;
    r.pull[0] = {0, 2, 3, 0};
    r.pull[1] = {1, 3270, 4, lp::kHidRxDp};
    r.cc.sw0 = 0x04;
    r.cc.pc = 0x00;
    r.cc.flags = lp::kCcRestored;
    r.cc.n = 5;
    const std::uint16_t c1[5] = {512, 300, 512, 512, 511};
    const std::uint16_t c2[5] = {3, 2, 1990, 4, 3};
    for (std::size_t i = 0; i < 5; i++) r.cc.rows[i] = {lp::kCcPlan[i], c1[i], c2[i], std::uint8_t(0x10 | 2), 5060};
    Bytes b(lp::kRecordBytes);
    b.resize(lp::encode(r, b));
    return b;
}

// The record read back by a reader written apart from the builder: false on a record that is not whole.
static bool pdspec_unpack(const Bytes& b, specsec::ToolResult& r, std::array<std::uint16_t, specsec::kToolCells>* fails16 = nullptr) {
    std::size_t o = 0;
    bool ok = true;
    const auto get = [&]() -> std::uint32_t { if (o < b.size()) return b[o++]; ok = false; return 0; };
    const auto leb = [&]() { std::uint32_t v = 0; for (int s = 0; s < 35 && ok; s += 7) { const std::uint32_t x = get(); v |= (x & 0x7F) << s; if (!(x & 0x80)) break; } return v; };
    const auto zig = [&]() { const std::uint32_t v = leb(); return std::int16_t(std::int32_t(v >> 1) ^ -std::int32_t(v & 1)); };
    r = {};
    r.meta.ver = std::uint8_t(get());
    const unsigned e = get();
    r.end = specsec::End(e & 0x7F); r.unconfirmed = e & 0x80; r.why = std::uint8_t(get());
    r.meta.families = std::uint16_t(get()); r.meta.families |= std::uint16_t(get() << 8);
    r.meta.cable_id = std::uint8_t(get()); r.meta.cable_ma50 = std::uint8_t(get()); r.meta.cable_mv1000 = std::uint8_t(get());
    r.meta.rev = std::uint8_t(get()); r.meta.notes = std::uint8_t(get());
    const std::size_t n = get();
    if (n > specsec::kToolCells) return false;
    for (std::size_t i = 0; i < n && ok; ++i) {
        specsec::Cell c;
        c.code = std::uint8_t(get());
        if (c.measured()) {
            const std::uint32_t nf = r.meta.ver >= 3 ? leb() : get();   // ver 3: LEB128 of the true count; older: the u8 (saturated)
            c.fails = std::uint8_t(nf > 255 ? 255 : nf);
            if (fails16) (*fails16)[i] = std::uint16_t(nf);
            const unsigned f = get();
            if (f & 1) c.value = zig();
            if (f & 2) c.lo = zig();
            if (f & 4) c.hi = zig();
            if (f & 8) c.n = std::uint16_t(leb());
            if (f & 16) c.a = std::uint8_t(get());
            if (f & 32) c.b = std::uint8_t(get());
        }
        r.cells[i] = c;
    }
    return ok && o == b.size();
}

static void test_pdspec() {
    for (const auto& src : {qsfx::pdspec_result_v2(), qsfx::pdspec_result_v1()}) {
        const Bytes rec = qsfx::pdspec_record(src);
        CHECK(!rec.empty());
        CHECK(rec.size() <= 2 * qs::kPartPayload);                                // a dense run is two codes, the old 41-cell one is one
        specsec::ToolResult back;
        CHECK(pdspec_unpack(rec, back));
        CHECK(back.same(src));
        CHECK_EQ(back.meta.notes, src.meta.notes);
        Bytes cut(rec.begin(), rec.end() - 1);
        CHECK(!pdspec_unpack(cut, back));                                         // a record cut short does not read
        Bytes small(rec.size() - 1);
        CHECK_EQ(qs::records::pdspec(src.meta, src.end, src.why, src.unconfirmed, specsec::kToolCells, qsfx::pdspec_cell_at, &src, small), 0u);
    }
    // ver 3: the true fail counts ride in the record (624 reads 624, not 255); the cells the reader builds saturate as a wire cell does
    const qsfx::PdSpecV3 v3;
    const Bytes r3 = qsfx::pdspec_record_v3(v3);
    CHECK(!r3.empty() && r3.size() <= 2 * qs::kPartPayload);
    CHECK_EQ(r3[0], 3);
    specsec::ToolResult b3;
    std::array<std::uint16_t, specsec::kToolCells> f3{};
    CHECK(pdspec_unpack(r3, b3, &f3));
    CHECK(b3.same(v3.r));
    CHECK(f3 == v3.fails);
    CHECK_EQ(f3[10], 624);
    CHECK_EQ(b3.cells[10].fails, 255);
    CHECK_EQ(f3[25], 127);
    CHECK_EQ(f3[30], 128);
    CHECK(!pdspec_unpack(Bytes(r3.begin(), r3.end() - 1), b3));
    // the same run as a ver 2 record still saturates, and reads as before
    {
        qsfx::PdSpecV3 as2;
        as2.r.meta.ver = 2;
        const Bytes r2 = qsfx::pdspec_record_v3(as2);
        specsec::ToolResult b2;
        std::array<std::uint16_t, specsec::kToolCells> f2{};
        CHECK(pdspec_unpack(r2, b2, &f2));
        CHECK_EQ(f2[10], 255);
        CHECK_EQ(f2[15], 255);
    }
    const specsec::ToolResult v1 = qsfx::pdspec_result_v1();
    CHECK_EQ(v1.meta.ver, 1);                                                     // the old record keeps its form: ver 1, 41 cells
    CHECK_EQ(qsfx::pdspec_record(v1)[10], specsec::kToolCellsV1);
    CHECK_EQ(qsfx::pdspec_record(qsfx::pdspec_result_v2())[10], specsec::kToolCellsV4);
    // today's record: every cell, the stable ones measured
    {
        specsec::ToolResult now = qsfx::pdspec_result_v2();
        now.meta.ver = 3;
        now.cells[specsec::tool_index(k2::pdspec::Check::PpsStable)] = specsec::make_cell(k2::pdspec::Verdict::Fail, k2::pdspec::Skip::None, 3, 10);
        now.cells[specsec::tool_index(k2::pdspec::Check::PpsStable)].hi = 5;
        now.cells[specsec::tool_index(k2::pdspec::Check::PpsStable)].n = 40;
        now.cells[specsec::tool_index(k2::pdspec::Check::AvsStable)] = specsec::make_cell(k2::pdspec::Verdict::Pass, k2::pdspec::Skip::None, 0, 2);
        now.cells[specsec::tool_index(k2::pdspec::Check::EAvsStable)] = specsec::make_cell(k2::pdspec::Verdict::Skip, k2::pdspec::Skip::NoEpr, 0);
        const Bytes rn = qsfx::pdspec_record(now, specsec::kToolCells);
        CHECK_EQ(rn[10], specsec::kToolCells);
        specsec::ToolResult bn;
        CHECK(pdspec_unpack(rn, bn) && bn.same(now));
    }
    // the worst case (every cell measured, every field wide) still fits the parts a share can carry
    specsec::ToolResult worst;
    worst.end = specsec::End::Done;
    worst.meta = {pdspec::kFamAll, pdspec::kCableVendor, 255, 255, 0x33, 255, 2};
    for (auto& c : worst.cells) { c = specsec::make_cell(k2::pdspec::Verdict::Fail, k2::pdspec::Skip::None, 255, std::int16_t(-32768)); c.lo = -32768; c.hi = 32766; c.n = 65535; c.a = c.b = 255; }
    const Bytes wr = qsfx::pdspec_record(worst, specsec::kToolCells);
    CHECK(!wr.empty() && wr.size() <= qs::kMaxRecord);
    specsec::ToolResult wb;
    CHECK(pdspec_unpack(wr, wb) && wb.same(worst));
    // What one link code holds (659 B; a two-part link holds 1200): a run of every cell measured at the widths the grid really has
    // (values, limits and counts of two bytes) fitted one code at 51 cells; the all-wide synthetic worst above does not.
    // A limit the check's kind does not judge stays 0 (a Max check has no low limit, a Min check no high one), as cell_of() leaves it.
    specsec::ToolResult dense = worst;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        auto& c = dense.cells[i];
        const auto kind = k2::pdspec::kDefs[static_cast<std::size_t>(specsec::kToolOrder[i])].kind;
        c.value = 8000; c.n = 8000;
        c.lo = kind == k2::pdspec::Kind::Max ? 0 : -8000;
        c.hi = kind == k2::pdspec::Kind::Min ? 0 : 8000;
    }
    // Since the pass-shape checks and the probes (71 cells) a dense run needs two links: within the two-part link's record.
    const Bytes dr = qsfx::pdspec_record(dense, specsec::kToolCells);
    CHECK(!dr.empty() && dr.size() <= qs::link::kMaxPartsRecord);
    CHECK(wr.size() > qs::records::kMaxCardDeepV2);
    Bytes share(qs::records::kMaxCardDeepV2);
    CHECK_EQ(qs::records::pdspec(worst.meta, worst.end, worst.why, worst.unconfirmed, specsec::kToolCells, qsfx::pdspec_cell_at, &worst, share), 0u);
}

static std::vector<Fixture> fixtures() {
    using T = qs::Type;
    std::vector<Fixture> f;
    namespace r = qs::records;
    f.push_back({"boot", T::BootInfo, qs::kSchemaBootInfo,
                 build([](auto o) { return r::boot(boot_snapshot(), o); }, 256)});
    f.push_back({"identity", T::Identity, qs::kSchemaIdentity,
                 build([](auto o) { return r::identity("1.0", "fcb3128-dirty", 1, o); }, 64)});
    f.push_back({"emk_plain", T::Emarker, qs::kSchemaEmarker,
                 build([](auto o) { return r::emarker(emrec::builtin_cable(1), "EPR 50V 5A", {}, o); }, r::kMaxEmarker)});
    f.push_back({"emk_rows", T::Emarker, qs::kSchemaEmarker,
                 build([](auto o) { return r::emarker(oneplus_mag_clone(), "OnePlus 100W mag", eight_rows(), o); }, r::kMaxEmarker)});
    f.push_back({"pdcaps_spr", T::PdCaps, qs::kSchemaPdCaps, build([](auto o) { return r::pdcaps(caps_spr(), o); }, r::kMaxPdCaps)});
    f.push_back({"pdcaps_epr", T::PdCaps, qs::kSchemaPdCaps, build([](auto o) { return r::pdcaps(caps_epr(), o); }, r::kMaxPdCaps)});
    f.push_back({"card", T::Card, qs::kSchemaCard, build([](auto o) { return r::card(card_v5(), o); }, r::kMaxCard)});
    f.push_back({"log", T::Log, qs::kSchemaLog, log_record()});
    f.push_back({"loop", T::LoopProbe, qs::kSchemaLoop, loop_record()});
    f.push_back({"battery", T::Battery, qs::kSchemaBattery, battery_record()});
    f.push_back({"pdspec", T::PdSpec, qs::kSchemaPdSpec, qsfx::pdspec_record(qsfx::pdspec_result_v2())});
    f.push_back({"pdspec_v1", T::PdSpec, qs::kSchemaPdSpec, qsfx::pdspec_record(qsfx::pdspec_result_v1())});
    f.push_back({"pdspec_v3", T::PdSpec, qs::kSchemaPdSpec, qsfx::pdspec_record_v3(qsfx::PdSpecV3{})});
    f.push_back({"pdspec_v7", T::PdSpec, qs::kSchemaPdSpec, qsfx::pdspec_record_v7()});
    // The records that gain from the LZ4 flag (a quarter or more): the same bytes as above, packed.
    // (The loop probe result does not: its readings barely repeat, so pack() declines it and it goes out in two parts.)
    for (const char* base : {"emk_rows", "card"}) {
        for (const Fixture& x : std::vector<Fixture>(f)) {
            if (x.name != base) continue;
            Bytes z(lz::bound(x.rec.size()));
            z.resize(qs::pack(x.rec, z));
            f.push_back({x.name + "_lz", x.type, x.schema, z, true});
        }
    }
    // The schema v2 records (the link form of the card and the cable, k2/ui/qrshare_link.hpp): the bit-packed re-encoding of
    // the card above and of the 8-row cable, carried by version '2' links and by schema 2 frames.
    {
        for (const Fixture& x : std::vector<Fixture>(f)) {
            if (x.name != "card" && x.name != "emk_rows") continue;
            Bytes v2(r::kMaxEmarker);
            const std::size_t n = r::pack_v2(x.type, x.rec, v2);
            if (n == 0) continue;
            v2.resize(n);
            f.push_back({x.name + "_v2", x.type, r::kSchemaV2, v2});
        }
    }
    // The format 11 card with a Deep block: the v2 stream of a Deep card, the block after the level byte.
    {
        rc::Card c = card_v5();
        c.level = ct::Level::Deep;
        c.n_ranges = 2;
        c.range[0] = {std::uint8_t(ct::Algorithm::Pps), 1, 33, 160, 160, 0, 100};
        c.range[1] = {std::uint8_t(ct::Algorithm::SprAvs), 2, 150, 280, 280, 0, 100};
        const Bytes rec = build([&](auto o) { return r::card(c, o); }, r::kMaxCard);
        Bytes v2(r::kMaxCardDeepV2);
        const std::size_t n = r::pack_v2(qs::Type::Card, rec, v2, deep_blob());
        if (n != 0) {
            v2.resize(n);
            f.push_back({"card_deep_v2", qs::Type::Card, r::kSchemaV2, v2});
        }
    }
    // The format 12 Medium card with a block holding only the Xiaomi section (the 20K bank: the 0x2717 chain verified, PPS 5-11V
    // 3A -> 5A tested at 11 V 5 A, a pass): the level byte 0 is written so the block has its place behind it.
    {
        rc::Card c = card_v5();
        const Bytes rec = build([&](auto o) { return r::card(c, o); }, r::kMaxCard);
        std::vector<ct::Step> steps(2);
        steps[0].group = ct::Group::Pd; steps[0].algorithm = ct::Algorithm::Pd3Fixed; steps[0].hunt = true;
        steps[0].verdict = ct::Verdict::Pass; steps[0].detail = k2::mi_unlock::kCodeVerified;
        steps[1].group = ct::Group::Pd; steps[1].algorithm = ct::Algorithm::Pps; steps[1].hunt = true; steps[1].pos = 6;
        steps[1].pdo = 0xC0DC3264u; steps[1].mv = 11000; steps[1].ma = 5000; steps[1].verdict = ct::Verdict::Pass;
        ct::Evidence ev{};
        ev.mi_chain = k2::mi_unlock::kCodeVerified; ev.mi_n = 1; ev.mi[0] = {0xC0DC323Cu, 0xC0DC3264u, 6};
        Bytes blob(rc::deep::kMaxBlob);
        blob.resize(rc::deep::build(c, steps, ev, {}, blob));
        Bytes v2(r::kMaxCardDeepV2);
        const std::size_t n = r::pack_v2(qs::Type::Card, rec, v2, blob);
        if (n != 0) {
            v2.resize(n);
            f.push_back({"card_mi_v2", qs::Type::Card, r::kSchemaV2, v2});
        }
    }
    // A card with its steps block (55 PD fixed steps): the K2 data frames carry it as the link does (tools/k2_qr.py decodes both).
    {
        const Bytes rec = build([](auto o) { return r::card(card_v5(), o); }, r::kMaxCard);
        std::vector<ct::Step> steps(55);
        for (std::size_t i = 0; i < steps.size(); i++) {
            ct::Step& s = steps[i];
            s.algorithm = ct::Algorithm::Pd3Fixed;
            s.group = ct::Group::Pd;
            s.pos = std::uint8_t(1 + i % 7);
            s.mv = std::uint16_t(5000 + (i % 15) * 1000 + (i / 15) * 100);
            s.verdict = i % 3 == 0 ? ct::Verdict::Fail : ct::Verdict::Pass;
            s.measured_mv = s.mv;
            s.ma = std::uint16_t(3000 + (i % 4) * 500);
        }
        Bytes sblob(rc::steps::kMaxBlob);
        sblob.resize(rc::steps::encode(steps, sblob));
        Bytes v2(r::kMaxCardDeepV2);
        r::LeftOut lo{};
        const std::size_t n = r::pack_v2(qs::Type::Card, rec, v2, {}, sblob, &lo);
        CHECK(n != 0 && !lo.any());
        v2.resize(n);
        f.push_back({"card_steps_v2", qs::Type::Card, r::kSchemaV2, v2});
    }
    return f;
}

static std::vector<std::string> parts_of(const Fixture& x) {
    std::vector<std::string> out;
    for (unsigned i = 0; i < qs::part_count(x.rec.size()); i++) {
        char t[qs::kTextBuf];
        const std::size_t n = qs::encode_part(x.type, x.schema, x.rec, i, t, x.packed);
        out.emplace_back(t, n);
    }
    return out;
}

static std::string row_of(const Fixture& x) {
    std::string s = x.name + "\t" + std::to_string(int(x.type) | (x.packed ? qs::kPackedFlag : 0)) + "\t" + std::to_string(int(x.schema)) + "\t" + hex(x.rec);
    for (const auto& p : parts_of(x)) s += "\t" + p;
    return s;
}

static std::vector<std::vector<std::string>> read_golden() {
    std::vector<std::vector<std::string>> rows;
    std::ifstream f("tests/fixtures/qrshare.tsv");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string c;
        while (std::getline(ss, c, '\t')) cols.push_back(c);
        rows.push_back(cols);
    }
    return rows;
}

static void test_builders() {
    namespace r = qs::records;
    Bytes buf(r::kMaxEmarker);
    CHECK_EQ(r::emarker(emrec::builtin_cable(1), "x", {}, buf), r::kEmarkerHead);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[1], 'x');
    CHECK_EQ(buf[2], 0);                                                          // the name is NUL padded
    Bytes small(10);
    CHECK_EQ(r::emarker(emrec::builtin_cable(1), "x", {}, small), 0u);            // too small: 0
    const emk_quirk::Quirks q8 = eight_rows();
    CHECK_EQ(r::emarker(emrec::builtin_cable(1), "x", q8, buf), r::kMaxEmarker);
    CHECK_EQ(buf[0], r::kEmarkerQuirks);
    CHECK_EQ(qs::part_count(r::kMaxEmarker), 2u);
    CHECK_EQ(r::emarker(emrec::builtin_cable(1), "x", q8, std::span<std::uint8_t>(buf).first(r::kMaxEmarker - 1)), 0u);   // one byte short

    Bytes pb(r::kMaxPdCaps);
    const pd::SourceCaps none;
    CHECK_EQ(r::pdcaps(none, pb), 0u);                                            // no caps seen: nothing to share
    pd::SourceCaps full = caps_spr();
    full.num_pdos = pd::kMaxPdos;
    CHECK_EQ(r::pdcaps(full, pb), r::kMaxPdCaps);
    CHECK_EQ(r::pdcaps(full, small), 0u);

    Bytes cb(r::kMaxCard);
    CHECK_EQ(r::card(card_v5(), cb), r::kMaxCard);
    CHECK_EQ(r::card(card_v5(), small), 0u);

    Bytes ib(r::kMaxIdentity);
    CHECK_EQ(r::identity("1.0", "abc", 1, ib), 16u);
    Bytes tiny(3);
    CHECK_EQ(r::identity("1.0", "abc", 1, tiny), 0u);

    // LOG: the entries sit at kLogHeadMax in the buffer and move down behind the head.
    Bytes lb(r::kLogHeadMax + 6);
    const Bytes entries = {2, 10, 7, 2, 5, 8};
    std::copy(entries.begin(), entries.end(), lb.begin() + r::kLogHeadMax);
    const std::size_t ln = r::log("abc", 0x11223344, 0x01020304, true, entries.size(), lb);
    CHECK_EQ(ln, 1u + 3 + 1 + 4 + 4 + 6);
    CHECK(Bytes(lb.begin(), lb.begin() + ln) == (Bytes{3, 'a', 'b', 'c', 1, 4, 3, 2, 1, 0x44, 0x33, 0x22, 0x11, 2, 10, 7, 2, 5, 8}));
    CHECK_EQ(r::log("abc", 1, 0, false, 0, lb), 0u);                              // no entries: nothing to share
    CHECK_EQ(r::log("abc", 1, 0, false, 7, lb), 0u);                              // more entries than the buffer holds
    const std::string long_git(60, 'g');
    CHECK_EQ(r::log(long_git, 1, 0, false, 6, lb), 1u + 39 + 1 + 4 + 4 + 6);      // the hash is cut to 39 characters
}

static std::vector<std::uint8_t> pattern_bytes(std::size_t n) {
    std::vector<std::uint8_t> v(n);
    unsigned x = 7;
    for (auto& b : v) { x = x * 1103515245u + 12345u; b = std::uint8_t(x >> 16); }
    return v;
}

// ---- schema v2: the bit-packed link form of the card and the cable (k2/ui/qrshare_records.hpp) ----
static void test_pack_v2() {
    namespace r = qs::records;
    CHECK(r::has_v2(qs::Type::Card) && r::has_v2(qs::Type::Emarker));
    CHECK(!r::has_v2(qs::Type::PdCaps) && !r::has_v2(qs::Type::Log) && !r::has_v2(qs::Type::Identity) &&
          !r::has_v2(qs::Type::BootInfo));
    CHECK_EQ(r::kMaxCardV2, 242u);   // 241 + the level byte (Light / Deep cards only)
    CHECK_EQ(r::kMaxEmkV2, 459u);

    // A card: valid v1 record in, v2 out; in place gives the same bytes; the v2 record is never longer.
    const Bytes card = build([](auto o) { return r::card(card_v5(), o); }, r::kMaxCard);
    CHECK(r::valid_v1(qs::Type::Card, card));
    Bytes v2(r::kMaxEmarker), inplace = card;
    const std::size_t n = r::pack_v2(qs::Type::Card, card, v2);
    CHECK(n != 0 && n < card.size());
    CHECK_EQ(n, r::pack_v2_in_place(qs::Type::Card, inplace));
    v2.resize(n);
    inplace.resize(n);
    CHECK(v2 == inplace);
    CHECK_EQ(v2[0], r::kSchemaV2);
    // the run's level: one more byte before the CRC on a Light or Deep card (tools/k2_qr.py expands it back to byte 197);
    // a Medium card packs exactly as before
    for (const ct::Level lv : {ct::Level::Light, ct::Level::Deep}) {
        rc::Card c = card_v5(); c.level = lv;
        const Bytes rec = build([&](auto o) { return r::card(c, o); }, r::kMaxCard);
        Bytes lv2(r::kMaxEmarker);
        CHECK_EQ(r::pack_v2(qs::Type::Card, rec, lv2), n + 1);
    }
    // format 11: the Deep block rides after the level byte. A Deep card without it packs as before, a block that is not whole is
    // left out. Format 12: a Medium or Light card carries a block too (the Xiaomi section; a Medium card then writes its level
    // byte 0), and a block that would push the record past one code (kMaxCardDeepV2 = 659) is left out whole.
    {
        rc::Card c = card_v5(); c.level = ct::Level::Deep;
        const Bytes rec = build([&](auto o) { return r::card(c, o); }, r::kMaxCard);
        Bytes none(r::kMaxCardDeepV2), with(r::kMaxCardDeepV2);
        const std::size_t n0 = r::pack_v2(qs::Type::Card, rec, none);
        CHECK_EQ(n0, n + 1);
        auto blob = [](unsigned nbits) {
            Bytes b(2 + (nbits + 7) / 8);
            b[0] = std::uint8_t(nbits); b[1] = std::uint8_t(nbits >> 8);
            for (std::size_t i = 2; i < b.size(); i++) b[i] = std::uint8_t(0x5A ^ (i * 37));
            if (nbits % 8) b.back() &= std::uint8_t((1u << (nbits % 8)) - 1);
            return b;
        };
        const Bytes small_blob = blob(100);
        const std::size_t n1 = r::pack_v2(qs::Type::Card, rec, with, small_blob);
        CHECK(n1 > n0 && n1 <= n0 + 1 + (1 + 12 + 100 + 7) / 8 + 1);
        Bytes none2(r::kMaxCardDeepV2);
        CHECK_EQ(r::pack_v2(qs::Type::Card, rec, none2, Bytes{}), n0);   // an empty block changes nothing
        CHECK(std::equal(none.begin(), none.begin() + n0, none2.begin()));
        Bytes bad = small_blob; bad.pop_back();
        CHECK_EQ(r::pack_v2(qs::Type::Card, rec, none2, bad), n0);       // not whole: left out
        const Bytes worst = blob(rc::deep::kMaxBits);
        CHECK_EQ(worst.size(), rc::deep::kMaxBlob);
        const std::size_t nw = r::pack_v2(qs::Type::Card, rec, with, worst);
        CHECK(nw != 0 && nw <= r::kMaxCardDeepV2);
        CHECK_EQ(r::kMaxCardDeepV2, 659u);
        CHECK_EQ(r::kMaxCardDeepV11, 653u);
        for (const ct::Level lv : {ct::Level::Light, ct::Level::Medium}) {   // format 12: any card carries its block
            rc::Card m = card_v5(); m.level = lv;
            const Bytes mrec = build([&](auto o) { return r::card(m, o); }, r::kMaxCard);
            Bytes a(r::kMaxCardDeepV2), b(r::kMaxCardDeepV2);
            const std::size_t na = r::pack_v2(qs::Type::Card, mrec, a), nb = r::pack_v2(qs::Type::Card, mrec, b, small_blob);
            CHECK(nb > na && nb <= na + 1 + (1 + 12 + 100 + 7) / 8 + 1);   // the block (and a Medium card's level byte 0)
            Bytes old = mrec; old[4 + 33] = 11;                                                   // a format 11 card: Deep only
            CHECK_EQ(r::pack_v2(qs::Type::Card, old, b, small_blob), r::pack_v2(qs::Type::Card, old, a));
        }
        // the worst Deep card with a block at its worst (the Xiaomi section on top of the worst Deep parts): left out whole
        {
            rc::Card w = card_v5(); w.level = ct::Level::Deep;
            const Bytes wrec = build([&](auto o) { return r::card(w, o); }, r::kMaxCard);
            Bytes a(r::kMaxCardDeepV2), b(r::kMaxCardDeepV2);
            const std::size_t na = r::pack_v2(qs::Type::Card, wrec, a);
            const std::size_t nb = r::pack_v2(qs::Type::Card, wrec, b, worst);
            CHECK(nb == na || nb <= r::kMaxCardDeepV2);   // either whole (fits) or left out
        }
    }
    // the other kinds and the malformed records refuse
    CHECK(!r::valid_v1(qs::Type::Card, pattern_bytes(202)));
    CHECK_EQ(r::pack_v2(qs::Type::Card, pattern_bytes(202), v2), 0u);
    CHECK_EQ(r::pack_v2(qs::Type::Card, pattern_bytes(184), v2), 0u);   // a v5-length record is not re-packed
    CHECK(!r::valid_v1(qs::Type::PdCaps, card));
    CHECK_EQ(r::pack_v2(qs::Type::PdCaps, card, v2), 0u);
    Bytes small(8);
    CHECK_EQ(r::pack_v2(qs::Type::Card, card, small), 0u);               // out too small
    // a 184 byte record that happens to start with 0xA6 but has no payload length byte of 196
    Bytes fake = pattern_bytes(184);
    fake[0] = 0xA6;
    CHECK(!r::valid_v1(qs::Type::Card, fake));

    // A cable: 91 B plain and 510 B with eight rows; the quirk block must fit its row count.
    const Bytes emk = build([](auto o) { return r::emarker(emrec::builtin_cable(1), "EPR 50V 5A", {}, o); }, r::kMaxEmarker);
    const Bytes emk8 = build([](auto o) { return r::emarker(oneplus_mag_clone(), "OnePlus 100W mag", eight_rows(), o); },
                             r::kMaxEmarker);
    CHECK_EQ(emk8.size(), r::kMaxEmarker);
    CHECK(r::valid_v1(qs::Type::Emarker, emk));
    CHECK(r::valid_v1(qs::Type::Emarker, emk8));
    Bytes e2(r::kMaxEmarker), e8(r::kMaxEmarker);
    const std::size_t n91 = r::pack_v2(qs::Type::Emarker, emk, e2);
    const std::size_t n510 = r::pack_v2(qs::Type::Emarker, emk8, e8);
    CHECK_EQ(n91, 44u);
    CHECK_EQ(n510, 189u);                                                 // the 8-row cable: 189 B -> a 302 character link
    CHECK(n510 <= r::kMaxEmkV2);
    Bytes ip8 = emk8;
    CHECK_EQ(r::pack_v2_in_place(qs::Type::Emarker, ip8), n510);
    e8.resize(n510);
    ip8.resize(n510);
    CHECK(e8 == ip8);
    // malformed: a quirk flag without a block, a row count past the table, a block that does not fit its count
    Bytes bad = emk8;
    bad[0] = 0;
    CHECK(!r::valid_v1(qs::Type::Emarker, bad) && r::pack_v2(qs::Type::Emarker, bad, e2) == 0);
    bad = emk8;
    bad[r::kEmarkerHead + 2] = 9;
    CHECK(!r::valid_v1(qs::Type::Emarker, bad));
    bad = emk8;
    bad[r::kEmarkerHead + emk_quirk::kBlockHeader + 3] = 7;   // nrep past kMaxWords in row 0
    CHECK(!r::valid_v1(qs::Type::Emarker, bad));
    CHECK(!r::valid_v1(qs::Type::Emarker, pattern_bytes(50)));
    CHECK_EQ(r::pack_v2(qs::Type::Emarker, pattern_bytes(300), e2), 0u);
}

// What the firmware's own parsers read back from each record.
static void test_firmware_parsers_read_the_records() {
    for (const Fixture& x : fixtures()) {
        if (x.name == "emk_plain" || x.name == "emk_rows") {
            CHECK(x.rec.size() >= qs::records::kEmarkerHead);
            emrec::Record rec;
            std::memcpy(rec.data(), x.rec.data() + 1 + qs::records::kEmarkerName, rec.size());
            CHECK(emrec::valid(rec));
            const bool has_q = x.rec[0] & qs::records::kEmarkerQuirks;
            CHECK_EQ(has_q, x.name == "emk_rows");
            if (has_q) {
                emk_quirk::Quirks got;
                CHECK(emk_quirk::decode(std::span(x.rec).subspan(qs::records::kEmarkerHead), got));
                CHECK(got == eight_rows());
            } else {
                CHECK_EQ(x.rec.size(), qs::records::kEmarkerHead);
            }
        } else if (x.name == "card") {
            CHECK_EQ(x.rec.size(), rc::kMaxRecord);
            CHECK_EQ(x.rec[0], rc::kMagic);
            rc::Card d;
            CHECK(rc::decode_card(std::span(x.rec).subspan(4, rc::kPayload), d));
            CHECK(d == card_v5());
        } else if (x.name == "pdcaps_spr" || x.name == "pdcaps_epr") {
            const pd::SourceCaps c = x.name == "pdcaps_spr" ? caps_spr() : caps_epr();
            CHECK_EQ(x.rec.size(), 6u + 4u * c.num_pdos);
            CHECK_EQ(x.rec[0], c.num_pdos);
            CHECK_EQ(x.rec[1], (c.epr ? 1 : 0) | (c.epr_partial ? 2 : 0));
            CHECK_EQ(x.rec[2], c.spec_rev);
            CHECK_EQ(x.rec[3], c.active_cc);
            CHECK_EQ(x.rec[4] | x.rec[5] << 8, c.raw_header);
            for (unsigned i = 0; i < c.num_pdos; i++)
                CHECK_EQ(x.rec[6 + 4 * i] | x.rec[7 + 4 * i] << 8 | x.rec[8 + 4 * i] << 16 | std::uint32_t(x.rec[9 + 4 * i]) << 24, c.pdos[i].raw);
        } else if (x.name == "identity") {
            CHECK_EQ(std::string(x.rec.begin(), x.rec.end()) == "fw=1.0 g=fcb3128-dirty p=1", true);
        } else if (x.name == "log") {
            std::size_t entries = 0;
            log_record(&entries);
            CHECK(entries > 0);
            CHECK_EQ(x.rec.size(), 1u + 13 + 1 + 4 + 4 + entries);
            CHECK_EQ(x.rec[0], 13);
            CHECK_EQ(std::string(x.rec.begin() + 1, x.rec.begin() + 14) == "fcb3128-dirty", true);
            CHECK_EQ(x.rec[14], 1);                                                // flags: older entries were dropped
            CHECK_EQ(x.rec[19] | x.rec[20] << 8, 4321);                            // now_ms
            std::size_t at = 23, count = 0;                                        // whole entries to the last byte
            while (at < x.rec.size()) { at += 1 + x.rec[at]; count++; }
            CHECK_EQ(at, x.rec.size());
            CHECK(count >= 2);
        } else if (x.name == "boot") {
            CHECK_EQ(std::string(x.rec.begin(), x.rec.end()).rfind("K2B1 fw=1.0 g=fcb3128-dirty p=1 ", 0), 0u);
        } else if (x.name == "card_v2" || x.name == "emk_rows_v2") {
            // the schema v2 record is the bit-packed form of the plain twin row
            const std::string base = x.name.substr(0, x.name.size() - 3);
            for (const Fixture& b : fixtures())
                if (b.name == base) {
                    Bytes v2(qs::records::kMaxEmarker);
                    CHECK_EQ(qs::records::pack_v2(b.type, b.rec, v2), x.rec.size());
                    v2.resize(x.rec.size());
                    CHECK(v2 == x.rec);
                    CHECK_EQ(x.rec[0], qs::records::kSchemaV2);
                }
        } else if (x.name == "loop") {
            const auto r = k2::loopprobe::decode(x.rec);   // the probe's own decoder reads the shared record back
            CHECK(r.has_value());
            if (r) CHECK_EQ(r->drop[3].ibus.avg, -228);
        } else if (x.name == "battery") {
            k2::battery::Record r;                          // the recorder's own decoder reads the shared record back
            CHECK(k2::battery::decode(x.rec, r));
            CHECK(k2::battery::has_efficiency(r));
            CHECK_EQ(r.id, 7);
        }
    }
}

// The golden file against the builders, and the reader against the golden file.
static void test_golden() {
    if (const char* w = std::getenv("K2_QRSHARE_WRITE")) {
        std::ofstream o(w);
        o << "# name\ttype\tschema\trecord hex\tpart texts (K2:<tag><schema>:<base45 frame>)\n";
        for (const Fixture& x : fixtures()) o << row_of(x) << "\n";
        std::printf("wrote %s\n", w);
    }
    const auto rows = read_golden();
    const auto fx = fixtures();
    CHECK_EQ(rows.size(), fx.size());
    for (std::size_t i = 0; i < fx.size() && i < rows.size(); i++) {
        const auto& r = rows[i];
        CHECK(r.size() >= 5);
        if (r.size() < 5) continue;
        CHECK(r[0] == fx[i].name);
        CHECK_EQ(std::stoi(r[1]), int(fx[i].type) | (fx[i].packed ? qs::kPackedFlag : 0));
        CHECK_EQ(std::stoi(r[2]), int(fx[i].schema));
        CHECK(r[3] == hex(fx[i].rec));              // the builder still produces the golden record
        const auto parts = parts_of(fx[i]);
        CHECK_EQ(r.size(), 4 + parts.size());
        for (std::size_t p = 0; p < parts.size() && 4 + p < r.size(); p++) CHECK(r[4 + p] == parts[p]);

        // The reader (a different code path from the builder) reassembles the golden texts, in reverse order.
        Bytes buf(qs::kMaxRecord);
        qs::Assembler a(buf);
        qs::Assembler::Result res = qs::Assembler::Result::Bad;
        for (std::size_t p = r.size(); p-- > 4;) res = a.feed(r[p]);
        CHECK(res == qs::Assembler::Result::Done);
        CHECK(a.type() == fx[i].type);
        CHECK_EQ(a.packed(), fx[i].packed);
        CHECK(Bytes(a.record().begin(), a.record().end()) == unhex(r[3]));
        if (fx[i].packed) {   // the block inflates to the plain fixture of the same name
            Bytes raw(qs::kMaxRecord);
            const std::size_t rn = lz::decompress(a.record(), raw);
            raw.resize(rn == lz::kError ? 0 : rn);
            for (const Fixture& base : fx)
                if (base.name + "_lz" == fx[i].name) CHECK(raw == base.rec);
        }

        // Every golden part is a QR symbol of version <= 12 that the independent symbol reader returns unchanged.
        for (std::size_t p = 4; p < r.size(); p++) {
            static qr::Workspace w;
            const int n = qr::encode_text(r[p].c_str(), w, qr::kMaxVersion);
            CHECK(n >= 21);
            const qrdec::Result d = qrdec::decode(n, [&](int x, int y) { return qr::dark(w, x, y); });
            CHECK(d.ok);
            CHECK(d.text == r[p]);
        }
    }
}

// Part counts by record: the multipart share the UI shows (the eight-row clone) needs two.
static void test_part_counts() {
    for (const Fixture& x : fixtures()) {
        // the eight-row clone is two parts plain (its packed and v2 forms are one); the 399-byte loop probe result is two; so is a dense PD Spec run
        const unsigned want = x.name == "emk_rows" || x.name == "loop" || x.name == "pdspec" || x.name == "pdspec_v3" || x.name == "pdspec_v7" ||
                               x.name == "card_steps_v2" ? 2u : 1u;
        CHECK_EQ(qs::part_count(x.rec.size()), want);
        if (x.packed) CHECK(x.rec.size() * 4 <= (x.name == "emk_rows_lz" ? 510u : 184u) * 3);
        if (x.name == "loop") {   // pack() declines it: the share view cycles the two parts
            Bytes z(lz::bound(x.rec.size()));
            CHECK_EQ(qs::pack(x.rec, z), 0u);
        }
    }
}

int main() {
    test_builders();
    test_pack_v2();
    test_pdspec();
    test_firmware_parsers_read_the_records();
    test_golden();
    test_part_counts();
    return test_report("test_qrshare_records");
}
