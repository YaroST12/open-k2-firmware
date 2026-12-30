// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// pd::PowerCut: when a charger's power falls within an attach, what counts as one, and the reason it gives.
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/power_cut.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {
struct Rig {
    PowerCut p;
    SourceCaps caps;
    SourceReadout asked;
    std::uint8_t status_rx = 0;
    std::uint32_t now = 100000, gen = 7, key = 0;
    bool busy = false, ours = false;
    int logs = 0, tells = 0;

    void run(std::uint32_t ms) {
        for (std::uint32_t t = 0; t < ms; t += 20) {
            now += 20;
            const unsigned e = p.step({now, gen, key, busy, ours, caps, status_rx, asked});
            logs += (e & PowerCut::kLog) != 0;
            tells += (e & PowerCut::kTell) != 0;
        }
    }
    // 5 V 3 A and one 20 V level of `w` watts, then the programmable ranges
    void list(unsigned w, unsigned ranges = 1) {
        caps = {};
        caps.valid = true;
        caps.pdos[0] = {PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        caps.pdos[1] = {PdoType::Fixed, 20000, 20000, std::uint16_t(w * 50), 0, w * 1000};
        for (unsigned i = 0; i < ranges; i++) caps.pdos[2 + i] = {PdoType::Pps, 5000, 21000, std::uint16_t(5000 - 1000 * i), 0, 0};
        caps.num_pdos = std::uint8_t(2 + ranges);
    }
    void info(unsigned present, unsigned max) {
        const std::uint8_t d[8] = {std::uint8_t(present), std::uint8_t(present), std::uint8_t(max), 0, 30, 0, 0, 0x40};
        asked.keep(make_header(kDataSourceInfo, 2, 2) | 0x100, d);
    }
    void stat(unsigned power, unsigned temp = 1) {
        const std::uint8_t d[9] = {7, 0x80, 0, 2, 0, 0, std::uint8_t(temp << 1), std::uint8_t(power), 0};
        asked.keep(make_header(kExtStatus, 3, 2, true) | 0x100, d);
        status_rx++;
    }
    void alert(unsigned bits) { asked.alert = std::uint8_t(bits); asked.alerts++; }
};

void a_smaller_list_is_a_cut_told_once() {
    Rig r;
    r.list(65);
    r.run(10000);
    CHECK_EQ(r.logs, 0);
    CHECK_EQ(r.p.watts(), 0u);
    r.list(45);
    r.run(700);
    CHECK_EQ(r.tells, 0);   // not settled
    r.run(300);
    CHECK_EQ(r.tells, 1);
    CHECK_EQ(r.p.watts(), 45u);
    CHECK_EQ(r.p.max_w(), 65u);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
    r.list(65);   // back: logged, not told
    r.run(2000);
    CHECK_EQ(r.p.watts(), 0u);
    CHECK_EQ(r.logs, 2);
    r.list(45);   // the same level again: logged only
    r.run(2000);
    CHECK_EQ(r.tells, 1);
    CHECK_EQ(r.logs, 3);
    r.list(30);   // deeper: told
    r.run(2000);
    CHECK_EQ(r.tells, 2);
    CHECK_EQ(r.p.watts(), 30u);
}

void a_dip_is_no_cut() {
    Rig r;
    r.list(65); r.run(5000);
    r.list(45); r.run(400);
    r.list(65); r.run(5000);
    CHECK_EQ(r.logs, 0);
    r.caps = {}; r.run(3000);   // no list for a moment
    r.list(65); r.run(3000);
    CHECK_EQ(r.logs, 0);
}

void what_the_k2_caused_is_no_cut() {
    {   // a vendor exchange: the ranges change (the fixed levels stay), or the whole list does
        Rig r;
        r.list(65, 3); r.run(5000);
        r.ours = true; r.run(300); r.ours = false;
        r.list(65, 1); r.run(200);
        r.list(60, 1); r.run(10000);
        CHECK_EQ(r.logs, 0);
        r.list(45, 1); r.run(2000);
        CHECK_EQ(r.tells, 1);
        CHECK_EQ(r.p.max_w(), 60u);
    }
    {   // ranges alone, at any time
        Rig r;
        r.list(65, 3); r.run(5000);
        r.list(65, 0); r.run(5000);
        CHECK_EQ(r.logs, 0);
    }
    {   // another spoof, or an EPR list replaced by the SPR one
        Rig r;
        r.list(100); r.run(5000);
        r.key++; r.run(500);
        r.list(60); r.run(8000);
        CHECK_EQ(r.logs, 0);
    }
    {   // a test runs, its end, and what it leaves
        Rig r;
        r.list(100); r.run(5000);
        r.busy = true; r.list(60); r.run(5000);
        r.busy = false; r.run(500);
        r.list(45); r.run(8000);
        CHECK_EQ(r.logs, 0);
    }
    {   // a shared port announced again after a re-attach
        Rig r;
        r.list(65); r.run(5000);
        r.gen++; r.list(45); r.run(8000);
        CHECK_EQ(r.logs, 0);
        CHECK_EQ(r.p.watts(), 0u);
    }
    {   // the first seconds of an attach
        Rig r;
        r.list(65); r.run(1000);
        r.list(45); r.run(8000);
        CHECK_EQ(r.logs, 0);
    }
}

void source_info_tells_the_watts() {
    Rig r;
    r.list(65); r.run(1000);
    r.info(45, 65); r.stat(0x20); r.run(5000);   // already low at the attach: shown, not told
    CHECK_EQ(r.logs, 0);
    CHECK_EQ(r.p.watts(), 45u);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::Hot));
    CHECK_EQ(r.p.cut(), false);

    Rig q;
    q.list(65); q.info(65, 65); q.run(5000);
    CHECK_EQ(q.p.watts(), 0u);
    q.info(45, 65); q.run(2000);
    CHECK_EQ(q.tells, 1);
    q.list(45); q.run(2000);    // the list follows: the same cut
    CHECK_EQ(q.tells, 1);
    CHECK_EQ(q.logs, 1);
    q.list(65); q.run(2000);    // and is back; the older Source_Info no longer counts
    CHECK_EQ(q.p.watts(), 0u);
    CHECK_EQ(q.logs, 2);
    Rig y;   // low at the attach, then full by the list alone
    y.list(45); y.info(45, 65); y.stat(0x20); y.run(8000);
    CHECK_EQ(y.p.watts(), 45u);
    y.list(65); y.run(2000);
    CHECK_EQ(y.p.watts(), 0u);
    CHECK_EQ(int(y.p.why()), int(LimitWhy::None));
    CHECK_EQ(y.logs, 0);
    Rig z;   // present power 0 = not told
    z.list(65); z.info(0, 65); z.run(5000);
    CHECK_EQ(z.p.watts(), 0u);
}

