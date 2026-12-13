// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The hand-back binder: the pure Gate and Seq (include/k2/core/handback.hpp) over the volume, the FUSB302 and the main
// loop. Armed automatically while the inline latch holds (user decision 2026-12-13: the one inline TX the K2 makes on its
// own) or by the remote `pd handback --confirm` (Cmd::PdHandback, src/core/remote.cpp); never from the shell or a run.
#include "k2/core/handback.hpp"
#include "k2/core/log.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/fusb302.hpp"

namespace k2::handback {
namespace {
Seq g_seq;
Gate g_gate;

pd::HandbackFacts facts(bool busy) {
    const pd::SinkStatus& sk = fusb302::sink_status();
    return {busy, fusb302::inline_mode(), sk.state == pd::SinkState::Ready || sk.held, fusb302::far_sink_seen(), false};
}
}  // namespace

void arm(std::uint32_t now) {
    g_gate.mark();
    g_seq.arm(now, fusb302::contract().requests);
    K2LOG("[LINK] handback armed: waiting for /rd.rec to be gone (present=%d)\n",
          fs::instance().exists(rdintent::kPath) ? 1 : 0);
}

bool done() { return g_gate.handed; }
bool contract_at_latch() { return g_gate.prev_inline && g_gate.owned_before; }
bool replug_hint() { return g_seq.replug_hint && g_gate.handed; }

Note poll(std::uint32_t now, bool ports_busy) {
    const pd::HandbackFacts f = facts(ports_busy);
    const Gate::Edge e = g_gate.tick(now, f, fusb302::handback_silent());
    if (!g_gate.handed) g_seq.replug_hint = false;   // the far sink left: its hint goes with it
    if (e.changed)   // one line per new verdict while latched, not per pass
        K2LOG("[LINK] handback auto: verdict=%s (busy=%d contract=%d far_req=%d done=%d)\n", pd::handback_verdict_name(e.verdict),
              int(f.charger_test_busy), int(f.contract_owned), int(f.far_request_seen), int(g_gate.handed));
    if (e.verdict == pd::HandbackVerdict::Allowed) arm(now);   // level: the first pass it is allowed (then RefusedAgain)
    if (g_seq.step == Step::Idle && !g_seq.replug_hint) return Note::None;
    const bool present = g_seq.step == Step::WaitRecord && fs::instance().exists(rdintent::kPath);
    const pd::Contract& c = fusb302::contract();
    const Ev ev = g_seq.poll(now, present, c.requests, c.mv,
                            [] { fusb302::rd_for_run(false); },              // (2) drop the Rd (inline already holds SWITCHES0 at no-Rd)
                            [] { return fusb302::sink_hard_reset(true); },  // (3) the one Hard Reset, the inline driver path
                            f.inline_mode);
    switch (ev) {
    case Ev::RecordGone:
        fusb302::handback_silence();   // silent for the rest of the attach, whatever the latch does
        K2LOG("[LINK] handback: /rd.rec gone after %u ms, Rd dropped, hard reset sent\n", unsigned(now - g_seq.t0));
        return Note::HandedBack;
    case Ev::ResetRefused:
        K2LOG("[LINK] handback: the driver refused the hard reset\n");
        break;
    case Ev::RecordTimeout:
        K2LOG("[LINK] handback aborted: /rd.rec still present after %u ms, no reset sent\n", unsigned(now - g_seq.t0));
        break;
    case Ev::SinkLeft:
        K2LOG("[LINK] handback aborted: the far sink left before the reset, none sent\n");
        break;
    case Ev::Result:
        if (g_seq.far_max_mv)
            K2LOG("[LINK] handback result: far sink highest Request %u mV\n", unsigned(g_seq.far_max_mv));
        else
            K2LOG("[LINK] handback result: no Request: Type-C current\n");
        break;
    case Ev::None:
        break;
    }
    return Note::None;
}

}  // namespace k2::handback
