// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Lossless proof, grid-identity proof, and size / QR-fit measurements for report_card_steps.
#include "test_util.h"
#include "card_steps_fixture.h"
#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/core/packstore.hpp"
#include "k2/ui/qr.hpp"
#include "k2/ui/qrshare_link.hpp"
#include "k2/ui/qrshare_records.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

using namespace k2;
namespace ct = charger_test;
namespace rl = result_layout;
namespace cs = report_card::steps;

static std::vector<uint8_t> enc(const std::vector<ct::Step>& s) {
    std::vector<uint8_t> b(cs::kMaxBlob);
    b.resize(cs::encode(s, b));
    return b;
}
static std::vector<ct::Step> dec(const std::vector<uint8_t>& b) {
    std::vector<ct::Step> s(ct::kMaxSteps);
    s.resize(cs::decode(b, s));
    return s;
}

static void check_round_trip(const std::vector<ct::Step>& in) {
    const auto b = enc(in);
    CHECK_EQ(b.empty(), false);
    const auto out = dec(b);
    CHECK_EQ(out.size(), in.size());
    for (size_t i = 0; i < in.size() && i < out.size(); ++i) CHECK_EQ(cs::same(in[i], out[i]), true);
}

static void check_same_grid(const std::vector<ct::Step>& in) {
    const auto out = dec(enc(in));
    static rl::CompactGrid ga, gb;
    std::array<rl::CompactLine, rl::kMaxLines> la{}, lb{};
    const size_t na = rl::build_compact(ga, rl::kGridMetrics, la, in), nb = rl::build_compact(gb, rl::kGridMetrics, lb, out);
    CHECK_EQ(na, nb);
    CHECK_EQ(ga.row_count, gb.row_count);
    for (size_t i = 0; i < na && i < nb; ++i) CHECK_EQ(la[i].raw, lb[i].raw);
    CHECK_EQ(std::memcmp(ga.rows.data(), gb.rows.data(), sizeof ga.rows), 0);
    CHECK_EQ(std::memcmp(ga.pool.data(), gb.pool.data(), sizeof ga.pool), 0);
    for (size_t r = 0; r < ga.row_count; ++r) {
        rl::RowTokens ta, tb;
        rl::row_tokens(ga, r, in, {}, ta);
        rl::row_tokens(gb, r, out, {}, tb);
        CHECK_EQ(ta.count, tb.count);
        for (unsigned k = 0; k < ta.count && k < tb.count; ++k) {
            const rl::Token &a = ta.toks[k], &b = tb.toks[k];
            CHECK_EQ(std::strcmp(a.text, b.text), 0);
            CHECK_EQ(int(a.tone), int(b.tone));
            CHECK_EQ(a.chip == b.chip && a.glue == b.glue && a.kind == b.kind && a.mv == b.mv && a.sweep == b.sweep, true);
        }
        CHECK_EQ(std::strcmp(ta.label, tb.label), 0);
    }
}

static void test_round_trips() {
    check_round_trip(stepsfx::example_100w());
    check_same_grid(stepsfx::example_100w());
    check_round_trip(stepsfx::pd_only_65w());
    check_same_grid(stepsfx::pd_only_65w());
    check_round_trip(stepsfx::realistic_112());
    check_same_grid(stepsfx::realistic_112());
    check_round_trip(stepsfx::worst());
}

