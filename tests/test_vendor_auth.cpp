// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the vendor question (k2/pd/vendor_auth.hpp): the Motorola and Richtek chains, their pacing and every way they end.
#include <array>
#include <vector>

#include "k2/pd/pd_survey.hpp"
#include "k2/pd/vendor_auth.hpp"
#include "test_util.h"

using namespace k2::pd;
using vauth::Chain;
using vauth::End;
using vauth::Kind;
using Words = std::vector<std::uint32_t>;

namespace {

struct Rig {
    Chain c;
    std::uint32_t now = 1000;
    Rig(Kind k, std::uint8_t rev, bool login) { c.start(k, rev, now, login); }
    // The next message, asked for the moment it is due; empty = the closing Get_Source_Cap.
    Words next() {
        while (!c.due(now) && c.running() && !c.awaiting()) now++;
        AppleVdm m;
        if (!c.next(m, now)) return {};
        CHECK_EQ(c.awaiting(), true);
        CHECK_EQ(c.due(now + 100), false);   // one at a time
        return Words(m.w.begin(), m.w.begin() + m.n);
    }
    void rx(const Words& w) { now += 5; c.on_vdm(w, now); }
};

const Words kRating = {moto::kCapAck, moto::kMotoMagic, 0x30363841u};
Words digest_answer() {
    std::uint32_t d[4];
    moto::auth_digest(moto::kChallenge, d);
    return {moto::kAuthAck, d[0], d[1], d[2], d[3]};
}

void test_motorola() {
    Rig r(Kind::Moto, 2, true);
    CHECK_EQ(r.next() == Words{moto::kCapReq}, true);
    r.rx(kRating);
    CHECK_EQ(r.c.due(r.now), false);                         // paced
    CHECK_EQ(r.c.due(r.now + vauth::kStepGapMs), true);
    CHECK_EQ(r.next() == (Words{moto::kAuthReq, 0x61, 0x62, 0x63, 0x64}), true);
    r.rx(digest_answer());
    CHECK_EQ(r.next() == Words{moto::kVerifyReq}, true);
    r.rx({moto::kVerifyAck, 1});
    CHECK_EQ(r.next().empty(), true);
    CHECK_EQ(int(r.c.result()), int(End::Unlocked));
    CHECK_EQ(r.c.running(), false);
}

void test_motorola_without_a_key() {
    Rig r(Kind::Moto, 2, false);
    (void)r.next();
    r.rx(kRating);
    CHECK_EQ(int(r.c.result()), int(End::ReadOnly));   // the rating and nothing more
    CHECK_EQ(r.c.due(r.now + 10000), false);
}

void test_richtek(std::uint8_t rev) {
    const bool pd3 = rev >= 2;
    const std::uint32_t tx = pd3 ? rtdc::kPd3TxHdr : rtdc::kPd2TxHdr, rx = pd3 ? 0x29CF8050u : rtdc::kPd2RxHdr;
    Rig r(Kind::Rtdc, rev, false);                     // this login needs no key
    CHECK_EQ(r.next() == Words{pd3 ? 0x29CFA003u : 0x29CF8003u}, true);
    r.rx({0x29CFA043u, 7, rtdc::kModeVal});
    CHECK_EQ(r.next() == Words{pd3 ? 0x29CFA204u : 0x29CF8204u}, true);   // the mode sits at position 2
    r.rx({0x29CFA244u});
    CHECK_EQ(r.next() == (Words{tx, rtdc::kRn0, rtdc::kRn1}), true);
    r.rx({rx, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), 0xCAFEBABEu});
    CHECK_EQ(r.next() == (Words{tx, rtdc::auth_code(0xCAFEBABEu), rtdc::kRn2}), true);
    r.rx({rx, rtdc::kUnlockOk});
    CHECK_EQ(r.next().empty(), true);
    CHECK_EQ(int(r.c.result()), int(End::Unlocked));
}

