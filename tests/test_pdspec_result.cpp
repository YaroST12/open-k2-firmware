// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check result (k2/pdspec/result.hpp): the judging rule with the sample bracket, the aggregate, the score and the blob layout.
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "k2/core/strpack.hpp"
#include "k2/pdspec/result.hpp"
#include "test_util.h"

// Names and keys may be K2_P-packed: compare their text.
static std::string_view txt(const char* s) {
    static char b[4][64];
    static unsigned i;
    return k2::strpack::unpack(s, b[i++ & 3]);
}

using namespace k2::pdspec;

namespace {

void bracket_counts_in_the_measurements_favour() {
    // Accept -> PS_RDY limit 325 ms: 330 ms seen with a 6 ms gap before it may have been 324.x ms: not a fail; with a 4 ms gap it is.
    CHECK_COND(passes(Kind::Max, {330000, 6000, 0, 325000}));
    CHECK_COND(!passes(Kind::Max, {330000, 4000, 0, 325000}));
    CHECK_EQ(excess(Kind::Max, {330000, 4000, 0, 325000}), 1000);
    // A minimum (tSrcTransition 25 ms): the departure seen at 26 ms is at most 26 ms: passes; at 24 ms it certainly started early.
    CHECK_COND(passes(Kind::Min, {26000, 3000, 25000, 0}));
    CHECK_COND(!passes(Kind::Min, {24000, 3000, 25000, 0}));
    // A range: both edges.
    CHECK_COND(passes(Kind::Range, {13000, 5, 12000, 15000}));
    CHECK_COND(!passes(Kind::Range, {11000, 5, 12000, 15000}));
    CHECK_COND(!passes(Kind::Range, {15100, 5, 12000, 15000}));
}

void aggregate_keeps_the_worst() {
    Agg a;
    CHECK_COND(a.verdict() == Verdict::Skip);
    a.add(Kind::Max, {200000, 1000, 0, 325000, 1, 2});
    a.add(Kind::Max, {300000, 1000, 0, 325000, 2, 3});   // closest to the limit while all pass
    CHECK_COND(a.verdict() == Verdict::Pass);
    CHECK_EQ(a.worst, 300000);
    CHECK_EQ(int(a.a), 2);
    a.add(Kind::Max, {400000, 1000, 0, 325000, 3, 1});
    a.add(Kind::Max, {340000, 1000, 0, 325000, 4, 1});
    CHECK_COND(a.verdict() == Verdict::Fail);
    CHECK_EQ(int(a.n), 4);
    CHECK_EQ(int(a.fails), 2);
    CHECK_EQ(a.worst, 400000);
    CHECK_EQ(int(a.a), 3);
    CHECK_EQ(a.hi, 325000);
}

// An Accept from the ms fallback, 20 ms with a 5 ms bracket against 17 ms, passes on its bracket: it is kept at the limit, so the
// worst never reads over a limit the verdict passed (hardware 2026-11-19); a clean 16 ms later is not worse than it.
void a_pass_on_its_bracket_is_kept_at_its_limit() {
    Agg a;
    a.add(Kind::Max, {12000, 0, 0, 17000, 1, 1});
    a.add(Kind::Max, {20000, 5000, 0, 17000, 2, 2});
    CHECK_COND(a.verdict() == Verdict::Pass);
    CHECK_EQ(a.worst, 17000);
    CHECK_EQ(int(a.a), 2);
    a.add(Kind::Max, {16000, 0, 0, 17000, 3, 3});
    CHECK_EQ(int(a.a), 2);
    a.add(Kind::Max, {23000, 5000, 0, 17000, 4, 4});   // over even at its low end
    CHECK_COND(a.verdict() == Verdict::Fail);
    CHECK_EQ(a.worst, 23000);
}

// A failing check adds its weight x1, x5 or x10 by the share of its own measurements that failed (the vectors are shared with the Python
// and web twins), and runs A and B add up to 36 and 35.
void score_by_the_share_of_fails() {
    std::array<Agg, kChecks> agg{};
    CHECK_EQ(int(score(agg)), 0);
    agg[std::size_t(Check::FallTime)].n = 100; agg[std::size_t(Check::FallTime)].fails = 33;   // weight 2, x10
    agg[std::size_t(Check::HrSafe0V)].n = 1; agg[std::size_t(Check::HrSafe0V)].fails = 1;       // weight 5, x1
    CHECK_EQ(int(score(agg)), 25);

    std::string path = __FILE__;
    path = path.substr(0, path.rfind('/')) + "/fixtures/pdspec/score_vectors.tsv";
    FILE* f = std::fopen(path.c_str(), "rb");
    CHECK_COND(f);
    if (!f) return;
    char line[200];
    int rows = 0;
    std::uint32_t total[2]{};
    std::array<Agg, kChecks> run[2]{};
    while (std::fgets(line, sizeof line, f)) {
        char tag[4], name[32];
        unsigned weight, n, fails, want;
        if (line[0] == '#' || std::sscanf(line, "%3s %31s %u %u %u %u", tag, name, &weight, &n, &fails, &want) != 6) continue;
        ++rows;
        if (tag[0] != 'm') CHECK_EQ(int(fails ? weight * share_factor(n, fails) : 0u), int(want));
        if (tag[0] == '-') continue;
        std::size_t k = 0;
        while (k < kChecks && txt(kDefs[k].key) != name) ++k;
        CHECK_COND(k < kChecks);
        if (k == kChecks) continue;
        CHECK_EQ(int(kDefs[k].weight), int(weight));
        if (tag[0] == 'm') {
            CHECK_COND(marginal_check(Check(k)));
            CHECK_EQ(int(penalty(Check(k), n, fails, true)), int(want));
            continue;
        }
        const int r = tag[0] == 'B';
        run[r][k].n = static_cast<std::uint16_t>(n); run[r][k].fails = static_cast<std::uint16_t>(fails);
        total[r] += want;
    }
    std::fclose(f);
    CHECK_COND(rows >= 30);
    CHECK_EQ(int(score(run[0])), 36); CHECK_EQ(int(total[0]), 36);
    CHECK_EQ(int(score(run[1])), 35); CHECK_EQ(int(total[1]), 35);
}

// A check whose limit is inferred (no figure in the specification behind it) is reported, never judged: the measured value and the
// count over the inferred limit stay in the result, the verdict reads "unverified" and it adds nothing to the score.
void inferred_limits_are_unverified() {
    // Since the Type-C rows came in (docs/protocols/PD_TYPEC_BC12_SPEC_REFERENCE.md) the detach pair is judged; the 20 mV PPS settle (under the
    // meter's resolution) is the one unverified check; the toggle and backlash probes are judged on K2 limits (coordinator 2026-12-11).
    CHECK_COND(def(Check::PpsSettle).inferred);
    for (std::size_t k = 0; k < kChecks; ++k) CHECK_COND(def(Check(k)).inferred == (Check(k) == Check::PpsSettle));
    CHECK_COND(txt(verdict_name(Verdict::Unverified)) == "unverified");
    Agg slow;
    slow.add(Kind::Max, {40000, 1000, 0, 25000});
    CHECK_COND(verdict(Check::PpsSettle, slow) == Verdict::Unverified);
    CHECK_EQ(int(slow.fails), 1);   // the count over the inferred limit is kept
    CHECK_COND(verdict(Check::PpsBand, slow) == Verdict::Fail);
    CHECK_COND(verdict(Check::PpsSettle, Agg{}) == Verdict::Skip);   // nothing measured is still a skip
    std::array<Agg, kChecks> agg{};
    agg[std::size_t(Check::PpsSettle)].fails = 2;      // weight 1, unverified
    CHECK_EQ(int(score(agg)), 0);
    agg[std::size_t(Check::HrSafe0V)].fails = 1;       // weight 5, sourced
    CHECK_EQ(int(score(agg)), 5);
    // The blob carries the verdict the report shows.
    std::array<Agg, kChecks> b_agg{};
    b_agg[std::size_t(Check::PpsSettle)] = slow;
    BlobHead h;
    Timers t;
    const BlobReader r(h, b_agg, t, {}, {});
    std::array<std::uint8_t, 1> v{};
    CHECK_EQ(int(r.read(kBlobHeader + std::size_t(Check::PpsSettle) * kAggBytes, v)), 1);
    CHECK_EQ(int(v[0]), int(Verdict::Unverified));
}

// A list-change stop adds a trailer after the pass records (header byte 23 = 1); every other blob is byte for byte what it was.
void blob_change_trailer() {
    BlobHead h;
    std::array<Agg, kChecks> agg{};
    Timers t;
    std::array<TransRec, 1> tr{};
    CapsChange c;
    c.why = ChgWhy::Less; c.fault = 3; c.pos = 2; c.epr = true; c.family = 4; c.item = 5; c.items = 6; c.at_ms = 0x01020304u;
    c.old_raw[0] = 0x11223344u; c.old_raw[6] = 0xAABBCCDDu; c.new_raw[0] = 0x55667788u; c.new_raw[6] = 0x99u;
    const BlobReader none(h, agg, t, tr, {});
    const BlobReader r(h, agg, t, tr, {}, &c);
    CHECK_EQ(int(r.size()), int(none.size() + kChangeBytes));
    CHECK_EQ(int(r.size()), int(blob_len(1, 0, true)));
    std::vector<std::uint8_t> a(none.size()), b(r.size());
    CHECK_EQ(int(none.read(0, a)), int(a.size()));
    CHECK_EQ(int(r.read(0, b)), int(b.size()));
    CHECK_EQ(int(a[23]), 0);
    CHECK_EQ(int(b[23]), 1);
    for (std::size_t i = 0; i + kFpBytes < a.size(); ++i) if (i != 23) CHECK_EQ(int(b[i]), int(a[i]));
    const std::size_t o = a.size() - kFpBytes;
    const int want[12] = {int(ChgWhy::Less), 3, 2, 1, 4, 5, 6, 0, 4, 3, 2, 1};
    for (int i = 0; i < 12; ++i) CHECK_EQ(int(b[o + i]), want[i]);
    CHECK_EQ(int(b[o + 12]), 0x44);
    CHECK_EQ(int(b[o + 12 + 3]), 0x11);
    CHECK_EQ(int(b[o + 12 + 24]), 0xDD);
    CHECK_EQ(int(b[o + 12 + 27]), 0xAA);
    CHECK_EQ(int(b[o + 12 + 28]), 0x88);
    CHECK_EQ(int(b[o + 12 + 28 + 24]), 0x99);
    std::array<std::uint8_t, 8> tail{};
    CHECK_EQ(int(r.read(r.size() - 4, tail)), 4);   // a read past the end is cut
    CHECK_EQ(int(r.read(r.size(), tail)), 0);
    CHECK_COND(txt(chg_name(ChgWhy::NeverSettled)) == "never settled");
    CHECK_COND(txt(chg_name(ChgWhy::Churn)) == "list keeps changing");
}

void defs_are_complete() {
    for (const auto& d : kDefs) {
        CHECK_COND(d.key != nullptr && d.label != nullptr);
        CHECK_COND(txt(d.label).size() <= 13);
    }
    CHECK_COND(txt(def(Check::SourceReset).key) == "source_reset");
    // PSC1 readers see the first 21 checks in their old order; the new ones are appended.
    CHECK_EQ(int(Check::SourceReset) + 1, int(kChecksPsc1));
    CHECK_COND(txt(def(Check::ReattachCaps).key) == "reattach_caps");
    // The verified limits are judged: the detach pair (Type-C) and the programmable band / PS_RDY; the 20 mV settle stays unverified.
    for (const Check c : {Check::DetachSafe0V, Check::Reattach, Check::PpsBand, Check::PpsPsRdy, Check::PpsStatus, Check::AvsBand})
        CHECK_COND(!def(c).inferred);
    CHECK_COND(def(Check::PpsSettle).inferred);
    CHECK_COND(avs_check(Check::AvsTrack) && !avs_check(Check::PpsTrack));
    for (std::size_t k = 0; k < kChecks; ++k) CHECK_COND(avs_check(Check(k)) == (txt(kDefs[k].key).substr(0, 4) == "avs_"));
    for (std::size_t k = 0; k < kChecks; ++k) CHECK_COND(eavs_check(Check(k)) == (txt(kDefs[k].key).substr(0, 5) == "eavs_"));
}

// The keys are released names: these pins fail when one is renamed. The display order follows the key, the wire id the enum.
void keys_are_released() {
    const auto key = [](Check c) { char t[4]; key_text(c, t); return std::string(t); };
    CHECK_COND(key(Check::AcceptTime) == "T10");
    CHECK_COND(key(Check::PdoOrder) == "C10");
    CHECK_COND(key(Check::PpsStable) == "P20" && key(Check::AvsStable) == "A20" && key(Check::EAvsStable) == "E20");
    CHECK_COND(key(Check::SourceReset) == "R10" && key(Check::ReattachCaps) == "R80");
    CHECK_COND(key(Check::PpsKeepAlive) == "K10" && key(Check::EprKeepAlive) == "K20");
    // the keep-alive waits file under the level they wait at: the PPS APDO, the EPR fixed PDO
    CHECK_EQ(def(Check::PpsKeepAlive).cols, kColPps);
    CHECK_EQ(def(Check::EprKeepAlive).cols, kColFix);
    CHECK_COND(key(Check::PpsStatus) == "X10" && key(Check::PpsStatusTime) == "X20");
    CHECK_COND(kByKey[0] == Check::PdoOrder && kByKey[kChecks - 1] == Check::PpsStatusTime);
    // P / A / E share their numbers: the same measurement of each kind
    for (std::size_t k = 0; k < kChecks; ++k) {
        const Check c = Check(k);
        if (family(c) == 'A') CHECK_COND(key(eavs_of(c)).substr(1) == key(c).substr(1));
        if (family(c) == 'P' && c != Check::PpsSettle && c != Check::PpsRdySpec) {   // P61: the PPS small step's spec figure only
            bool twin = false;
            for (std::size_t j = 0; j < kChecks; ++j) twin = twin || (family(Check(j)) == 'A' && def(Check(j)).num == def(c).num);
            CHECK_COND(twin);
        }
    }
    // the family predicates are the key's family
    CHECK_COND(caps_check(Check::PdpEpr) && !caps_check(Check::PdoOrder) && !caps_check(Check::AcceptTime));
    CHECK_COND(stable_check(Check::AvsStable) && !stable_check(Check::AvsTrack));
    for (std::size_t i = 1; i < kChecks; ++i) CHECK_COND(key_rank(kByKey[i - 1]) < key_rank(kByKey[i]));
    // the next checks' 5-offsets (P15 .. P65, T60, T70) read and sort between their neighbours
    const auto text = [](char f, unsigned n) { char t[4]; key_text(f, n, t); return std::string(t); };
    CHECK_STR(text('P', 15).c_str(), "P15");
    CHECK_STR(text('T', 70).c_str(), "T70");
    CHECK_COND(key_rank('P', 10) < key_rank('P', 15) && key_rank('P', 15) < key_rank('P', 20) && key_rank('P', 65) < key_rank('P', 70));
    CHECK_COND(key_rank(Check::FallTime) < key_rank('T', 60) && key_rank('T', 70) < key_rank(Check::Accuracy));   // T50 < T60 < T70 < F10
}

void blob_layout() {
    BlobHead h;
    h.state = 3; h.stop = 1; h.n_trans = 2; h.n_pass = 1; h.score = 0x1234; h.elapsed_s = 300;
    h.caps_note = CapsNote::PpsNoAvs; h.opts = kOptFull20;
    std::array<Agg, kChecks> agg{};
    agg[1].add(Kind::Max, {400000, 0, 0, 325000, 4, 1});
    Timers t;
    t.pps_ka_ms = 13500;
    t.stall_ms = 42; t.stall_stage = 5; t.suspect = 7;   // word 7: the K2's own stall and the timings left unjudged for it
    std::array<TransRec, 2> tr{};
    tr[1].from = 4; tr[1].to = 1; tr[1].band_ms = 900;
    std::array<PassRec, 1> pp{};
    pp[0].pos = 5; pp[0].cls = 2; pp[0].steps = 770; pp[0].lo_mv = 3300; pp[0].status = kPsOmf; pp[0].track = 1;
    const BlobReader r(h, agg, t, tr, pp);
    CHECK_EQ(int(r.size()), int(blob_len(2, 1)));
    std::vector<std::uint8_t> b(r.size());
    CHECK_EQ(int(r.read(0, b)), int(b.size()));
    CHECK_EQ(int(b[0]), int('P'));
    CHECK_EQ(int(b[3]), int('3'));
    CHECK_EQ(int(b[7]), 1);
    CHECK_EQ(int(b[8] | b[9] << 8), 0x1234);
    CHECK_EQ(int(b[13]), int(kChecks));
    CHECK_EQ(int(b[14]), int(CapsNote::PpsNoAvs));
    CHECK_EQ(int(b[15]), int(kOptFull20));
    const std::size_t a1 = kBlobHeader + kAggBytes;
    CHECK_EQ(int(b[a1]), int(Verdict::Fail));
    CHECK_EQ(int(b[a1 + 2]), 4);
    CHECK_EQ(int(b[a1 + 4]), 1);
    CHECK_EQ(int(b[a1 + 8] | b[a1 + 9] << 8 | b[a1 + 10] << 16), 400000);
    const std::size_t to = kBlobHeader + kChecks * kAggBytes;
    CHECK_EQ(int(b[to] | b[to + 1] << 8), 13500);
    CHECK_EQ(int(b[to + 28] | b[to + 29] << 8), 42);
    CHECK_EQ(int(b[to + 30]), 5);
    CHECK_EQ(int(b[to + 31]), 7);
    const std::size_t r1 = to + kTimerBytes + kTransBytes;
    CHECK_EQ(int(b[r1]), 4);
    CHECK_EQ(int(b[r1 + 1]), 1);
    CHECK_EQ(int(b[r1 + 10] | b[r1 + 11] << 8), 900);
    const std::size_t p0 = to + kTimerBytes + 2 * kTransBytes;
    CHECK_EQ(int(b[p0]), 5);
    CHECK_EQ(int(b[p0 + 1]), 2);
    CHECK_EQ(int(b[p0 + 2] | b[p0 + 3] << 8), 770);
    CHECK_EQ(int(b[p0 + 4] | b[p0 + 5] << 8), 3300);
    CHECK_EQ(int(b[p0 + 26]), int(kPsOmf));
    CHECK_EQ(int(b[p0 + 27]), 1);   // the fold / track break flag
    CHECK_EQ(int(b.size()), int(p0 + sizeof(PassRec) + kFpBytes));
    // Chunked reads give the same bytes.
    std::array<std::uint8_t, 48> c{};
    CHECK_EQ(int(r.read(48, c)), 48);
    for (std::size_t i = 0; i < 48; ++i) CHECK_EQ(int(c[i]), int(b[48 + i]));
    CHECK_EQ(int(r.read(r.size(), c)), 0);
}

}  // namespace

