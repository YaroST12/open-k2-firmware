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
inline constexpr std::uint32_t kGoneMs = pd::kHandbackQuietMs;   // the inline latch off this long (and no driver silence) = a new attach
inline constexpr std::uint32_t kBusyGraceMs = 2000;     // a run that owned the ports this recently still counts (it stops, then releases the line)

// The automatic trigger: while the inline latch holds, the verdict is asked every pass and the hand-back fires the first
// pass it is allowed, once per far-sink attach, never while (or within kBusyGraceMs after) a run owns the ports. A run the
// latch stopped (charger test Reason::Inline, PD Spec Stop::Inline) thus hands back once it has stopped and released
// (coordinator decision 2026-12-13), unless the far sink made its own Request meanwhile. One attach = the latch on,
// through any flap shorter than kGoneMs (the reset's own VBUS gap, a session bump), until it has been off for kGoneMs
// and the driver's silence (fusb302::handback_silent) is over. The contract counts as
// owned when the K2 held it on the last pass before the latch: the driver drops its sink state on the latch itself
// (downstream_edge), while the source still holds the contract.
struct Gate {
    bool handed = false;          // a hand-back was armed this attach (automatic or lab): never a second one
    bool prev_inline = false;
    std::uint32_t off_since = 0, busy_at = 0;
    bool busy_seen = false;
    bool owned_before = false;    // the K2 owned a contract on the last pass before the latch
    pd::HandbackVerdict last = pd::HandbackVerdict::RefusedNotInline;

    struct Edge { bool changed; pd::HandbackVerdict verdict; };   // changed: a new verdict this pass (the binder logs it)
    // One pass. f.inline_mode = the latch now; f.charger_test_busy = a run owns the ports now; f.handback_done is ours.
    // `silent` = the driver still keeps the hand-back's silence (fusb302::handback_silent).
    Edge tick(std::uint32_t now, pd::HandbackFacts f, bool silent = false) {
        if (f.charger_test_busy) { busy_seen = true; busy_at = now; }
        else if (busy_seen && now - busy_at < kBusyGraceMs) f.charger_test_busy = true;
        if (!f.inline_mode) {
            if (prev_inline) off_since = now;
            prev_inline = false;
            owned_before = f.contract_owned;
            if (handed && !silent && now - off_since >= kGoneMs) handed = false;
            last = pd::HandbackVerdict::RefusedNotInline;
            return {false, last};
        }
        prev_inline = true;
        f.contract_owned = f.contract_owned || owned_before;
        f.handback_done = handed;
        const pd::HandbackVerdict v = pd::handback_verdict(f, true);
        const bool changed = v != last;
        last = v;
        return {changed, v};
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

// Firmware binder (src/core/handback.cpp), polled from the main loop. Armed by the Gate while the inline latch holds, or
// by the remote `pd handback --confirm` (Cmd::PdHandback) after pd::handback_verdict allowed it.
enum class Note : std::uint8_t { None, HandedBack };   // HandedBack: the Hard Reset went out (the Ui shows its toast)
void arm(std::uint32_t now);
// `ports_busy`: a run owns the ports (Ui::ports_busy: charger test, PD Spec, PD Stress, twin proof, loop probe, FC release).
Note poll(std::uint32_t now, bool ports_busy);
bool done();          // a hand-back was already armed this attach (a HandbackFacts input)
bool replug_hint();   // the far sink made no Request after the reset: "Replug for fast charge" on the Sink slice
bool contract_at_latch();   // the K2 owned a contract when the latch fired (the lab command's contract fact)

}  // namespace k2::handback