void test_every_end() {
    { Rig r(Kind::Moto, 2, true); (void)r.next(); r.c.tick(r.now + vauth::kAnswerMs - 1); CHECK_EQ(r.c.awaiting(), true);
      r.c.tick(r.now + vauth::kAnswerMs); CHECK_EQ(int(r.c.result()), int(End::NoAnswer));
      r.rx(kRating); CHECK_EQ(int(r.c.result()), int(End::NoAnswer)); }            // too late: nothing starts again
    { Rig r(Kind::Moto, 2, true); (void)r.next(); r.rx({moto::kCapAck, 0, 0}); CHECK_EQ(int(r.c.result()), int(End::BadAnswer)); }
    { Rig r(Kind::Moto, 2, true); (void)r.next(); r.rx(kRating); (void)r.next(); r.rx({moto::kAuthAck, 1, 2, 3, 4});
      CHECK_EQ(int(r.c.result()), int(End::BadAnswer)); }
    { Rig r(Kind::Moto, 2, true); (void)r.next(); r.rx({0x22B8A081u}); CHECK_EQ(int(r.c.result()), int(End::Refused)); }   // NAK
    { Rig r(Kind::Rtdc, 2, true); (void)r.next(); r.rx({0x29CFA083u}); CHECK_EQ(int(r.c.result()), int(End::Refused)); }   // NAK
    { Rig r(Kind::Rtdc, 2, true); (void)r.next(); r.rx({0x29CFA0C3u}); CHECK_EQ(int(r.c.result()), int(End::Refused)); }   // BUSY
    { Rig r(Kind::Rtdc, 2, true); (void)r.next(); r.rx({0x29CFA043u, 2}); CHECK_EQ(int(r.c.result()), int(End::BadAnswer)); }   // no such mode
    { Rig r(Kind::Moto, 2, true); (void)r.next(); r.rx({0x22B80203u}); CHECK_EQ(r.c.awaiting(), true); }   // another word: still waiting
    { Rig r(Kind::Moto, 2, true); r.c.tick(r.now + vauth::kBoundMs); CHECK_EQ(int(r.c.result()), int(End::Stopped)); }   // the link was never free
    { Rig r(Kind::Moto, 2, true); r.c.end(End::Reset); r.c.end(End::Refused); CHECK_EQ(int(r.c.result()), int(End::Reset)); }
}

void test_once() {
    // How the attach's id really moves: a detach raises it, the next attach raises it again.
    struct Port {
        VendorOnce o;
        OnceIn in;
        std::uint32_t now = 1000;
        Port() { in.session = 1; in.source = in.contract = true; in.who = 0x22B80001u; may(); }
        bool may() { return o.may(in, now += 10); }
        bool wait(std::uint32_t ms) { bool m = false; for (std::uint32_t t = 0; t < ms; t += 10) m = may(); return m; }
        void ask(bool seen = true) { in.asks++; if (seen) { in.asking = true; wait(100); in.asking = false; } }
        void leave() { in.session++; in.source = in.contract = false; in.who = 0; }
        void back(std::uint32_t who = 0x22B80001u) { in.session++; in.source = in.contract = true; in.who = who; }
    };
    for (const std::uint32_t lost : {10u, kAutoLostMs - 200}) {
        Port p;
        CHECK_EQ(p.may(), true);
        p.ask();
        p.wait(lost);
        for (int i = 0; i < 5; i++) {
            p.leave();
            p.wait(14000);
            p.back(i == 2 ? 0 : 0x22B80001u);       // one that does not tell who it is stays barred too
            CHECK_EQ(p.wait(60000), false);
        }
        p.leave();
        p.wait(1500);
        p.back(0x22B80002u);
        CHECK_EQ(p.may(), true);                    // another charger
    }
    {   // asked and gone between two calls
        Port p;
        p.may();
        p.ask(false);
        p.leave();
        CHECK_EQ(p.may(), false);
        p.back();
        CHECK_EQ(p.wait(60000), false);
        p.back(0x22B80002u);
        CHECK_EQ(p.may(), true);
    }
    {   // the contract alone goes, on the same attach
        Port p;
        p.ask();
        p.in.contract = false;
        CHECK_EQ(p.may(), false);
        p.in.contract = true;
        CHECK_EQ(p.wait(60000), false);
        p.leave();
        p.wait(VendorOnce::kUnplugMs);
        p.wait(20);
        p.back();
        CHECK_EQ(p.may(), true);                    // a clear unplug
    }
    {   // the K2's own detach is no unplug, and what it ends is not the charger's doing
        Port p;
        p.ask();
        p.in.ours = true;
        p.may();
        p.leave();
        p.wait(1000);
        p.in.ours = false;
        p.back();
        CHECK_EQ(p.may(), true);
        p.ask();
        p.leave();
        p.may();
        p.in.ours = true;
        p.wait(2 * VendorOnce::kUnplugMs);
        p.in.ours = false;
        p.back();
        CHECK_EQ(p.may(), false);
    }
    for (const bool running : {true, false}) {   // our own reset ends the contract; what the charger did before one still counts
        Port p;
        p.ask();
        p.in.asking = running;
        p.may();
        p.in.asking = false;
        p.in.resets++;
        p.in.contract = false;
        CHECK_EQ(p.wait(1000), true);
        p.leave();
        p.wait(1500);
        p.back();
        CHECK_EQ(p.wait(1000), true);
        p.ask();
        p.leave();
        p.may();
        p.in.resets++;
        p.back();
        CHECK_EQ(p.wait(1000), false);
    }
    {   // a replug long after a question that went well
        Port p;
        p.ask();
        p.wait(kAutoLostMs);
        p.leave();
        p.wait(1500);
        p.back();
        CHECK_EQ(p.may(), true);
    }
}

}  // namespace

int main() {
    test_motorola();
    test_motorola_without_a_key();
    test_richtek(2);
    test_richtek(1);
    test_every_end();
    test_once();
    return test_report("test_vendor_auth");
}
