// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the device twin's one-line texts (k2/twin/present.hpp): the outcome in the Home protocol-row style,
// the limiter note, the live verdict line. The screen and the shell print exactly these strings.
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "k2/twin/present.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::twin;

namespace {

// The texts are terminated, so the buffer itself is the string; the static buffer outlives the check macro.
const char* sum(const Outcome& o) {
    static std::array<char, 24> b;
    present::summary(o, b);
    return b.data();
}

Outcome pps(std::uint16_t mv, std::uint16_t ma, std::uint32_t want_w, Limiter l) {
    Outcome o;
    o.kind = Kind::Pps;
    o.pos = 6;
    o.mv = mv;
    o.ma = ma;
    o.mw = std::uint32_t(mv) * ma / 1000u;
    o.want_mw = want_w * 1000u;
    o.limiter = l;
    return o;
}

void test_summary() {
    // A predicted PPS contract is a range: "up to" the top of what the two overlap on, never an operating point (the device
    // picks its own voltage inside it). Whether the device wants more does not change the words; the note says why.
    CHECK_STR(sum(pps(9000, 3000, 27, Limiter::None)), "PPS up to 27W");
    CHECK_STR(sum(pps(11000, 3000, 33, Limiter::Device)), "PPS up to 33W");
    CHECK_STR(sum(pps(5000, 3000, 33, Limiter::Charger)), "PPS up to 15W");
    CHECK_STR(sum(pps(11000, 3000, 55, Limiter::Charger)), "PPS up to 33W");
    // A Request the K2 saw on the wire and the charger can repeat is a fact, not a range: the old words.
    Outcome seen = pps(9000, 3000, 27, Limiter::None);
    seen.observed = true;
    CHECK_STR(sum(seen), "27W PPS");
    Outcome seen_short = pps(5000, 3000, 33, Limiter::Charger);
    seen_short.observed = true;
    CHECK_STR(sum(seen_short), "15W of 33W");
    Outcome f;
    f.kind = Kind::Fixed;
    f.pos = 3;
    f.mv = 12000;
    f.ma = 3000;
    f.mw = 36000;
    f.want_mw = 55000;
    f.limiter = Limiter::Cable;
    CHECK_STR(sum(f), "36W of 55W");
    f.want_mw = 36000;
    f.limiter = Limiter::None;
    CHECK_STR(sum(f), "36W 12V");
    Outcome v;
    v.kind = Kind::FiveV;
    v.mv = 5000;
    v.ma = 3000;
    v.mw = 15000;
    v.want_mw = 15000;
    CHECK_STR(sum(v), "5V only");
    CHECK_STR(sum(Outcome{}), "no contract");
}

void test_summary_avs_epr() {
    auto lvl = [](Kind k, std::uint16_t mv, std::uint16_t ma, std::uint32_t want_w, bool seen) {
        Outcome o;
        o.kind = k;
        o.pos = 8;
        o.mv = mv;
        o.ma = ma;
        o.mw = std::uint32_t(mv) * ma / 1000u;
        o.want_mw = want_w * 1000u;
        o.observed = seen;
        return o;
    };
    CHECK_STR(sum(lvl(Kind::Avs, 20000, 2250, 45, false)), "AVS up to 45W");
    CHECK_STR(sum(lvl(Kind::EprAvs, 36000, 3888, 140, false)), "EPR AVS up to 140W");
    CHECK_STR(sum(lvl(Kind::Avs, 15000, 2000, 30, true)), "30W AVS");
    CHECK_STR(sum(lvl(Kind::EprAvs, 36000, 3888, 140, true)), "140W EPR AVS");
    CHECK_STR(sum(lvl(Kind::EprFixed, 28000, 5000, 140, false)), "140W EPR 28V");
    CHECK_STR(sum(lvl(Kind::EprFixed, 28000, 3000, 140, false)), "84W of 140W");
    std::array<char, 24> b{};
    const Outcome a = lvl(Kind::EprAvs, 30000, 3000, 140, false);
    CHECK_COND(present::summary(a, b) <= 18);   // the widest word: "EPR AVS up to 140W"
    present::proof(live::Verdict::Granted, 30012, a, b);
    CHECK_STR(b.data(), "EPR AVS ok 30.0V");
    present::proof(live::Verdict::Granted, 28012, lvl(Kind::EprFixed, 28000, 5000, 140, false), b);
    CHECK_STR(b.data(), "140W EPR 28V ok 28.0V");
    CHECK_STR(present::avs_late_text(false), "AVS listed after PPS: the device may not use it");
    CHECK_STR(present::avs_late_text(true), "AVS after PPS: may be unused");
}

void test_summary_fits() {
    // The widest outcome: three digits of watts on both sides.
    Outcome o = pps(21000, 5000, 240, Limiter::Charger);
    o.mw = 105000;
    o.want_mw = 240000;
    o.observed = true;   // a Request the K2 saw keeps the shortfall words
    std::array<char, 24> b{};
    int n = present::summary(o, b);
    CHECK_STR(b.data(), "105W of 240W");
    CHECK_COND(n <= 14);
    o.observed = false;   // the predicted range is the longest text: "PPS up to 105W"
    n = present::summary(o, b);
    CHECK_STR(b.data(), "PPS up to 105W");
    CHECK_COND(n <= 14);
    // A buffer that is too small is cut, never overrun, and stays terminated.
    std::array<char, 6> s{};
    const int m = present::summary(o, s);
    CHECK_COND(m < 6);
    CHECK_EQ(s[std::size_t(m)], '\0');
}

void test_note() {
    CHECK_STR(present::note(Limiter::None), "full");
    CHECK_STR(present::note(Limiter::Cable), "limited by the cable");
    CHECK_STR(present::note(Limiter::Charger), "limited by this charger");
    CHECK_STR(present::note(Limiter::Device), "the device takes no more");
}

void test_verdict_line() {
    using live::Verdict;
    std::array<char, 24> b{};
    Outcome o = pps(9000, 3000, 27, Limiter::None);
    present::proof(Verdict::Granted, 9012, o, b);
    CHECK_STR(b.data(), "PPS ok 9.0V");   // a range was predicted: the proof states the voltage it measured, not a watt figure
    o.observed = true;
    present::proof(Verdict::Granted, 9012, o, b);
    CHECK_STR(b.data(), "27W PPS ok 9.0V");
    o.observed = false;
    present::proof(Verdict::Refused, 0, o, b);
    CHECK_STR(b.data(), "refused");
    present::proof(Verdict::OutOfBand, 7400, o, b);
    CHECK_STR(b.data(), "out of band 7.4V");
    present::proof(Verdict::None, 0, o, b);
    CHECK_STR(b.data(), "not run");
}

// The Device twins page's footer states a fact in at most 27 cells; the count of "full" twins excludes a shortfall and a
// capability mismatch, and counts a device limit as full (the charger gave all it needs).
void test_is_full() {
    CHECK_EQ(present::is_full(pps(11000, 3000, 33, Limiter::None)), true);
    CHECK_EQ(present::is_full(pps(11000, 3000, 33, Limiter::Device)), true);
    CHECK_EQ(present::is_full(pps(5000, 3000, 33, Limiter::Charger)), false);
    CHECK_EQ(present::is_full(pps(5000, 3000, 33, Limiter::Cable)), false);
    Outcome mm = pps(5000, 3000, 15, Limiter::Device);
    mm.mismatch = true;
    CHECK_EQ(present::is_full(mm), false);
    CHECK_EQ(present::is_full(Outcome{}), false);
}

// Real predict() outputs, one rule for the list marker and the detail page (user walk 2026-12-05: a 5V 3A device on a 65 W charger
// was amber in the Sink library list while its detail page named the device as the limit).
void test_rating() {
    const auto fx = [](unsigned mv, unsigned ma) { return std::uint32_t((mv / 50u) << 10 | ma / 10u); };
    const auto caps_of = [](std::initializer_list<std::uint32_t> words) {
        pd::SourceCaps c;
        c.valid = true;
        c.spec_rev = 2;
        for (std::uint32_t w : words) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
        return c;
    };
    const auto twin_of = [](std::initializer_list<std::uint32_t> sink) {
        Twin t;
        for (std::uint32_t w : sink) t.pdos[t.num_pdos++] = w;
        return t;
    };
    const pd::SourceCaps c65 = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3250)});
    const Outcome o15 = predict(twin_of({fx(5000, 3000)}), c65, {});   // asks 15 W (5V 3A)
    CHECK_EQ(int(o15.kind), int(Kind::FiveV));
    CHECK_EQ(int(o15.limiter), int(Limiter::Device));
    CHECK_EQ(int(present::rating(o15)), int(Grade::Full));
    CHECK_EQ(int(present::rating(o15)), int(grade(o15, o15.want_mw)));   // the detail page's numbers agree
    // A device that needs more than 5 V (higher capability) on a 5 V-only charger: capability mismatch, red.
    const Outcome mm = predict(twin_of({fx(5000, 3000) | 1u << 28, fx(9000, 3000)}), caps_of({fx(5000, 3000)}), {});
    CHECK_EQ(int(present::rating(mm)), int(Grade::Poor));
    // The real 5 V 3 A word (0x3601912C: dual-role, Higher Capability) on that charger: all 15 W, the device the limit: green.
    const Outcome hc = predict(twin_of({0x3601912Cu}), c65, {});
    CHECK_EQ(hc.mismatch, true);
    CHECK_EQ(int(hc.limiter), int(Limiter::Device));
    CHECK_EQ(int(present::rating(hc)), int(Grade::Full));
    // 36 W of a 55 W wish: amber; 15 W of 55 W: red; no contract: red.
    CHECK_EQ(int(present::rating(pps(12000, 3000, 55, Limiter::Charger))), int(Grade::Partial));
    CHECK_EQ(int(present::rating(pps(5000, 3000, 55, Limiter::Charger))), int(Grade::Poor));
    CHECK_EQ(int(present::rating(Outcome{})), int(Grade::Poor));
    CHECK_EQ(int(present::rating(pps(11000, 3000, 33, Limiter::Device))), int(Grade::Full));
}

void test_footer() {
    std::array<char, 28> b{};
    present::footer(0, 0, true, b);
    CHECK_STR(b.data(), "No twin yet. Learn one");
    present::footer(3, 0, false, b);
    CHECK_STR(b.data(), "No charger. No predictions");
    present::footer(5, 3, true, b);
    CHECK_STR(b.data(), "3 of 5 full on charger");
    present::footer(1, 1, true, b);
    CHECK_STR(b.data(), "1 of 1 full on charger");
    // The widest (12 of 12) and every other pair stay within the 27-cell footer.
    int worst = 0;
    for (unsigned n = 0; n <= 12; n++)
        for (unsigned k = 0; k <= n; k++)
            for (int caps = 0; caps < 2; caps++) {
                const int len = present::footer(n, k, caps != 0, b);
                if (len > worst) worst = len;
                CHECK_EQ(int(std::string_view(b.data()).size()), len);
            }
    CHECK_EQ(worst <= 27, true);
}

}  // namespace

int main() {
    test_summary();
    test_summary_fits();
    test_summary_avs_epr();
    test_note();
    test_verdict_line();
    test_is_full();
    test_rating();
    test_footer();
    return test_report("test_twin_present");
}
