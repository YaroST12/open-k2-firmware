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
    return test_report("test_i2c_retry");
}
