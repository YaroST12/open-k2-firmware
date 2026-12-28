// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The level somebody asked for (k2/core/attach_wait.hpp): kept until a list is answered, asked once more by offer when the source
// attached anew, and ended with a reason of its own by everything that means it cannot be had or is no longer wanted.
#include "test_util.h"
#include "k2/core/attach_wait.hpp"

using namespace k2;
using attach_wait::Act;
using pd::SinkResult;
using pd::SinkState;

namespace {
constexpr std::uint32_t fixed(unsigned mv, unsigned ma = 3000) { return (mv / 50) << 10 | ma / 10; }
constexpr std::uint32_t pps(unsigned lo, unsigned hi) { return 0xC0000000u | (hi / 100) << 17 | (lo / 100) << 8 | 60; }

struct World {
    attach_wait::Wait w;
    attach_wait::Facts f;
    pd::SinkStatus s;
    pd::SourceCaps caps;
    pd::Choice ask;
    World() { f.vbus_mv = 0; f.cap_mv = 36000; }
    Act at(std::uint32_t now) { f.now = now; return w.poll(f, s, caps, ask); }
    void list(std::initializer_list<std::uint32_t> words) {
        caps = {};
        caps.valid = true;
        for (const std::uint32_t r : words) caps.pdos[caps.num_pdos++] = pd::decode_pdo(r);
        f.caps_seq++;
        f.vbus_mv = 5100;
    }
    void avs(unsigned pos) {   // what matters here: the type and the range
        pd::Pdo& d = caps.pdos[pos - 1];
        d.type = pd::PdoType::Avs; d.min_mv = 9000; d.max_mv = 20000; d.max_ma = 3000; d.raw = 1;
        if (caps.num_pdos < pos) caps.num_pdos = std::uint8_t(pos);
    }
    void short_list() { list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)}); }
    void own_5v() { s = {}; s.state = SinkState::Ready; s.result = SinkResult::Ok; s.held = s.auto_hold = true; s.pos = 1; s.mv = 5000; }
    void granted() { s.state = SinkState::Ready; s.result = SinkResult::Ok; s.held = true; s.auto_hold = false; }
    void sent() { s = {}; s.state = SinkState::Requesting; s.held = true; }
    void follow(const pd::Choice& c, std::uint32_t now, bool old) { w.follow(caps, c, now, f.caps_seq, old); }
};

void the_level_is_asked_once_when_the_list_is_answered() {
    World x;
    CHECK_COND(x.w.arm(9000, 2000, 1000));
    CHECK_COND(x.w.pending());
    CHECK_COND(x.at(1100) == Act::Wait);            // no VBUS, no contract yet
    x.short_list();
    x.s.state = SinkState::Requesting; x.s.held = x.s.auto_hold = true;
    CHECK_COND(x.at(1400) == Act::Wait);            // VBUS up, the 5 V Request still in flight
    x.own_5v();
    CHECK_COND(x.at(1500) == Act::Ask);
    CHECK_EQ(x.ask.pos, 2);
    CHECK_EQ(x.ask.ma, 2000);
    CHECK_COND(x.at(1501) == Act::Ask);             // the driver was busy: offered again
    x.sent();
    x.w.asked();
    CHECK_COND(x.at(1502) == Act::Wait);
    x.granted();
    CHECK_COND(x.at(1600) == Act::None);
    CHECK_COND(!x.w.pending());
    CHECK_COND(x.w.why() == SinkResult::None);
}

void five_volts_is_nothing_to_keep() {
    World x;
    CHECK_COND(!x.w.arm(5000, 0, 0));
    CHECK_COND(!x.w.arm(0, 0, 0));
    CHECK_COND(x.w.arm(5000, 3000, 0));                  // a current, or a level under 5 V, can be refused: kept
    CHECK_COND(x.w.arm(4000, 0, 0));
    x.w.drop();
    x.short_list();
    x.follow({1, 0, 0}, 0, true);
    CHECK_COND(!x.w.pending());
    CHECK_COND(x.at(0) == Act::None);
}

void the_wait_is_bounded() {
    World x;
    CHECK_COND(x.w.arm(20000, 0, 0xFFFFF000u));                 // across the clock wrap
    CHECK_COND(x.at(0xFFFFF000u + attach_wait::kWaitMs - 1) == Act::Wait);
    CHECK_COND(x.at(0xFFFFF000u + attach_wait::kWaitMs) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::Timeout);
    x.short_list(); x.own_5v();
    CHECK_COND(x.at(0xFFFFF000u + attach_wait::kWaitMs + 1) == Act::None);   // a list after the wait is not answered with the old level
}

