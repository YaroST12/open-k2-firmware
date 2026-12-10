// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Change events (k2/core/change_events.hpp): nothing is sent before a host arms them, bits coalesce into one report per
// tick, a report waits while it cannot be sent, the sequence number, the observers' priming, the quiet-host timeout, the
// EVENTS command reply and the remote dispatcher's routing of the request. The report parser here is written from the
// layout comment, independently of the encoder.
#include <array>
#include <cstdint>

#include "k2/core/change_events.hpp"
#include "k2/core/remote_proto.hpp"
#include "fake_remote_backend.hpp"
#include "test_util.h"

namespace ev = k2::events;

namespace {

using Report = std::array<std::uint8_t, 64>;

struct Parsed {
    bool ok = false;
    std::uint8_t kind = 0, seq = 0, bits = 0;
};

// A8 4B kind seq 00 len payload(len), zero padding.
Parsed parse(const Report& r) {
    Parsed p;
    if (r[0] != 0xA8 || r[1] != 0x4B || r[4] != 0) return p;
    const std::size_t n = r[5];
    if (n < 1 || 6 + n > 64) return p;
    for (std::size_t i = 6 + n; i < 64; i++) if (r[i] != 0) return p;
    p.ok = true;
    p.kind = r[2];
    p.seq = r[3];
    p.bits = r[6];
    return p;
}

// One main-loop pass at `now`: true with the parsed report when one went out.
bool pass(ev::Hub& h, std::uint32_t now, Parsed& out, bool can_send = true) {
    Report f{};
    if (!h.tick(now)) return false;
    if (!h.take(can_send, f)) return false;
    out = parse(f);
    return true;
}

}  // namespace