// The fingerprint tail: the blob's last 4 bytes, after the passes or after the list-change trailer.
void blob_fingerprint_tail() {
    BlobHead h;
    h.fp = 0xA1B2C3D4u;
    std::array<Agg, kChecks> agg{};
    Timers t;
    std::array<TransRec, 2> tr{};
    std::array<PassRec, 1> pp{};
    CapsChange c;
    c.why = ChgWhy::Added;
    for (const CapsChange* chg : {static_cast<const CapsChange*>(nullptr), static_cast<const CapsChange*>(&c)}) {
        const BlobReader r(h, agg, t, tr, pp, chg);
        CHECK_EQ(int(r.size()), int(kBlobHeader + kChecks * kAggBytes + kTimerBytes + 2 * kTransBytes + kPassBytes + (chg ? kChangeBytes : 0) + kFpBytes));
        std::vector<std::uint8_t> b(r.size());
        CHECK_EQ(int(r.read(0, b)), int(b.size()));
        const std::size_t e = b.size();
        CHECK_EQ(int(b[e - 4]), 0xD4);
        CHECK_EQ(int(b[e - 1]), 0xA1);
        if (chg) CHECK_EQ(int(b[e - 4 - kChangeBytes]), int(ChgWhy::Added));
    }
    // the provenance tail after the fingerprint (with and without the list-change trailer)
    std::array<std::uint8_t, kProvBytes> prov{};
    for (std::size_t i = 0; i < prov.size(); ++i) prov[i] = std::uint8_t(0x40 + i);
    h.prov = prov.data();
    for (const CapsChange* chg : {static_cast<const CapsChange*>(nullptr), static_cast<const CapsChange*>(&c)}) {
        const BlobReader r(h, agg, t, tr, pp, chg);
        CHECK_EQ(int(r.size()), int(blob_len(2, 1, chg != nullptr, true)));
        std::vector<std::uint8_t> b(r.size());
        CHECK_EQ(int(r.read(0, b)), int(b.size()));
        const std::size_t e = b.size() - kProvBytes;
        CHECK_EQ(int(b[e - 4]), 0xD4);
        CHECK_EQ(int(b[e - 1]), 0xA1);
        CHECK_EQ(int(b[e]), 0x40);
        CHECK_EQ(int(b[b.size() - 1]), 0x40 + int(kProvBytes) - 1);
        // The run file is written in fs write_chunks pieces (64 B) and read back in remote pieces (48 B): every piece size, every
        // section boundary crossed, gives the whole blob's bytes.
        for (const std::size_t piece : {std::size_t(64), std::size_t(48), std::size_t(7)}) {
            std::vector<std::uint8_t> p(b.size());
            for (std::size_t off = 0; off < p.size();) {
                const std::size_t n = r.read(off, std::span<std::uint8_t>(p).subspan(off, std::min(piece, p.size() - off)));
                CHECK_COND(n > 0);
                if (n == 0) break;
                off += n;
            }
            CHECK_COND(p == b);
        }
        if (chg) CHECK_EQ(int(b[e - 4 - kChangeBytes]), int(ChgWhy::Added));
    }
}