void a_source_that_goes_takes_the_level_with_it() {
    World x;
    CHECK_COND(x.w.arm(9000, 0, 0));
    x.f.vbus_mv = 5000;
    CHECK_COND(x.at(100) == Act::Wait);
    x.f.vbus_mv = 200;                                   // unplugged (or a Hard Reset): the next source is another question
    CHECK_COND(x.at(600) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::Aborted);
    CHECK_COND(x.w.arm(9000, 0, 700));
    CHECK_COND(x.w.why() == SinkResult::None);
    x.f.vbus_mv = -1;                                    // the meter did not answer: not a departure
    CHECK_COND(x.at(800) == Act::Wait);
}

void blocked_ports_and_another_request_drop_it() {
    for (int k = 0; k < 2; k++) {
        World x;
        CHECK_COND(x.w.arm(9000, 0, 0));
        x.short_list(); x.own_5v();
        if (k == 0) x.f.blocked = true;                  // inline / a run / a fuse
        else x.granted();                                // somebody else's Request
        CHECK_COND(x.at(100) == Act::Ended);             // even with the list in: never asked
        CHECK_COND(!x.w.pending());
        CHECK_COND(x.w.why() == SinkResult::Aborted);
        x.w.drop();                                      // the next command starts clean
        CHECK_COND(x.w.why() == SinkResult::None);
    }
}

void a_stop_a_detach_or_another_command_drops_it() {
    World x;
    CHECK_COND(x.w.arm(9000, 0, 0));
    x.w.drop();
    x.short_list(); x.own_5v();
    CHECK_COND(x.at(10) == Act::None);
    CHECK_COND(x.w.arm(9000, 0, 20));                    // a new attach replaces the old level
    CHECK_COND(x.w.arm(15000, 0, 30));
    CHECK_EQ(x.w.mv(), 15000);
}

// Hardware 2026-12-24, UGREEN 65W: 10.5 V AVS asked, no GoodCRC, a new attach with 6 offers and the AVS 0.4 s later.
void a_request_the_attach_lost_goes_out_when_the_second_list_offers_it() {
    World x;
    x.short_list(); x.avs(7);
    x.sent();
    x.follow({7, 10500, 1000}, 1000, false);
    CHECK_COND(x.at(1010) == Act::Wait);
    x.s = {}; x.s.result = SinkResult::TxFailed;         // three tries, nobody there
    CHECK_COND(x.at(1110) == Act::Listen);               // the Rd stays for the new attach
    CHECK_COND(x.at(1120) == Act::Wait);
    x.short_list(); x.own_5v();
    CHECK_COND(x.at(1400) == Act::Wait);                 // PPS holds 10.5 V too, but AVS was asked
    x.short_list(); x.avs(7);                            // the same list, whole
    x.s.state = SinkState::Requesting;
    CHECK_COND(x.at(1780) == Act::Wait);
    x.own_5v();
    CHECK_COND(x.at(1840) == Act::Ask);
    CHECK_EQ(x.ask.pos, 7);
    CHECK_EQ(x.ask.mv, 10500);
    CHECK_EQ(x.ask.ma, 1000);
}

// The level belongs to the charger it was asked of: another list is another charger, or no longer the offer that was asked.
void only_the_asked_chargers_list_is_asked_again() {
    struct { const char* what; std::initializer_list<std::uint32_t> list; bool ask; std::uint32_t after; } const k[] = {
        {"the same", {fixed(5000), fixed(9000), fixed(15000), fixed(20000)}, true, 0},
        {"one more at the end", {fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000)}, true, 0},
        {"another charger, 20 V 0.5 A", {fixed(5000), fixed(20000, 500)}, false, pd::kListGrowMs},
        {"another charger, as long", {fixed(5000), fixed(9000), fixed(12000), fixed(20000)}, false, pd::kListGrowMs},
        {"less current", {fixed(5000), fixed(9000), fixed(15000), fixed(20000, 1500)}, false, pd::kListGrowMs},
        {"the same offers moved", {fixed(5000), fixed(9000), fixed(20000), fixed(15000)}, false, pd::kListGrowMs},
        {"a second list that stays short", {fixed(5000), fixed(9000), fixed(15000)}, false, pd::kListGrowMs},
    };
    for (const auto& c : k)
        for (const bool old : {true, false}) {           // the list was old at the ask, or the Request was lost before VBUS fell
            World x;
            x.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000)});
            x.follow({4, 0, 0}, 1000, old);
            if (!old) x.s.result = SinkResult::TxFailed;
            x.f.vbus_mv = 4000;                          // the last attach's VBUS runs down: no departure
            CHECK_COND(x.at(1010) == (old ? Act::Wait : Act::Listen));
            x.f.vbus_mv = 300;
            x.s = {};
            CHECK_COND(x.at(1400) == Act::Wait);
            x.list(c.list);
            x.own_5v();
            if (c.after) {
                CHECK_COND(x.at(2000) == Act::Wait);
                CHECK_COND(x.at(2000 + c.after - 1) == Act::Wait);
            }
            const Act a = x.at(2000 + c.after);
            if (a != (c.ask ? Act::Ask : Act::Ended)) std::printf("  list: %s, old %d\n", c.what, old);
            CHECK_COND(a == (c.ask ? Act::Ask : Act::Ended));
            if (c.ask) CHECK_EQ(x.ask.pos, 4);
            else CHECK_COND(x.w.why() == SinkResult::BadChoice);
            CHECK_EQ(x.w.pending(), c.ask);
        }
}

