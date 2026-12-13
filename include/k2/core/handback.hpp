// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The hand-back (ROADMAP "An inline latch leaves the far sink on Type-C current: hand the contract back with a Hard
// Reset"). Automatic since 2026-12-13 (user decision: hard reset, then silent): when the inline latch fires while the
// K2 owns an explicit contract, the sequence below runs once, with no prompt; the lab `pd handback --confirm` arms
// the same sequence early. The pure rules are here so host tests cover the decision truth table
// (pd::handback_verdict, in k2/pd/pd_passive.hpp), the automatic trigger (Gate) and the sequence's step ORDER (Seq);
// src/core/handback.cpp binds them to the volume (/rd.rec), the FUSB302 and the main loop.
//
// The sequence, in order (the order is the whole point): (1) wait until the comeback record /rd.rec is removed
// from the volume (the follower scrubs it on the inline latch), (2) drop the Rd, (3) send ONE Hard Reset through
// the e12dcee driver path (fusb302::sink_hard_reset(lab_inline=true), which returns whether it went out). A reset
// before the record is gone brings a self-powered K2 back with Rd from the first write and it fights the far sink
// (X1 in docs/features/CONNECTION_MATRIX.md). 60 s after the reset one [LINK] handback result line: the far sink's highest
// Request voltage seen, or "no Request: Type-C current".
#pragma once
#include <cstdint>
#include "k2/pd/pd_passive.hpp"

namespace k2::handback {

inline constexpr std::uint32_t kRecordWaitMs = 10000;   // the follower scrubs /rd.rec on the inline latch; past this the sequence gives up WITHOUT a reset
inline constexpr std::uint32_t kResultMs = 60000;       // the [LINK] handback result line comes this long after the reset
inline constexpr std::uint32_t kGoneMs = 5000;          // the inline latch off this long = the far sink left: the next latch is a new attach
inline constexpr std::uint32_t kBusyGraceMs = 2000;     // a run that owned the ports this recently still counts (the latch may end it first)

// The automatic trigger: the inline latch's rising edge, once per far-sink attach, never while (or just after) a run
// owns the ports. One attach = the latch on, through any flap shorter than kGoneMs (the reset's own VBUS gap, a
// session bump), until it has been off for kGoneMs. Edge only: a latch refused at its edge (a run, no contract, a far
// Request) stays refused for that attach.
struct Gate {
    bool handed = false;          // a hand-back was armed this attach (automatic or lab): never a second one
    bool prev_inline = false;
    std::uint32_t off_since = 0, busy_at = 0;
    bool busy_seen = false;

    struct Edge { bool edge; pd::HandbackVerdict verdict; };
    // One pass. f.inline_mode = the latch now; f.charger_test_busy = a run owns the ports now; f.handback_done is ours.
    Edge tick(std::uint32_t now, pd::HandbackFacts f) {
        if (f.charger_test_busy) { busy_seen = true; busy_at = now; }
        else if (busy_seen && now - busy_at < kBusyGraceMs) f.charger_test_busy = true;
        if (!f.inline_mode) {
            if (prev_inline) off_since = now;
            prev_inline = false;
            if (handed && now - off_since >= kGoneMs) handed = false;
            return {false, pd::HandbackVerdict::RefusedNotInline};
        }
        const bool edge = !prev_inline;
        prev_inline = true;
        f.handback_done = handed;
        return {edge, pd::handback_verdict(f, true)};
    }
    void mark() { handed = true; }
};

enum class Step : std::uint8_t { Idle, WaitRecord, Watching };
enum class Ev : std::uint8_t { None, RecordGone, ResetRefused, RecordTimeout, Result, SinkLeft };

// The one hand-back sequence, as a pure step machine over its inputs (host-tested order). The hw calls run only in
// the step that owns them, in order: drop_rd() then send_reset(), and only once the record is confirmed gone.
struct Seq {
    Step step = Step::Idle;
    bool done = false;             // a hand-back was armed this attach (one per attach; the binder clears it on a new attach)
    std::uint32_t t0 = 0, reset_at = 0;
    std::uint16_t far_max_mv = 0;  // the far sink's highest Request voltage seen since arming
    std::uint32_t req_seen = 0;
    bool replug_hint = false;      // the result said "no Request": the far sink stays on Type-C current until replugged

    void arm(std::uint32_t now, std::uint32_t far_requests) {
        step = Step::WaitRecord; done = true; t0 = now; reset_at = 0; far_max_mv = 0; req_seen = far_requests;
        replug_hint = false;
    }
    // One poll. `record_present` = /rd.rec still on the volume; `far_requests` / `far_req_mv` = the engine's decoded
    // foreign-Request counter and the latest Request's voltage this poll; `sink_here` = the inline latch still holds
    // (a far sink that left before the reset gets none).
    Ev poll(std::uint32_t now, bool record_present, std::uint32_t far_requests, std::uint16_t far_req_mv,
            void (*drop_rd)(), bool (*send_reset)(), bool sink_here = true) {
        if (step == Step::Idle) {
            if (replug_hint && far_requests != req_seen) replug_hint = false;   // the far sink asked after all
            return Ev::None;
        }
        if (step == Step::WaitRecord) {
            if (!sink_here) { step = Step::Idle; return Ev::SinkLeft; }
            if (record_present) {
                if (now - t0 > kRecordWaitMs) { step = Step::Idle; return Ev::RecordTimeout; }
                return Ev::None;
            }
            drop_rd();                                                  // (2) drop the Rd - the record is already gone (1)
            if (!send_reset()) { step = Step::Idle; return Ev::ResetRefused; }   // (3) the one Hard Reset
            step = Step::Watching; reset_at = now;
            return Ev::RecordGone;
        }
        if (step == Step::Watching) {
            if (far_requests != req_seen) { req_seen = far_requests; if (far_req_mv > far_max_mv) far_max_mv = far_req_mv; }
            if (now - reset_at >= kResultMs) { step = Step::Idle; replug_hint = far_max_mv == 0; return Ev::Result; }
        }
        return Ev::None;
    }
};

// Firmware binder (src/core/handback.cpp), polled from the main loop. Armed by the Gate on the inline latch's edge, or
// by the remote `pd handback --confirm` (Cmd::PdHandback) after pd::handback_verdict allowed it.
enum class Note : std::uint8_t { None, HandedBack };   // HandedBack: the Hard Reset went out (the Ui shows its toast)
void arm(std::uint32_t now);
// `ports_busy`: a run owns the ports (Ui::ports_busy: charger test, PD Spec, PD Stress, twin proof, loop probe, FC release).
Note poll(std::uint32_t now, bool ports_busy);
bool done();          // a hand-back was already armed this attach (a HandbackFacts input)
bool replug_hint();   // the far sink made no Request after the reset: "Replug for fast charge" on the Sink slice

}  // namespace k2::handback