int main() {
    {   // never armed: marks are collected but nothing is ever sent
        ev::Hub h;
        h.mark(ev::kCards);
        Parsed p;
        CHECK_EQ(pass(h, 0, p), false);
        CHECK_EQ(pass(h, 1000, p), false);
        CHECK_EQ(h.on(), false);
    }
    {   // arming drops what was marked before; a mark after it goes out at the next tick, once
        ev::Hub h;
        h.mark(ev::kSettings);
        CHECK_EQ(h.arm(0, 1000), false);
        Parsed p;
        CHECK_EQ(pass(h, 1000, p), false);              // first tick: the old bits are gone
        h.mark(ev::kCards);
        CHECK_EQ(pass(h, 1050, p), false);              // under kGapMs since the last tick
        CHECK_EQ(pass(h, 1100, p), true);
        CHECK_EQ(p.ok, true);
        CHECK_EQ(p.kind, 1);
        CHECK_EQ(p.seq, 1);
        CHECK_EQ(p.bits, ev::kCards);
        CHECK_EQ(pass(h, 1200, p), false);              // sent once
    }
    {   // bits marked between two ticks coalesce into one report
        ev::Hub h;
        h.arm(0, 0);
        Parsed p;
        pass(h, 0, p);
        h.mark(ev::kCards);
        h.mark(ev::kPdSpec);
        h.mark(ev::kCards);
        CHECK_EQ(pass(h, 100, p), true);
        CHECK_EQ(p.bits, ev::kCards | ev::kPdSpec);
        CHECK_EQ(p.seq, 1);
        h.mark(ev::kRun);
        CHECK_EQ(pass(h, 200, p), true);
        CHECK_EQ(p.bits, ev::kRun);
        CHECK_EQ(p.seq, 2);                             // consecutive reports count up by one
    }
    {   // a report that cannot go out keeps its bits for a later tick
        ev::Hub h;
        h.arm(0, 0);
        Parsed p;
        pass(h, 0, p);
        h.mark(ev::kTwins);
        CHECK_EQ(pass(h, 100, p, false), false);
        h.mark(ev::kCables);
        CHECK_EQ(pass(h, 200, p, true), true);
        CHECK_EQ(p.bits, ev::kTwins | ev::kCables);
        CHECK_EQ(p.seq, 1);                             // the held tick used no number
    }
    {   // observers: the first value primes, a different one marks, the same one does not
        ev::Hub h;
        h.arm(0, 0);
        Parsed p;
        CHECK_EQ(h.tick(0), true);
        h.observe(0, 7, ev::kRun);
        h.observe(1, 9, ev::kContract);
        Report f{};
        CHECK_EQ(h.take(true, f), false);
        CHECK_EQ(h.tick(100), true);
        h.observe(0, 7, ev::kRun);
        h.observe(1, 10, ev::kContract);
        CHECK_EQ(h.take(true, f), true);
        p = parse(f);
        CHECK_EQ(p.bits, ev::kContract);
        h.off();                                        // a re-arm primes again: the old values are not compared
        h.arm(0, 200);
        CHECK_EQ(h.tick(200), true);
        h.observe(0, 8, ev::kRun);
        CHECK_EQ(h.take(true, f), false);
    }
    {   // a quiet host: no request for kTimeoutMs ends the session; requests (touch) keep it; the clock may wrap
        ev::Hub h;
        const std::uint32_t t0 = 0xFFFFF000u;
        h.arm(0, t0);
        h.touch(t0 + 20000);
        Parsed p;
        CHECK_EQ(h.tick(t0 + 20000 + ev::kTimeoutMs), true);
        CHECK_EQ(h.on(), true);
        h.mark(ev::kCards);
        CHECK_EQ(h.tick(t0 + 20001 + ev::kTimeoutMs), false);   // under kGapMs, still on
        CHECK_EQ(h.tick(t0 + 20000 + ev::kTimeoutMs + 1 + ev::kGapMs), false);
        CHECK_EQ(h.on(), false);
        CHECK_EQ(pass(h, t0 + 100000, p), false);
    }
    {   // a re-arm keeps the session and the numbering; a re-arm after it ended starts with fresh bits and says so
        ev::Hub h;
        CHECK_EQ(h.arm(1, 0), false);
        CHECK_EQ(h.arm(1, 50), true);
        CHECK_EQ(h.route(), 1);
        Parsed p;
        pass(h, 50, p);
        h.mark(ev::kCards);
        pass(h, 150, p);
        CHECK_EQ(h.seq(), 1);
        h.off();
        CHECK_EQ(h.arm(0, 200), false);
        CHECK_EQ(h.route(), 0);
        CHECK_EQ(h.seq(), 1);                           // numbering survives: the host compares against its last
    }
    {   // the EVENTS command: status, arm, off, unknown op
        std::array<std::uint8_t, ev::kReplyBytes> r{};
        CHECK_EQ(ev::command(ev::kOpStatus, 0, 0, r), true);
        CHECK_EQ(r[0], 0);
        CHECK_EQ(r[2], 0);
        CHECK_EQ(ev::command(ev::kOpArm, 1, 0, r), true);
        CHECK_EQ(r[0], 1);
        CHECK_EQ(r[2], 0);                              // was off
        CHECK_EQ(r[3], 0xFF);
        CHECK_EQ(ev::command(ev::kOpArm, 1, 10, r), true);
        CHECK_EQ(r[2], 1);                              // a keepalive: was on
        CHECK_EQ(ev::hub().route(), 1);
        CHECK_EQ(ev::command(9, 1, 10, r), false);
        CHECK_EQ(ev::hub().on(), true);                 // a bad op changes nothing
        CHECK_EQ(ev::command(ev::kOpOff, 1, 20, r), true);
        CHECK_EQ(r[0], 0);
        CHECK_EQ(r[2], 1);
    }
    {   // the dispatcher: EVENTS takes exactly one byte, answers 4 bytes, BadArg for an unknown op
        Fake b;
        auto req = [](std::initializer_list<std::uint8_t> p) {
            std::array<std::uint8_t, 64> f{};
            f[0] = 0xA5; f[1] = 0x4B; f[2] = 0x10; f[3] = 7; f[4] = static_cast<std::uint8_t>(p.size());
            std::size_t i = 5;
            for (std::uint8_t v : p) f[i++] = v;
            return f;
        };
        std::array<std::uint8_t, 64> out{};
        CHECK_EQ(k2::remote::handle_request(req({0}), b, out), true);
        CHECK_EQ(out[0], 0xA6);
        CHECK_EQ(out[2], 0x10);
        CHECK_EQ(out[4], 0);
        CHECK_EQ(out[5], ev::kReplyBytes);
        CHECK_EQ(b.events_op, 0);
        CHECK_EQ(k2::remote::handle_request(req({1}), b, out), true);
        CHECK_EQ(out[6], 1);
        CHECK_EQ(out[7], 0x22);
        CHECK_EQ(b.events_op, 1);
        CHECK_EQ(k2::remote::handle_request(req({}), b, out), true);
        CHECK_EQ(out[4], static_cast<std::uint8_t>(k2::remote::Status::BadLength));
        CHECK_EQ(k2::remote::handle_request(req({0, 0}), b, out), true);
        CHECK_EQ(out[4], static_cast<std::uint8_t>(k2::remote::Status::BadLength));
        CHECK_EQ(k2::remote::handle_request(req({5}), b, out), true);
        CHECK_EQ(out[4], static_cast<std::uint8_t>(k2::remote::Status::BadArg));
        CHECK_EQ(k2::remote::wakes_screen(k2::remote::Cmd::Events, 1), false);   // the page's keepalive never wakes the screen
        CHECK_EQ(k2::remote::shell_control(k2::remote::Cmd::Events, std::span<const std::uint8_t>{}), false);
    }
    return test_report("test_change_events");
}