// Two chargers of one kind have the same list: the time without an Rp tells them apart.
void a_charger_that_left_takes_its_level_with_it() {
    for (const bool old : {true, false})
        for (const std::uint32_t t0 : {1000u, 0xFFFFFF00u}) {
            World x;
            x.short_list();
            x.follow({4, 0, 0}, t0, old);
            if (!old) x.s.result = SinkResult::TxFailed;
            x.at(t0 + 10);
            x.f.vbus_mv = 0;
            x.f.rp = false;                              // the K2's own detach: Rd off for its gap, then the scan
            CHECK_COND(x.at(t0 + 500) == Act::Wait);
            CHECK_COND(x.at(t0 + 500 + pd::kRdOffGapMs) == Act::Wait);
            x.f.rp = true;                               // back in time: it starts over
            CHECK_COND(x.at(t0 + 3000) == Act::Wait);
            x.f.rp = false;
            CHECK_COND(x.at(t0 + 3000 + attach_wait::kRpGoneMs - 1) == Act::Wait);
            CHECK_COND(x.at(t0 + 3000 + attach_wait::kRpGoneMs) == Act::Ended);
            CHECK_COND(x.w.why() == SinkResult::Aborted);
            x.f.rp = true;
            x.short_list(); x.own_5v();
            CHECK_COND(x.at(t0 + 7000) == Act::None);
        }
    World x;                                             // no charger yet: nobody left
    CHECK_COND(x.w.arm(9000, 0, 0));
    x.f.rp = false;
    CHECK_COND(x.at(100) == Act::Wait);
    CHECK_COND(x.at(9000) == Act::Wait);
}

// An EPR list has the SPR offers, empty slots, then the EPR ones; a new attach starts with the SPR part.
void an_spr_level_of_an_epr_list_is_asked_on_the_spr_list() {
    for (const unsigned pos : {2u, 8u}) {
        World x;
        x.list({fixed(5000), fixed(9000), fixed(15000), 0, 0, 0, 0, fixed(28000)});
        x.follow({std::uint8_t(pos), 0, 0}, 1000, true);
        x.list({fixed(5000), fixed(9000), fixed(15000)}); x.own_5v();
        CHECK_COND(x.at(1500) == (pos == 2 ? Act::Ask : Act::Wait));
        if (pos == 8) CHECK_COND(x.at(1500 + pd::kListGrowMs) == Act::Ended);   // no EPR entry by itself
    }
}

void a_level_on_the_output_is_never_refused() {
    World x;
    x.short_list(); x.sent();
    x.follow({2, 0, 0}, 1000, false);
    x.granted(); x.s.pos = 2; x.s.mv = 9000;
    x.f.blocked = true;                                  // something took the port in the same pass
    CHECK_COND(x.at(1100) == Act::None);
    CHECK_COND(x.w.why() == SinkResult::None);
    x.follow({2, 0, 0}, 1200, false);
    x.sent();
    CHECK_COND(x.at(1210) == Act::Wait);                 // ... or while the source raises VBUS
    x.granted();
    CHECK_COND(x.at(1220) == Act::None);
    CHECK_COND(x.w.why() == SinkResult::None);
    x.f.blocked = false;
    for (const std::uint16_t mv : {9000, 15000}) {       // asked elsewhere while it waits
        x.follow({2, 0, 0}, 1300, true);
        x.s.mv = mv;
        CHECK_COND(x.at(1310) == Act::Ended);
        CHECK_COND(x.w.why() == (mv == 9000 ? SinkResult::None : SinkResult::Aborted));
    }
}