void the_reason() {
    {   // an over-temperature Alert, then the list
        Rig r;
        r.list(65); r.run(5000);
        r.alert(0x08); r.run(500);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
        r.list(45); r.run(1000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Hot));
        r.list(65); r.run(2000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
        r.list(45); r.run(1000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));   // the old Alert explains nothing new
    }
    {   // Status behind an Alert; the limit goes with the power's return although Status is not read again
        Rig r;
        r.list(65); r.stat(0); r.run(5000);
        r.stat(0x04); r.list(45); r.run(1000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Shared));
        r.list(65); r.run(5000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
        CHECK_EQ(r.p.cut(), false);
        CHECK_EQ(r.logs, 2);
    }
    {   // the cable limits the port from the start: shown, never told, and no reason for a cut
        Rig r;
        r.list(27); r.run(1000);   // the list of the first moments grows: Status still holds
        r.list(60); r.stat(0x02); r.run(8000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Cable));
        CHECK_EQ(r.logs, 0);
        r.list(45); r.run(2000);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
    }
    {   // Status alone: a cut without watts; a warm charger that gives its full power is none
        Rig r;
        r.list(65); r.stat(0, 1); r.run(5000);
        r.stat(0, 2); r.run(5000);
        CHECK_EQ(r.logs, 0);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
        r.stat(0x08); r.run(5000);
        CHECK_EQ(r.tells, 1);
        CHECK_EQ(r.p.watts(), 0u);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Input));
        r.stat(0); r.run(5000);
        CHECK_EQ(r.logs, 2);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
    }
}