namespace sc = k2::pdspec;
// A re-run is one outcome with the stored run when every check reads the same verdict and its worst lies within the margin.
static std::array<std::uint8_t, sc::kAggBytes> wire_agg(std::uint8_t verdict, std::int32_t worst, std::int32_t lo, std::int32_t hi) {
    std::array<std::uint8_t, sc::kAggBytes> w{};
    w[0] = verdict;
    const auto put = [&](std::size_t at, std::int32_t v) { for (std::size_t i = 0; i < 4; ++i) w[at + i] = std::uint8_t(std::uint32_t(v) >> (8 * i)); };
    put(8, worst); put(12, lo); put(16, hi);
    return w;
}
void same_outcome_margins() {
    using sc::Check;
    const auto pass = std::uint8_t(sc::Verdict::Pass), fail = std::uint8_t(sc::Verdict::Fail);
    // Accept (Max, us): limit 15000 -> margin 1500
    CHECK_COND(sc::same_agg(Check::AcceptTime, wire_agg(pass, 3000, 0, 15000), wire_agg(pass, 4400, 0, 15000)));
    CHECK_COND(!sc::same_agg(Check::AcceptTime, wire_agg(pass, 3000, 0, 15000), wire_agg(pass, 4600, 0, 15000)));
    CHECK_COND(!sc::same_agg(Check::AcceptTime, wire_agg(pass, 3000, 0, 15000), wire_agg(fail, 3000, 0, 15000)));
    // a small limit keeps the unit's floor: Accuracy (Range, mV) +-100 mV -> 50 mV, not 10
    CHECK_EQ(sc::same_margin(Check::Accuracy, 4900, 5100), 50);
    CHECK_COND(sc::same_agg(Check::Accuracy, wire_agg(pass, 5040, 4900, 5100), wire_agg(pass, 5000, 4900, 5100)));
    // an open side: the closed one sets the margin
    CHECK_EQ(sc::same_margin(Check::Overshoot, -sc::kOpenLimit, 2000), 200);
    CHECK_EQ(sc::same_margin(Check::Overshoot, 600, sc::kOpenLimit), 60);
    CHECK_EQ(sc::same_margin(Check::Overshoot, 600, sc::kOpenLimit + 5), 60);
    // a count is exact; an event that never came matches only itself
    CHECK_COND(!sc::same_agg(Check::SourceReset, wire_agg(fail, 1, 0, 0), wire_agg(fail, 2, 0, 0)));
    CHECK_COND(sc::same_agg(Check::Reattach, wire_agg(fail, sc::kNever, 0, 1000), wire_agg(fail, sc::kNever, 0, 1000)));
    CHECK_COND(!sc::same_agg(Check::Reattach, wire_agg(fail, sc::kNever, 0, 1000), wire_agg(fail, 1500, 0, 1000)));
    // the skip reason is part of the outcome
    auto a = wire_agg(std::uint8_t(sc::Verdict::Skip), 0, 0, 0), b = a;
    a[1] = 1; b[1] = 2;
    CHECK_COND(!sc::same_agg(Check::AcceptTime, a, b));
}