void an_attach_asks_only_an_offer_with_the_level() {
    World x;
    CHECK_COND(x.w.arm(12000, 0, 1000));
    x.list({fixed(5000), fixed(9000)}); x.own_5v();
    CHECK_COND(x.at(1500) == Act::Wait);                 // not offered so far
    x.list({fixed(5000), fixed(9000), pps(5000, 16000)});
    CHECK_COND(x.at(1900) == Act::Ask);
    CHECK_EQ(x.ask.pos, 3);
    CHECK_EQ(x.ask.mv, 12000);
    CHECK_COND(x.w.arm(12000, 0, 3000, x.f.caps_seq));
    x.list({fixed(5000), fixed(9000)});
    CHECK_COND(x.at(3100) == Act::Wait);
    CHECK_COND(x.at(3100 + pd::kListGrowMs) == Act::Ended);   // never the nearest
    CHECK_COND(x.w.why() == SinkResult::NotOffered);
    CHECK_EQ(x.w.mv(), 12000);
    CHECK_EQ(x.w.top_ma(), 0);
    World y;                                             // the level, not the current
    CHECK_COND(y.w.arm(9000, 3000, 1000));
    y.list({fixed(5000), fixed(9000, 2000)}); y.own_5v();
    CHECK_COND(y.at(1500) == Act::Wait);
    CHECK_COND(y.at(1500 + pd::kListGrowMs) == Act::Ended);
    CHECK_COND(y.w.why() == SinkResult::NotOffered);
    CHECK_EQ(y.w.ma(), 3000);
    CHECK_EQ(y.w.top_ma(), 2000);
}

// A list in hand (no wait): the refusal is kept the same way, until the next command.
void a_refusal_on_the_spot_names_the_level() {
    World x;
    x.w.not_offered(24000, 0, 0);
    CHECK_COND(!x.w.pending());
    CHECK_COND(x.w.why() == SinkResult::NotOffered);
    CHECK_EQ(x.w.mv(), 24000);
    x.w.other_command();
    CHECK_COND(x.w.why() == SinkResult::None);
}

void a_charger_with_5v_only_is_a_refusal() {
    World x;
    CHECK_COND(x.w.arm(9000, 0, 1000));
    x.list({fixed(5000)}); x.own_5v();
    CHECK_COND(x.at(1500) == Act::Wait);
    CHECK_COND(x.at(1500 + pd::kListGrowMs) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::NotOffered);
}

void another_command_stops_the_second_ask_not_the_verdict() {
    World x;
    CHECK_COND(x.w.arm(9000, 0, 0));
    x.w.other_command();
    CHECK_COND(!x.w.pending());
    CHECK_COND(x.w.why() == SinkResult::Aborted);
    x.w.other_command();
    CHECK_COND(x.w.why() == SinkResult::None);           // the one after it starts clean
    x.short_list(); x.sent();
    x.follow({4, 0, 0}, 1000, false);
    x.w.other_command();
    CHECK_COND(x.w.pending());
    x.short_list(); x.own_5v();                          // lost to a new attach: said, not sent again
    CHECK_COND(x.at(1400) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::TxFailed);
}

void what_the_source_did_to_the_request_is_kept() {
    struct { SinkState state; SinkResult result; SinkResult why; } const k[] = {
        {SinkState::Ready, SinkResult::Rejected, SinkResult::Rejected},
        {SinkState::Idle, SinkResult::Rejected, SinkResult::Rejected},
        {SinkState::Ready, SinkResult::TxFailed, SinkResult::TxFailed},   // the old contract stands: no new attach to wait for
        {SinkState::Idle, SinkResult::HardReset, SinkResult::HardReset},  // never sent again: the level may be the cause
    };
    for (const auto& c : k) {
        World x;
        x.short_list(); x.sent();
        x.follow({4, 0, 0}, 1000, false);
        x.s = {}; x.s.state = c.state; x.s.result = c.result;
        CHECK_COND(x.at(1200) == Act::Ended);
        CHECK_COND(x.w.why() == c.why);
        x.short_list(); x.own_5v();
        CHECK_COND(x.at(1500) == Act::None);
        CHECK_COND(x.w.why() == c.why);                  // the attach's own 5 V does not make it "ok"
    }
}