// A laptop charges through the K2, which only listens: the first Status of the attach is the one the laptop asks for because of the cut.
void a_passive_k2_hears_the_cut() {
    static constexpr std::uint32_t kGap[] = {60, 300, 700, 1500, 3000};
    for (const std::uint32_t a : kGap)
        for (const std::uint32_t b : kGap)
            for (const unsigned bits : {0x20u, 0x04u}) {   // Alert, Status, smaller list
                Rig r;
                r.list(65); r.run(600000);
                r.alert(bits == 0x20 ? 0x08 : 0x02); r.run(a);
                r.stat(bits, bits == 0x20 ? 2 : 1); r.run(b);
                r.list(45); r.run(5000);
                CHECK_EQ(r.tells, 1);
                CHECK_EQ(r.logs, 1);
                CHECK_EQ(r.p.watts(), 45u);
                CHECK_EQ(r.p.max_w(), 65u);
                CHECK_EQ(int(r.p.why()), int(bits == 0x20 ? LimitWhy::Hot : LimitWhy::Shared));
            }
    for (const std::uint32_t a : kGap) {   // the list first, Status behind it
        Rig r;
        r.list(65); r.run(600000);
        r.list(45); r.run(a);
        r.stat(0x04); r.run(5000);
        CHECK_EQ(r.tells, 1);
        CHECK_EQ(r.logs, 1);
        CHECK_EQ(r.p.watts(), 45u);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Shared));
    }
    {   // a cut on the screen, its first Status, a deeper list right behind
        Rig r;
        r.list(65); r.run(10000);
        r.list(45); r.run(5000);
        r.stat(0x20); r.run(200);
        r.list(30); r.run(5000);
        CHECK_EQ(r.tells, 2);
        CHECK_EQ(r.logs, 2);
        CHECK_EQ(r.p.max_w(), 65u);
        CHECK_EQ(int(r.p.why()), int(LimitWhy::Hot));
    }
    {   // the first Source_Info does not hide it either
        Rig r;
        r.list(65); r.run(10000);
        r.info(45, 65); r.run(200);
        r.list(45); r.run(5000);
        CHECK_EQ(r.tells, 1);
        CHECK_EQ(r.p.watts(), 45u);
    }
}

// 65 to 45 to 30 W and back in steps: no "back" line in between, and the reason stays.
void a_cut_in_steps() {
    Rig r;
    r.list(65); r.run(10000);
    r.alert(0x08); r.run(100);
    r.list(45); r.run(60000);
    CHECK_EQ(r.logs, 1);
    r.list(30); r.run(400);
    CHECK_EQ(r.logs, 1);
    CHECK_EQ(r.p.watts(), 45u);   // not settled
    r.run(1000);
    CHECK_EQ(r.logs, 2);
    CHECK_EQ(r.tells, 2);
    CHECK_EQ(r.p.watts(), 30u);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::Hot));
    r.list(5); r.run(300); r.list(30); r.run(3000);   // a dip under it
    CHECK_EQ(r.logs, 2);
    r.stat(0x20, 0); r.run(1000);
    r.list(45); r.run(5000);      // partly back: still limited
    CHECK_EQ(r.logs, 3);
    CHECK_EQ(r.tells, 2);
    CHECK_EQ(r.p.watts(), 45u);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::Hot));
    r.list(65); r.run(5000);
    CHECK_EQ(r.logs, 4);
    CHECK_EQ(r.p.cut(), false);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
}

// The second device comes, leaves and comes back: a Status with the same bytes is news.
void the_same_status_again() {
    Rig r;
    r.list(65); r.run(10000);
    r.stat(0x04); r.run(300); r.list(45); r.run(5000);
    r.list(65); r.run(20000);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::None));
    CHECK_EQ(r.logs, 2);
    r.stat(0x04); r.run(300); r.list(45); r.run(5000);
    CHECK_EQ(int(r.p.why()), int(LimitWhy::Shared));
    CHECK_EQ(r.logs, 3);
    CHECK_EQ(r.tells, 1);
}

void half_an_epr_list_is_no_cut() {
    Rig r;
    r.list(140); r.caps.epr = true; r.run(10000);
    r.list(100); r.caps.epr = true; r.caps.epr_partial = true; r.run(10000);   // its second chunk was missed
    CHECK_EQ(r.logs, 0);
    CHECK_EQ(r.p.watts(), 0u);
    r.list(100); r.caps.epr = true; r.run(2000);
    CHECK_EQ(r.tells, 1);
}
}  // namespace

int main() {
    a_passive_k2_hears_the_cut();
    a_cut_in_steps();
    the_same_status_again();
    half_an_epr_list_is_no_cut();
    a_smaller_list_is_a_cut_told_once();
    a_dip_is_no_cut();
    what_the_k2_caused_is_no_cut();
    source_info_tells_the_watts();
    the_reason();
    return test_report("test_power_cut");
}