// The SCP sweep row carries its range as the word hi << 16 | lo (format 2); an older blob (format 1, no SCP word) still decodes.
static void test_scp_sweep_row_round_trips() {
    using stepsfx::st; using A = ct::Algorithm; using G = ct::Group; using V = ct::Verdict;
    std::vector<ct::Step> s;
    for (unsigned mv : {5000u, 10000u, 11000u, 4500u}) s.push_back(st(A::Scp, G::Scp, 0, mv, V::Pass, mv + 10, ct::Reason::None, 0, 2250));
    s.push_back(st(A::Scp, G::Scp, 0, 11000, V::Pass, 11010, ct::Reason::None, 11000u << 16 | 4500u, 3000, false, false, ct::kDetailSweep));
    s.push_back(st(A::Scp, G::Scp, 0, 5000, V::Pass, 5010, ct::Reason::None, 0, 4000));
    check_round_trip(s);
    check_same_grid(s);
    const auto b = enc(s);
    CHECK_EQ(b.size() > 2 && (b[2] & 7u) == 2u, true);   // format 2
    const auto out = dec(b);
    CHECK_EQ(out.size() == 6 && out[4].pdo == (11000u << 16 | 4500u) && ct::is_scp_sweep(out[4]), true);
    // A QC3 sweep row (Deep) carries its range word: format 3, written only then
    std::vector<ct::Step> q;
    for (unsigned mv : {5000u, 9000u, 12000u, 9000u}) q.push_back(st(A::Qc3, G::Qc3, 0, mv, V::Pass, mv + 10, ct::Reason::None));
    q.push_back(st(A::Qc3, G::Qc3, 0, 3600, V::Pass, 3610, ct::Reason::None, 12000u << 16 | 3600u, 0, false, false, ct::kDetailSweep));
    q.push_back(st(A::Qc3, G::Qc3, 0, 5000, V::Pass, 5010, ct::Reason::None));
    check_round_trip(q);
    const auto bq = enc(q);
    CHECK_EQ(bq.size() > 2 && (bq[2] & 7u) == 3u, true);
    const auto oq = dec(bq);
    CHECK_EQ(oq.size() == 6 && oq[4].pdo == (12000u << 16 | 3600u) && ct::is_qc3_sweep(oq[4]), true);
    // format 4: the rows the plan dropped past kMaxSteps ride the head
    const auto b4 = [&] { std::vector<uint8_t> o(cs::kMaxBlob); o.resize(k2::report_card::steps::encode(q, o, 9)); return o; }();
    CHECK_EQ(b4.size() > 2 && (b4[2] & 7u) == 4u, true);
    { std::vector<ct::Step> o4(ct::kMaxSteps); uint8_t d = 0;
      CHECK_EQ(k2::report_card::steps::decode(b4, o4, &d), q.size()); CHECK_EQ(unsigned(d), 9u); CHECK_EQ(o4[4].pdo, 12000u << 16 | 3600u); }
    // format 5: the Deep-only checks ride the head after the dropped count
    {
        ct::DeepChecks d{};
        d.divider = ct::Divider::Apple24; d.switching = ct::Switching::Back; d.sw_unit = 1 + unsigned(ct::Unit::Qc3);
        d.cable = {ct::CableRead{ct::CableSkip::Ran, false, 60, 0x1234}, ct::CableRead{ct::CableSkip::Ran, false, 60, 0x1234},
                   ct::CableRead{ct::CableSkip::Ran, true, 100, 0xBEEF}};
        std::vector<uint8_t> b5(cs::kMaxBlob);
        b5.resize(k2::report_card::steps::encode(q, b5, 9, &d));
        CHECK_EQ(b5.size() > 2 && (b5[2] & 7u) == 5u, true);
        std::vector<ct::Step> o5(ct::kMaxSteps); uint8_t dd = 0; ct::DeepChecks back{};
        CHECK_EQ(k2::report_card::steps::decode(b5, o5, &dd, &back), q.size());
        CHECK_EQ(unsigned(dd), 9u); CHECK_COND(back == d); CHECK_EQ(o5[4].pdo, 12000u << 16 | 3600u);
        const ct::DeepChecks none{};   // no deep check ran: the format stays what the steps need
        std::vector<uint8_t> b3(cs::kMaxBlob);
        b3.resize(k2::report_card::steps::encode(q, b3, 0, &none));
        CHECK_EQ(b3 == bq, true);
        back.divider = ct::Divider::Short;
        CHECK_EQ(k2::report_card::steps::decode(bq, o5, nullptr, &back), q.size()); CHECK_COND(back == ct::DeepChecks{});   // older: not run
        std::printf("[card-steps] deep blob %s\n", [&] { std::string h; char x[3]; for (auto c : b5) { std::snprintf(x, 3, "%02x", c); h += x; } return h; }().c_str());
    }
    std::printf("[card-steps] dropped blob %s\n", [&] { std::string h; char x[3]; for (auto c : b4) { std::snprintf(x, 3, "%02x", c); h += x; } return h; }().c_str());
    std::printf("[card-steps] qc3 sweep blob %s\n", [&] { std::string h; char x[3]; for (auto c : bq) { std::snprintf(x, 3, "%02x", c); h += x; } return h; }().c_str());
    // tools/report_card.py and tools/web/cardsteps.js pin this blob (tests/test_report_card_py.py, tests/test_cardsteps.mjs)
    // format 1 (tests/fixtures/card_steps_golden.json pd_only_65w): 7 steps
    static const char kV1[] = "900139144b6400004bb400004b2c014051900100590837b0201008158140102582c1204f0404428a202ac510291265444974133b";
    std::vector<uint8_t> v1;
    for (size_t i = 0; kV1[i] && kV1[i + 1]; i += 2) v1.push_back(uint8_t(std::stoul(std::string(kV1 + i, 2), nullptr, 16)));
    CHECK_EQ(dec(v1).size(), 7u);
}
static void test_empty_and_malformed() {
    std::array<ct::Step, 4> o{};
    CHECK_EQ(cs::decode({}, o), 0u);
    const uint8_t bad[3] = {9, 0, 0xFF};
    CHECK_EQ(cs::decode(bad, o), 0u);
}