void a_level_lost_twice_is_given_up() {
    World x;
    x.short_list(); x.sent();
    x.follow({4, 0, 0}, 1000, false);
    x.short_list(); x.own_5v();                          // the source came anew between two passes
    CHECK_COND(x.at(1100) != Act::Ended);
    CHECK_COND(x.at(1101) == Act::Ask);
    x.sent(); x.w.asked();
    CHECK_COND(x.at(1150) == Act::Wait);
    x.short_list(); x.own_5v();
    CHECK_COND(x.at(1400) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::TxFailed);
}

// 'pd attach' while the K2's own Request is out: queued, then asked of the list in hand, or of a newer one.
void a_queued_level_waits_for_our_request() {
    for (const bool relisted : {false, true}) {
        World x;
        x.short_list(); x.own_5v(); x.s.state = SinkState::Requesting;
        x.w.queue(x.caps, {2, 0, 0}, 1000, x.f.caps_seq);
        x.w.any_offer(9000, 2000);
        CHECK_COND(x.w.pending());
        CHECK_COND(!x.w.unlisted());                 // the list in hand has it
        CHECK_COND(x.at(1001) == Act::Wait);
        if (relisted) x.list({fixed(5000), fixed(12000), fixed(9000, 2000)});   // the vendor chain's new list
        x.own_5v();
        CHECK_COND(x.at(1060) == Act::Ask);
        CHECK_EQ(x.ask.pos, relisted ? 3 : 2);
        CHECK_EQ(x.ask.ma, 2000);
        x.sent(); x.w.asked();
        x.granted(); x.s.mv = 9000;
        CHECK_COND(x.at(1100) == Act::None);
        CHECK_COND(x.w.why() == SinkResult::None);
    }
    {   // a level of ours was on its way: its contract is a user hold, the queued newer one is still asked
        World x;
        x.short_list(); x.sent();
        x.w.queue(x.caps, {1, 0, 0}, 1000, x.f.caps_seq);   // 5 V is kept too
        x.granted(); x.s.mv = 20000;
        CHECK_COND(x.at(1060) == Act::Ask);
        CHECK_EQ(x.ask.pos, 1);
    }
    {   // another command, or the source going, ends it
        World x;
        x.short_list(); x.sent();
        x.w.queue(x.caps, {2, 0, 0}, 1000, x.f.caps_seq);
        x.w.other_command();
        CHECK_COND(x.w.why() == SinkResult::Aborted);
        x.w.queue(x.caps, {2, 0, 0}, 1000, x.f.caps_seq);
        x.f.vbus_mv = 100;
        CHECK_COND(x.at(1001) == Act::Ended);
        CHECK_COND(x.w.why() == SinkResult::Aborted);
    }
}

void a_prepare_is_no_loss_and_an_unplug_is_no_new_attach() {
    World x;
    x.short_list(); x.s = {};
    x.follow({4, 0, 0}, 1000, false);
    x.f.preparing = true;
    CHECK_COND(x.at(1100) == Act::Wait);
    x.f.preparing = false;
    x.sent();
    CHECK_COND(x.at(1200) == Act::Wait);
    x.s = {}; x.f.vbus_mv = 100;
    CHECK_COND(x.at(1300) == Act::Ended);
    CHECK_COND(x.w.why() == SinkResult::Aborted);
}
}  // namespace

int main() {
    the_level_is_asked_once_when_the_list_is_answered();
    five_volts_is_nothing_to_keep();
    the_wait_is_bounded();
    a_source_that_goes_takes_the_level_with_it();
    blocked_ports_and_another_request_drop_it();
    a_stop_a_detach_or_another_command_drops_it();
    a_request_the_attach_lost_goes_out_when_the_second_list_offers_it();
    only_the_asked_chargers_list_is_asked_again();
    a_charger_that_left_takes_its_level_with_it();
    an_spr_level_of_an_epr_list_is_asked_on_the_spr_list();
    a_level_on_the_output_is_never_refused();
    an_attach_asks_only_an_offer_with_the_level();
    a_refusal_on_the_spot_names_the_level();
    a_charger_with_5v_only_is_a_refusal();
    another_command_stops_the_second_ask_not_the_verdict();
    what_the_source_did_to_the_request_is_kept();
    a_level_lost_twice_is_given_up();
    a_prepare_is_no_loss_and_an_unplug_is_no_new_attach();
    a_queued_level_waits_for_our_request();
    return test_report("test_attach_wait");
}
