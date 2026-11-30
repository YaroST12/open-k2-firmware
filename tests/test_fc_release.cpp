// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The measured FC release monitor (k2/ui/ui_fc_release.hpp): the 5 V return after a legacy trigger, and its exits when the
// source is gone (VBUS dark), so a stuck release never keeps the ports busy (no START, no pd attach, so no Rd) for good.
#include "k2/ui/ui_fc_release.hpp"
#include "test_util.h"

using namespace k2;
using State = trig::Release::State;

namespace {

// Polls every ms from 'from' to 'to' (exclusive) at a fixed VBUS; returns the next time.
std::uint32_t run(trig::Release& r, std::uint32_t from, std::uint32_t to, int mv, bool idle = true) {
    for (std::uint32_t t = from; t < to; t++) r.poll(t, mv, idle);
    return to;
}

}  // namespace

int main() {
    {   // the normal job: 12 V back to 5 V, verified after 500 ms of stable vSafe5
        trig::Release r;
        r.start(0);
        CHECK_EQ(r.busy(), true);
        run(r, 0, 300, 12000);
        run(r, 300, 799, 5000);
        CHECK_EQ(int(r.state()), int(State::Releasing));
        run(r, 799, 801, 5000);
        CHECK_EQ(int(r.state()), int(State::Safe));
        CHECK_EQ(r.busy(), false);
    }
    {   // HW 2026-11-30: fc reset with no source (VBUS 0): the release ends once VBUS stays dark, never Unsafe for good
        trig::Release r;
        r.start(0);
        run(r, 0, trig::Release::kDarkMs - 1, 0);
        CHECK_EQ(r.busy(), true);
        run(r, trig::Release::kDarkMs - 1, 20000, 0);
        CHECK_EQ(int(r.state()), int(State::Idle));
        CHECK_EQ(int(r.end()), int(trig::Release::End::NoSource));
        CHECK_EQ(r.busy(), false);
    }
    {   // Unsafe (VBUS stuck high), then the charger is unplugged: VBUS dark ends it
        trig::Release r;
        r.start(0);
        run(r, 0, 9000, 12000);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
        run(r, 9000, 30000, 12000);
        CHECK_EQ(int(r.state()), int(State::Unsafe));   // high VBUS never times out
        run(r, 30000, 30000 + trig::Release::kDarkMs + 1, 0);
        CHECK_EQ(int(r.state()), int(State::Idle));
    }
    {   // a dip shorter than the dark window (a source's own reset: vSafe0 then back on) is no exit: it verifies 5 V
        trig::Release r;
        r.start(0);
        run(r, 0, 200, 9000);
        run(r, 200, 1500, 300);
        run(r, 1500, 2100, 5000);
        CHECK_EQ(int(r.state()), int(State::Safe));
    }
    {   // a rising VBUS above vSafe0 is not dark (hardware: 653 -> 3270 -> 5085 mV over seconds)
        trig::Release r;
        r.start(0);
        run(r, 0, 9000, 3270);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
    }
    {   // no power monitor (-1) is unknown, not dark: Unsafe at 8 s, then ended (timeout) after 15 s with no reading
        trig::Release r;
        r.start(0);
        run(r, 0, 9000, -1);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
        run(r, 9000, trig::Release::kBlindMs - 1, -1);
        CHECK_EQ(r.busy(), true);
        run(r, trig::Release::kBlindMs - 1, trig::Release::kBlindMs + 1, -1);
        CHECK_EQ(int(r.state()), int(State::Idle));
        CHECK_EQ(int(r.end()), int(trig::Release::End::Timeout));
    }
    {   // the monitor drops out late in an Unsafe release: the 15 s count from the first -1, not from start
        trig::Release r;
        r.start(0);
        run(r, 0, 20000, 12000);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
        run(r, 20000, 20000 + trig::Release::kBlindMs - 1, -1);
        CHECK_EQ(r.busy(), true);
        run(r, 20000 + trig::Release::kBlindMs - 1, 20000 + trig::Release::kBlindMs + 1, -1);
        CHECK_EQ(int(r.end()), int(trig::Release::End::Timeout));
        CHECK_EQ(r.busy(), false);
    }
    {   // a reading in between starts the blind count over; dark (0 mV) is its own, shorter exit
        trig::Release r;
        r.start(0);
        run(r, 0, 10000, -1);
        run(r, 10000, 10100, 12000);
        run(r, 10100, 10100 + trig::Release::kBlindMs - 1, -1);
        CHECK_EQ(r.busy(), true);
        run(r, 25099, 25099 + trig::Release::kDarkMs + 1, 0);
        CHECK_EQ(int(r.end()), int(trig::Release::End::NoSource));
    }
    {   // a polling gap breaks the dark streak (as it does the stable streak)
        trig::Release r;
        r.start(0);
        run(r, 0, 1500, 0);
        r.poll(1900, 0, true);   // 400 ms gap: the streak starts over here
        run(r, 1901, 1900 + trig::Release::kDarkMs - 1, 0);
        CHECK_EQ(r.busy(), true);
        run(r, 1900 + trig::Release::kDarkMs - 1, 1900 + trig::Release::kDarkMs + 1, 0);
        CHECK_EQ(r.busy(), false);
    }
    {   // a repeated start (cancel) never postpones the deadline
        trig::Release r;
        r.start(0);
        run(r, 0, 7000, 12000);
        r.start(7000);
        run(r, 7000, 8001, 12000);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
    }
    {   // reset (an explicit fc reset): Unsafe ends at once whatever VBUS reads; Releasing keeps its deadline
        trig::Release r;
        r.start(0);
        run(r, 0, 8001, 12000);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
        r.reset(8001);
        CHECK_EQ(int(r.state()), int(State::Idle));
        CHECK_EQ(int(r.end()), int(trig::Release::End::Reset));
        run(r, 8001, 30000, 12000);
        CHECK_EQ(int(r.state()), int(State::Idle));   // nothing restarts it
        trig::Release q;
        q.start(0);
        run(q, 0, 7000, 12000);
        q.reset(7000);
        run(q, 7000, 8001, 12000);
        CHECK_EQ(int(q.state()), int(State::Unsafe));
        trig::Release i;
        i.reset(100);   // idle: a plain start
        CHECK_EQ(int(i.state()), int(State::Releasing));
    }
    {   // engines still busy at 5 V: not verified, and 5 V is not dark either
        trig::Release r;
        r.start(0);
        run(r, 0, 9000, 5000, false);
        CHECK_EQ(int(r.state()), int(State::Unsafe));
        run(r, 9000, 9600, 5000, true);
        CHECK_EQ(int(r.state()), int(State::Safe));
    }
    return test_report("test_fc_release");
}
