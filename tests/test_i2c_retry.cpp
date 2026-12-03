// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FUSB302 bus one-retry rule (k2/drivers/i2c_retry.hpp) over a scripted transfer: a setup-phase NAK followed by success is
// saved and counted once; two NAKs fail and count in nack_fail; a data-phase NAK is never repeated.
#include <initializer_list>
#include <vector>

#include "k2/drivers/i2c_retry.hpp"
#include "test_util.h"

using namespace k2::i2c;
using retry::Phase;

namespace {
struct Script {
    std::vector<Phase> seq;   // what each attempt ends in
    int attempts = 0, waits = 0;
    Phase next() { return seq[std::size_t(attempts++) < seq.size() ? std::size_t(attempts - 1) : seq.size() - 1]; }
};
bool go(Script& sc, Stats& st, bool retry_on = true) {
    return retry::run(st, retry_on, [&] { return sc.next(); }, [&] { sc.waits++; });
}
}  // namespace

int main() {
    {   // clean transfer: one attempt, nothing counted
        Script sc{{Phase::Ok}}; Stats st;
        CHECK_EQ(go(sc, st), true);
        CHECK_EQ(sc.attempts, 1); CHECK_EQ(sc.waits, 0); CHECK_EQ(int(st.nacks), 0); CHECK_EQ(int(st.nack_fail), 0);
    }
    {   // one setup NAK, then success: operation saved, counted once in nacks, bus-free wait before the retry
        Script sc{{Phase::Setup, Phase::Ok}}; Stats st;
        CHECK_EQ(go(sc, st), true);
        CHECK_EQ(sc.attempts, 2); CHECK_EQ(sc.waits, 1); CHECK_EQ(int(st.nacks), 1); CHECK_EQ(int(st.nack_fail), 0);
    }
    {   // two setup NAKs: lost, one retry only, nack_fail counted
        Script sc{{Phase::Setup, Phase::Setup, Phase::Ok}}; Stats st;
        CHECK_EQ(go(sc, st), false);
        CHECK_EQ(sc.attempts, 2); CHECK_EQ(int(st.nacks), 1); CHECK_EQ(int(st.nack_fail), 1);
    }
    {   // a data-phase NAK is not repeated (a FIFO write would double its bytes)
        Script sc{{Phase::Data, Phase::Ok}}; Stats st;
        CHECK_EQ(go(sc, st), false);
        CHECK_EQ(sc.attempts, 1); CHECK_EQ(sc.waits, 0); CHECK_EQ(int(st.nacks), 1); CHECK_EQ(int(st.nack_fail), 0);
    }
    {   // a bus without retry (INA): one attempt, counted as before
        Script sc{{Phase::Setup, Phase::Ok}}; Stats st;
        CHECK_EQ(go(sc, st, false), false);
        CHECK_EQ(sc.attempts, 1); CHECK_EQ(int(st.nacks), 1); CHECK_EQ(int(st.nack_fail), 0);
    }
    {   // counters saturate
        Script sc{{Phase::Setup, Phase::Setup}}; Stats st; st.nacks = 0xFFFF; st.nack_fail = 0xFFFF;
        go(sc, st);
        CHECK_EQ(int(st.nacks), 0xFFFF); CHECK_EQ(int(st.nack_fail), 0xFFFF);
    }
    {   // NackGuard: threshold, reset on ok(), cooldown rate-limit, and 32-bit wrap
        retry::NackGuard g;
        for (int i = 0; i < retry::NackGuard::kThreshold - 1; i++) CHECK_EQ(g.fail(100 + std::uint32_t(i)), false);
        g.ok();   // a single success resets the streak
        for (int i = 0; i < retry::NackGuard::kThreshold - 1; i++) CHECK_EQ(g.fail(110 + std::uint32_t(i)), false);
        CHECK_EQ(g.fail(115), true);   // threshold reached -> first recovery fires
        // Inside the cooldown window (< 100 ms), even a full burst of NACKs does not re-trigger
        for (int i = 1; i < int(retry::NackGuard::kCooldownMs); i++) CHECK_EQ(g.fail(115 + std::uint32_t(i)), false);
        CHECK_EQ(g.fail(115 + retry::NackGuard::kCooldownMs), true);   // cooldown elapsed -> recovers again
        // A success during cooldown clears the streak: one fail after cooldown is not enough
        for (int i = 0; i < retry::NackGuard::kThreshold; i++) CHECK_EQ(g.fail(220 + std::uint32_t(i)), false);
        g.ok();
        CHECK_EQ(g.fail(400), false);
        // 32-bit millis wrap-around across 0xFFFFFFFF -> 0 respects cooldown
        g.reset();
        const std::uint32_t t0 = 0xFFFFFFD0u;
        for (int i = 0; i < retry::NackGuard::kThreshold - 1; i++) CHECK_EQ(g.fail(t0), false);
        CHECK_EQ(g.fail(t0), true);
        for (int i = 0; i < retry::NackGuard::kThreshold; i++) CHECK_EQ(g.fail(t0 + 50u), false);
        CHECK_EQ(g.fail(t0 + retry::NackGuard::kCooldownMs), true);
    }
    {   // NackGuard: the way back to the fast timing after a step-down, at most kMaxRestores times
        retry::NackGuard g;
        for (int i = 0; i < 3 * retry::NackGuard::kCleanOks; i++) CHECK_EQ(g.ok(), false);   // never stepped down: nothing to restore
        for (int r = 0; r < retry::NackGuard::kMaxRestores; r++) {
            g.stepped_down();
            for (int i = 0; i < retry::NackGuard::kCleanOks - 1; i++) CHECK_EQ(g.ok(), false);
            CHECK_EQ(g.fail(1000), false);                                                    // one NACK starts the clean run over
            for (int i = 0; i < retry::NackGuard::kCleanOks - 1; i++) CHECK_EQ(g.ok(), false);
            CHECK_EQ(g.ok(), true);
            CHECK_EQ(g.ok(), false);                                                          // once
        }
        g.stepped_down();                                                                     // the fast timing failed again: slow for good
        for (int i = 0; i < 3 * retry::NackGuard::kCleanOks; i++) CHECK_EQ(g.ok(), false);
    }
    return test_report("test_i2c_retry");
}