static void print_sizes() {
    const size_t pd = enc(stepsfx::pd_only_65w()).size();
    const size_t ex = enc(stepsfx::example_100w()).size();
    const size_t r112 = enc(stepsfx::realistic_112()).size();
    const size_t wc = enc(stepsfx::worst()).size();
    std::vector<ct::Step> rep;
    const auto ex_rows = stepsfx::example_100w();
    while (rep.size() < ct::kMaxSteps) rep.push_back(ex_rows[rep.size() % ex_rows.size()]);
    const size_t rep112 = enc(rep).size();
    std::printf("[sizes] pd-only (7): %zu B | example (26): %zu B | realistic-112: %zu B | repeated-112: %zu B | worst (112): %zu B\n",
                pd, ex, r112, rep112, wc);
    std::printf("[sizes] QR link max record: %zu B (v21 level L = %zu chars)\n",
                qrshare::link::kMaxRecord, qrshare::link::kQrBytes);
}

static void test_qr_single_code_fit() {
    auto measure = [](const char* label, const std::vector<ct::Step>& steps) {
        const auto sblob = enc(steps);
        report_card::Card c = report_card::build(steps, {}, {}, {.fp = 0x12345678, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                                                 {.fw = 0x01020304, .boots = 1, .uptime_s = 10}, ct::State::Done, ct::Reason::None);
        std::array<uint8_t, report_card::kMaxRecord> v1{};
        const size_t v1n = report_card::encode_card(v1, c);
        std::array<uint8_t, qrshare::records::kMaxCardDeepV2> v2{};
        const size_t v2n = qrshare::records::pack_v2(qrshare::Type::Card, {v1.data(), v1n}, v2, {}, sblob);
        CHECK_EQ(v2n > 0, true);
        CHECK_EQ(v2n <= qrshare::link::kMaxRecord, true);
        std::array<char, qrshare::link::kMaxText + 1> link{};
        const size_t ln = qrshare::link::encode_v2(qrshare::Type::Card, {v2.data(), v2n}, link);
        CHECK_EQ(ln > 0, true);
        CHECK_EQ(ln <= qrshare::link::kQrBytes, true);
        std::array<uint8_t, qr::buf_len_for(qrshare::link::kMaxVersion)> qcode{}, qtemp{};
        std::memcpy(qtemp.data(), link.data(), ln);
        const int mods = qr::encode_placed(qcode.data(), qtemp.data(), ln, qrshare::link::kMaxVersion);
        CHECK_EQ(mods > 0, true);
        const int ver = (mods - 17) / 4;
        CHECK_EQ(ver <= qrshare::link::kMaxVersion, true);
        std::printf("[qr-fit] %-14s: steps=%3zu (%3zu B) -> v2_rec=%3zu B, link=%3zu chars, QR v%d (<= v%d)\n",
                    label, steps.size(), sblob.size(), v2n, ln, ver, qrshare::link::kMaxVersion);
    };
    measure("pd-only", stepsfx::pd_only_65w());
    measure("example-26", stepsfx::example_100w());
    measure("realistic-112", stepsfx::realistic_112());
}

static void test_non_pd_continuous_light_run() {
    // Real Light CT runs emit continuous=true on multi-step non-PD sequences (ufcs, qc2, qc3, qc3+).
    std::vector<ct::Step> steps;
    auto push = [&](ct::Group g, ct::Algorithm a, uint16_t mv, uint16_t meas, uint16_t ma,
                    ct::Verdict v, ct::Reason r, uint8_t detail, uint8_t tries, bool cont, uint32_t pdo = 0) {
        ct::Step s{};
        s.group = g; s.algorithm = a; s.mv = mv; s.measured_mv = meas; s.ma = ma;
        s.verdict = v; s.reason = r; s.detail = detail; s.tries = tries;
        s.continuous = cont; s.pdo = pdo;
        steps.push_back(s);
    };
    push(ct::Group::Vooc, ct::Algorithm::Vooc, 5000, 5084, 0, ct::Verdict::Skip, ct::Reason::Request, 13, 2, false);
    push(ct::Group::SuperVooc, ct::Algorithm::SuperVooc, 5000, 5084, 0, ct::Verdict::Skip, ct::Reason::Request, 13, 2, false);
    push(ct::Group::SuperVooc65, ct::Algorithm::SuperVooc65, 5000, 5084, 0, ct::Verdict::Skip, ct::Reason::Request, 13, 2, false);
    push(ct::Group::Vivo, ct::Algorithm::Vivo, 5000, 5086, 0, ct::Verdict::Skip, ct::Reason::Request, 7, 0, false);
    push(ct::Group::Vivo, ct::Algorithm::Vivo, 9000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, false);
    push(ct::Group::Pd, ct::Algorithm::Pd3Fixed, 5000, 0, 3000, ct::Verdict::Skip, ct::Reason::None, 0, 0, false, 0x0801912C);
    steps.back().pos = 1;
    push(ct::Group::Ufcs, ct::Algorithm::Ufcs, 5000, 5084, 0, ct::Verdict::Skip, ct::Reason::Request, 6, 0, false);
    push(ct::Group::Ufcs, ct::Algorithm::Ufcs, 9000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    push(ct::Group::Ufcs, ct::Algorithm::Ufcs, 12000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    push(ct::Group::Qc2, ct::Algorithm::Qc2, 5000, 5085, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, false);
    push(ct::Group::Qc2, ct::Algorithm::Qc2, 9000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    push(ct::Group::Qc2, ct::Algorithm::Qc2ClassB, 20000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    push(ct::Group::Qc3, ct::Algorithm::Qc3, 5000, 4981, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, false);
    push(ct::Group::Qc3, ct::Algorithm::Qc3, 9000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    push(ct::Group::Qc3Plus, ct::Algorithm::Qc3Plus, 5000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, false);
    push(ct::Group::Qc3Plus, ct::Algorithm::Qc3Plus, 9000, 0, 0, ct::Verdict::Skip, ct::Reason::None, 0, 0, true);
    check_round_trip(steps);
    check_same_grid(steps);

    const auto sblob = enc(steps);
    report_card::Card c = report_card::build(steps, {}, {}, {.fp = 0x0152F8AB, .pdp_w = 60},
                                             {.fw = 0x117C6731, .boots = 1, .uptime_s = 10}, ct::State::Done, ct::Reason::None);
    std::array<uint8_t, report_card::kMaxRecord> v1{};
    const size_t v1n = report_card::encode_card(v1, c);
    std::array<uint8_t, qrshare::records::kMaxCardDeepV2> v2{};
    const size_t v2n = qrshare::records::pack_v2(qrshare::Type::Card, {v1.data(), v1n}, v2, {}, sblob);
    CHECK_EQ(v2n > 0 && v2n <= qrshare::link::kMaxRecord, true);
}

// A Deep card whose block plus steps pass one code: the steps are left out, and the packer says so (LeftOut) with the sizes,
// so the share can log and show it. A card that fits says nothing.
static void test_left_out_reported() {
    namespace r = qrshare::records;
    const auto steps = stepsfx::realistic_112();
    const auto sblob = enc(steps);
    report_card::Card c = report_card::build(steps, {}, {}, {.fp = 0x12345678, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 67},
                                             {.fw = 0x01020304, .boots = 1, .uptime_s = 10}, ct::State::Done, ct::Reason::None);
    c.level = ct::Level::Deep;
    c.card_no = 15;
    std::array<uint8_t, report_card::kMaxRecord> v1{};
    const size_t v1n = report_card::encode_card(v1, c);
    // a Deep block the size of a three-sweep run (~300 B)
    std::vector<uint8_t> deep(2 + 300);
    const unsigned nbits = 300 * 8;
    deep[0] = uint8_t(nbits); deep[1] = uint8_t(nbits >> 8);
    for (size_t i = 2; i < deep.size(); i++) deep[i] = uint8_t(0x5A ^ (i * 37));
    std::array<uint8_t, r::kMaxCardDeepV2> v2{};
    r::LeftOut lo{};
    const size_t n = r::pack_v2(qrshare::Type::Card, {v1.data(), v1n}, v2, deep, sblob, &lo);
    CHECK_EQ(n > 0 && n <= r::kMaxCardDeepV2, true);
    CHECK_EQ(lo.any(), true);
    CHECK_EQ(!lo.deep, true);
    CHECK_EQ(lo.steps, true);
    CHECK_EQ(unsigned(lo.card_no), 15u);
    CHECK_EQ(unsigned(lo.cap_bits), unsigned(r::kMaxCardDeepV2 * 8));
    CHECK_EQ(lo.steps_need_bits > lo.cap_bits, true);
    CHECK_EQ(lo.deep_need_bits <= lo.cap_bits, true);
    std::array<uint8_t, r::kMaxCardDeepV2> v2d{};
    CHECK_EQ(r::pack_v2(qrshare::Type::Card, {v1.data(), v1n}, v2d, deep, {}), n);   // the same record as with no steps given
    std::printf("[left-out] deep %u B + %zu steps (%zu B): steps need %u bits, one code holds %u\n", 300u, steps.size(), sblob.size(),
                unsigned(lo.steps_need_bits), unsigned(lo.cap_bits));

    // the same card without its Deep block carries the steps: nothing is left out
    r::LeftOut none{};
    none.steps = true;   // pack_v2 clears it
    CHECK_EQ(r::pack_v2(qrshare::Type::Card, {v1.data(), v1n}, v2, {}, sblob, &none) > 0, true);
    CHECK_EQ(!none.any(), true);
}

int main() {
    test_left_out_reported();
    test_round_trips();
    test_non_pd_continuous_light_run();
    test_empty_and_malformed();
    test_scp_sweep_row_round_trips();
    test_qr_single_code_fit();
    print_sizes();
    return test_report("card_steps");
}