// The Baseus 140W run (tests/fixtures/pdspec/psc3_fh22_140w.hex): one outcome with itself; a worst moved past its margin or a verdict
// flipped is another. No check takes its margin from an open or never limit (a margin that wide would match anything).
static std::vector<std::uint8_t> fh22_blob() {
    std::vector<std::uint8_t> b;
    if (std::FILE* f = std::fopen("tests/fixtures/pdspec/psc3_fh22_140w.hex", "r")) {
        char hx[3] = {};
        while (std::fscanf(f, "%2s", hx) == 1) b.push_back(std::uint8_t(std::strtoul(hx, nullptr, 16)));
        std::fclose(f);
    }
    return b;
}
void same_outcome_on_a_real_run() {
    const auto b = fh22_blob();
    CHECK_EQ(b.size(), std::size_t(1626));
    CHECK_EQ(int(b[13]), int(sc::kChecksV48));   // a 1.4.2 run: the stable checks came after it
    const auto agg = [&](const std::vector<std::uint8_t>& v, std::size_t k) { return std::span(v).subspan(sc::kBlobHeader + k * sc::kAggBytes, sc::kAggBytes); };
    const auto i32 = [](std::span<const std::uint8_t> s, std::size_t at) { return std::int32_t(s[at] | s[at + 1] << 8 | s[at + 2] << 16 | std::uint32_t(s[at + 3]) << 24); };
    for (std::size_t k = 0; k < sc::kChecksV48; ++k) {
        const auto a = agg(b, k);
        CHECK_COND(sc::same_agg(sc::Check(k), a, a));
        const std::int32_t m = sc::same_margin(sc::Check(k), i32(a, 12), i32(a, 16));
        if (std::getenv("K2_MARGINS"))
            std::printf("  %-14s v%u n%u worst %d lo %d hi %d margin %d\n", sc::kDefs[k].label, a[0], unsigned(a[4] | a[5] << 8), i32(a, 8), i32(a, 12), i32(a, 16), m);
        CHECK_COND(m < sc::kOpenLimit / 10);   // the largest real one: PS_RDY time 32.5 ms of 325 ms
        auto moved = b;
        const std::int32_t w = i32(a, 8) + m + 1;
        for (std::size_t i = 0; i < 4; ++i) moved[sc::kBlobHeader + k * sc::kAggBytes + 8 + i] = std::uint8_t(std::uint32_t(w) >> (8 * i));
        if (i32(a, 8) != sc::kNever) CHECK_COND(!sc::same_agg(sc::Check(k), agg(moved, k), a));
        auto flipped = b;
        flipped[sc::kBlobHeader + k * sc::kAggBytes] ^= 1;
        CHECK_COND(!sc::same_agg(sc::Check(k), agg(flipped, k), a));
    }
}

// A time over its limit by no more than the wire allowance its limit already carries (kAcceptWireOverheadMs, 2 ms) reads marginal
// (user decision 2026-12-19, the Baseus 140W's 277.6-278.4 ms PS_RDY on a 277.0 ms limit). Judged at the record's 0.1 ms grain.
void marginal_band_edges() {
    const auto one = [](std::initializer_list<std::int32_t> us) {
        Agg a;
        for (const std::int32_t v : us) a.add(Kind::Max, {v, 0, 0, 277000});
        return a;
    };
    CHECK_EQ(int(wire_allowance_us(Check::PpsPsRdy)), 2000);
    for (const Check c : {Check::AcceptTime, Check::PpsPsRdy, Check::AvsPsRdy, Check::EAvsPsRdy, Check::PpsStatusTime})
        CHECK_EQ(int(wire_allowance_us(c)), 2000);
    for (const Check c : {Check::PsRdyTime, Check::PpsRdySpec, Check::HrCaps, Check::ReattachCaps, Check::PpsBand})
        CHECK_EQ(int(wire_allowance_us(c)), 0);
    CHECK_COND(!marginal(Check::PpsPsRdy, one({277000})));          // at the limit: a pass
    CHECK_COND(one({277000}).fails == 0);
    CHECK_COND(marginal(Check::PpsPsRdy, one({277100})));           // the first 0.1 ms over
    CHECK_COND(marginal(Check::PpsPsRdy, one({277040})));           // over in the engine, 277.0 in the record: still marginal, not a fail
    CHECK_COND(marginal(Check::PpsPsRdy, one({279000})));           // limit + allowance
    CHECK_COND(marginal(Check::PpsPsRdy, one({279040})));           // 279.0 in the record
    CHECK_COND(!marginal(Check::PpsPsRdy, one({279060})));          // 279.1 in the record: a fail
    CHECK_COND(!marginal(Check::PpsPsRdy, one({279100})));
    CHECK_COND(!marginal(Check::PpsPsRdy, one({278000, 280000})));  // one marginal, one past the band: the worst decides, a fail
    CHECK_COND(marginal(Check::PpsPsRdy, one({278000, 276000, 278400})));
    CHECK_COND(!marginal(Check::PsRdyTime, one({278000})));         // no allowance in its limit: a fail
    // The record's cell (value and hi in 0.1 ms) reads the same.
    CHECK_COND(marginal_cell(Check::PpsPsRdy, 2780, 2770));
    CHECK_COND(marginal_cell(Check::PpsPsRdy, 2790, 2770));
    CHECK_COND(!marginal_cell(Check::PpsPsRdy, 2791, 2770));
    CHECK_COND(!marginal_cell(Check::PsRdyTime, 3260, 3250));
    // A marginal check reads as a note at weight 1 x the share factor; past the band it is a fail at its weight (2).
    CHECK_COND(verdict(Check::PpsPsRdy, one({278000, 278400})) == Verdict::Unverified);
    CHECK_COND(verdict(Check::PpsPsRdy, one({277000})) == Verdict::Pass);
    CHECK_COND(verdict(Check::PpsPsRdy, one({279100})) == Verdict::Fail);
    CHECK_COND(verdict(Check::PsRdyTime, one({278000})) == Verdict::Fail);
    std::array<Agg, kChecks> agg{};
    agg[std::size_t(Check::PpsPsRdy)] = one({278000, 278400});
    CHECK_EQ(int(score(agg)), 1);
    Agg many = one({278000});
    for (int i = 1; i < 30; ++i) many.add(Kind::Max, {278000, 0, 0, 277000});
    agg[std::size_t(Check::PpsPsRdy)] = many;   // 30 of 30 marginal: x10, not 30 points
    CHECK_EQ(int(score(agg)), 10);
    agg[std::size_t(Check::PpsPsRdy)] = one({278000, 280000});   // a fail: the weight, once (2 of 2 measured, under 20)
    CHECK_EQ(int(score(agg)), 2);
    agg[std::size_t(Check::PpsPsRdy)] = Agg{};
    agg[std::size_t(Check::AcceptTime)].add(Kind::Max, {18000, 0, 0, 17000});   // accept_time weight 1: 1 either way
    CHECK_COND(verdict(Check::AcceptTime, agg[std::size_t(Check::AcceptTime)]) == Verdict::Unverified);
    CHECK_EQ(int(score(agg)), 1);
}

int main() {
    marginal_band_edges();
    blob_fingerprint_tail();
    bracket_counts_in_the_measurements_favour();
    aggregate_keeps_the_worst();
    a_pass_on_its_bracket_is_kept_at_its_limit();
    score_by_the_share_of_fails();
    inferred_limits_are_unverified();
    defs_are_complete();
    keys_are_released();
    blob_layout();
    blob_change_trailer();
    same_outcome_margins();
    same_outcome_on_a_real_run();
    return test_report("test_pdspec_result");
}
