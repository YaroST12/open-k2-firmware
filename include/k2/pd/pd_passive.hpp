// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Passive-mode policy, pure (host-tested in tests/test_pd_passive.cpp): when the partner is gone,
// and when the chip may ACK (Auto-CRC).
#pragma once
#include <cstdint>

#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_spec_timing.hpp"
#include "k2/core/strpack.hpp"

namespace k2::pd {

inline constexpr std::int32_t kDetachVbusMv = 3000;    // VBUS below this ...
inline constexpr std::uint32_t kDetachVbusMs = 1000;   // ... for this long is a detach
inline constexpr std::uint32_t kDetachCcMs = 500;      // no Rp on the active CC for this long is a detach

inline constexpr std::uint32_t kDetachSinkMs = 500;   // inline: no sink Rd on the active CC for this long
inline constexpr std::int32_t kSinkBandCenterMv = 1500, kSinkBandMv = 700;  // inline sink-present band
inline constexpr std::uint32_t kRdHoldMs = kRdOffGapMs;   // Rd off after a detach: the charger sees an open line (the shared gap)
// A Hard Reset (either side) takes VBUS to vSafe0V on purpose and brings it back: tPSHardReset + tSafe0V to get there, tSrcRecover
// dark (the EPR maximum: a reset that leaves EPR mode) and tSrcTurnOn back up (derived, 2385 ms). VBUS low inside this window is
// the reset, not a detach; the 1 s rule alone fired inside a reset within spec (Anker IQ4: ~0.93 s under 3 V, hardware 2026-11-14).
inline constexpr std::uint32_t kHardResetVbusMaskMs =
    spec::kPsHardResetMaxMs + spec::kSafe0VMs + spec::kSrcRecoverEprMaxMs + spec::kSrcTurnOnMs;
// The same window with the normal tSrcRecover (derived, 1960 ms): a source still dark after it did not come back on its own.
inline constexpr std::uint32_t kHrBackMs =
    spec::kPsHardResetMaxMs + spec::kSafe0VMs + spec::kSrcRecoverMaxMs + spec::kSrcTurnOnMs;

// A real sink's Rd on the active line, measured with none of our own Rd on it: the voltage sits near
// 1.5 V (Rp 80 uA into 5.1 k = 0.4 V .. 3 A Rp 330 uA = 1.7 V), open Rp rises to the rail. Unknown (-1)
// counts as present: a missing measurement is never a reason to detach.
constexpr bool sink_present(std::int32_t cc_mv) {
    if (cc_mv < 0) return true;
    const std::int32_t d = cc_mv - kSinkBandCenterMv;
    return (d < 0 ? -d : d) <= kSinkBandMv;
}
// Inline, is the far sink still there? A load only it can draw (pd::Link::inline_load) proves it whatever the line reads: on an A-to-C
// cable the Rp hangs on VBUS, so the level follows it (0.45 V at 5.3 V, 0.80 V at 8.6 V) and crosses the band's edge at full load.
// The band itself stays: under it is also where the line goes when the port cuts VBUS at a real unplug.
constexpr bool sink_here(bool inline_on, bool inline_load, std::int32_t cc_mv) {
    return !inline_on || inline_load || sink_present(cc_mv);
}

enum class DetachReason : std::uint8_t { None, Vbus, Cc, Sink };
inline const char* detach_reason_name(DetachReason r) {
    switch (r) {
        case DetachReason::Vbus: return K2_P("VBUS low");
        case DetachReason::Cc: return K2_P("no Rp on the active line");
        case DetachReason::Sink: return K2_P("the sink left (inline)");
        default: return "none";
    }
}

// Rd stays off for kRdHoldMs after a detach.
class RdHold {
public:
    void start(std::uint32_t now) { until_ = now + kRdHoldMs; on_ = true; }
    void cancel() { on_ = false; }
    // True once, when the hold has run out: the caller puts Rd back then, whatever the scan found.
    bool take_expiry(std::uint32_t now) {
        if (!on_ || held(now)) return false;
        on_ = false;
        return true;
    }
    bool held(std::uint32_t now) const {
        const std::int32_t left = std::int32_t(until_ - now);
        return on_ && left > 0 && left <= std::int32_t(kRdHoldMs);   // a clock that went backwards is not a hold
    }
private:
    bool on_ = false;
    std::uint32_t until_ = 0;
};

// Passive detach: VBUS below 3.0 V for 1 s, or the CC line gone for 500 ms. After hard_reset() the VBUS rule waits out
// kHardResetVbusMaskMs (the CC rule does not: a real unplug during the reset still counts).
class DetachTracker {
public:
    void reset() { *this = DetachTracker{}; }
    // A Hard Reset went out or came in on the K2's own link: VBUS is unknown for the detach rule until the window is over, and a
    // low VBUS already being timed starts over (the reset owns that dark time).
    void hard_reset(std::uint32_t now) { hr_ = true; hr_at_ = now; vbus_low_ = false; }
    // `vbus_mv` < 0 means unknown (ignored). Returns true once when the partner is gone; call
    // reset() when attached again.
    // `sink_ok` is false only while inline and nothing shows the sink (sink_here()).
    bool update(std::uint32_t now, std::int32_t vbus_mv, bool cc_present, bool sink_ok = true) {
        if (hr_) {
            if (now - hr_at_ < kHardResetVbusMaskMs) vbus_mv = -1;
            else hr_ = false;
        }
        if (vbus_mv >= kDetachVbusMv) vbus_seen_ = true;
        // Only a VBUS that was there and went away counts: a reading that never reached 3 V may belong
        // to the other port (or an unpowered probe) while the partner on this one is alive.
        if (vbus_seen_ && vbus_mv >= 0 && vbus_mv < kDetachVbusMv) {
            if (!vbus_low_) { vbus_low_ = true; vbus_since_ = now; }
        } else if (vbus_mv >= 0) {
            vbus_low_ = false;
        }
        if (!cc_present) {
            if (!cc_gone_) { cc_gone_ = true; cc_since_ = now; }
        } else {
            cc_gone_ = false;
        }
        if (!sink_ok && sink_seen_) {
            if (!sink_gone_) { sink_gone_ = true; sink_since_ = now; }
        } else {
            sink_gone_ = false;
        }
        if (vbus_low_ && now - vbus_since_ >= kDetachVbusMs) { reason_ = DetachReason::Vbus; return true; }
        if (cc_gone_ && now - cc_since_ >= kDetachCcMs) { reason_ = DetachReason::Cc; return true; }
        if (sink_gone_ && now - sink_since_ >= kDetachSinkMs) { reason_ = DetachReason::Sink; return true; }
        return false;
    }
    DetachReason reason() const { return reason_; }
    bool vbus_seen() const { return vbus_seen_; }
    // A real sink reading (known CC level inside the band) was taken while inline. The sink-gone timer
    // only runs after this: a line that never showed a sink (Rd not visible through the K2) is not a
    // sink that left.
    void sink_seen() { sink_seen_ = true; }
    bool sink_was_seen() const { return sink_seen_; }
    void inline_begin() { sink_seen_ = false; sink_gone_ = false; }
private:
    bool vbus_low_ = false, cc_gone_ = false, vbus_seen_ = false, sink_gone_ = false, sink_seen_ = false, hr_ = false;
    std::uint32_t vbus_since_ = 0, cc_since_ = 0, sink_since_ = 0, hr_at_ = 0;
    DetachReason reason_ = DetachReason::None;
};

// After the K2's own sink Hard Reset a bank may drop VBUS and fall asleep (DRP idle) instead of coming back, and then nothing is read.
// One Wake, once, when VBUS is still dark at the end of the reset window; a rail that came back, a tool or inline owner, or an
// unknown reading never gets one.
class HrRecovery {
public:
    enum class Act : std::uint8_t { None, Wake };
    void arm(std::uint32_t now, bool epr) { armed_ = true; due_ = now + (epr ? kHardResetVbusMaskMs : kHrBackMs); dropped_ = false; }
    void cancel() { armed_ = false; }
    bool armed() const { return armed_; }
    Act step(std::uint32_t now, std::int32_t vbus_mv, bool blocked) {
        if (!armed_) return Act::None;
        const bool dark = vbus_mv >= 0 && vbus_mv < kHrDarkMv;
        if (dark) dropped_ = true;
        else if (vbus_mv >= 0 && dropped_) { armed_ = false; return Act::None; }   // it came back
        if (std::int32_t(now - due_) < 0) return Act::None;
        armed_ = false;
        return dark && !blocked ? Act::Wake : Act::None;
    }
private:
    static constexpr std::int32_t kHrDarkMv = 1000;   // above vSafe0V with room: a source back on its way up is not dark
    bool armed_ K2_BSS_INIT(false), dropped_ K2_BSS_INIT(false);
    std::uint32_t due_ K2_BSS_INIT(0);
};

// `pd detach` (remote): the K2 takes its Rd and Ra off a source and keeps them off until `pd attach` or a run takes the Rd, the
// way a pulled cable looks to the charger. The values are the wire's result byte (Cmd::PdDetach).
enum class CmdDetach : std::uint8_t { Done, Already, Inline, Busy, SelfPowered, Pinned };
struct CmdDetachFacts {
    bool detached;       // already detached by this command
    bool inline_link;    // a sink behind the K2: inline, its Rd read, or a Request of its own seen
    bool busy;           // a run or a scan owns the ports
    bool pinned;         // a boot / lab pinned Rd
    bool self_powered;   // the K2 lives from the measured port (or that is not decided yet): the source's VBUS off is the K2 off
};
constexpr CmdDetach cmd_detach_verdict(const CmdDetachFacts& f) {
    return f.detached ? CmdDetach::Already : f.inline_link ? CmdDetach::Inline : f.busy ? CmdDetach::Busy
         : f.pinned ? CmdDetach::Pinned : f.self_powered ? CmdDetach::SelfPowered : CmdDetach::Done;
}
constexpr const char* cmd_detach_name(CmdDetach r) {
    return strpack::names<"?",
        strpack::Of<CmdDetach::Done, "detached">, strpack::Of<CmdDetach::Already, "already detached">,
        strpack::Of<CmdDetach::Inline, "a sink is inline">, strpack::Of<CmdDetach::Busy, "a run or scan owns the ports">,
        strpack::Of<CmdDetach::SelfPowered, "the K2 is powered from this port">, strpack::Of<CmdDetach::Pinned, "pinned Rd">>(r);
}

// Trigger gate, one for the wizard and the remote. A live sink on the far side already has a contract
// with the source: a Request from the K2 would renegotiate (or hard-reset) its supply, so no Request is
// transmitted while any of these holds.
enum class TriggerRefusal : std::uint8_t { None, Inline, SinkRd, ForeignRequest };
struct TriggerFacts {
    bool inline_mode;        // pd::Link decided a real sink is attached
    bool sink_rd_seen;       // a sink Rd was read on the far side of the K2
    bool foreign_request;    // a Request we did not send was sniffed in this session
};
constexpr TriggerRefusal can_trigger(const TriggerFacts& f) {
    return f.inline_mode ? TriggerRefusal::Inline : f.sink_rd_seen ? TriggerRefusal::SinkRd
         : f.foreign_request ? TriggerRefusal::ForeignRequest : TriggerRefusal::None;
}
constexpr const char* trigger_refusal_name(TriggerRefusal r) {
    switch (r) {
        case TriggerRefusal::Inline: return K2_P("link inline");
        case TriggerRefusal::SinkRd: return K2_P("sink Rd on the other port");
        case TriggerRefusal::ForeignRequest: return K2_P("request from another sink");
        case TriggerRefusal::None: break;
    }
    return "none";
}

// Lab-only over-load gate for the remote's `pd request ... --over-load` (never the UI, never the
// charger test): let the K2 send its Request while a sink sits behind it, but only while that sink
// stays a passive load - it showed its Rd and sent no PD message this attach. The facts come from
// the one existing foreign-evidence tracking (pd::Link's inline latch, the sink Rd read while inline,
// fusb302's far-sink records); the gate adds no second tracker.
struct OverLoadFacts {
    bool far_sink;        // a sink sits behind the K2 this attach (inline latch, or a foreign Request)
    bool far_pd_message;  // that sink sent a PD message this attach (a Request we did not send, any of its control
                          // messages - GoodCRC, Get_Source_Cap -, its Sink_Capabilities / VDMs)
};
// Allowed only with a far sink attached and silent on PD this attach; refused with no far sink
// and refused after any far PD message.
constexpr bool over_load_allowed(const OverLoadFacts& f) { return f.far_sink && !f.far_pd_message; }

// The flag rule in front of that gate. Over-load puts a Request on a live sink's supply, so above 5 V it needs
// BOTH flags (`--over-load --confirm`, like `pd reset --inline --confirm`). The confirm rule is judged BEFORE the
// trigger refusal: the refused-attach branch used to return without ever looking at it, so an unconfirmed
// `--over-load` above 5 V went straight to the far-sink gate and was sent.
enum class OverLoadVerdict : std::uint8_t { NotRequested, NeedConfirm, Proceed };
constexpr OverLoadVerdict over_load_verdict(bool flag_over_load, bool above_5v, bool flag_confirm) {
    if (!flag_over_load) return OverLoadVerdict::NotRequested;
    if (above_5v && !flag_confirm) return OverLoadVerdict::NeedConfirm;
    return OverLoadVerdict::Proceed;
}

// The lab-only inline Hard Reset (`k2_remote.py pd reset --inline --confirm`, ROADMAP 2026-11-10, connection
// matrix P4): a Hard Reset while a live sink is attached cuts that sink's supply, so it is refused inline by
// default; the lab override sends exactly ONE in that state, to watch the far sink renegotiate (P4: the phone
// then negotiated PPS itself). Same lab gating shape as --over-load: refused while a charger test runs (a run
// owns the link), and it needs BOTH flags - `--inline` alone is a NeedConfirm, `--confirm` alone is no override.
// Never reachable from the UI, the shell or the charger test: only the remote `pd reset` subparser carries the
// flags (payload flag byte on Cmd::PdReset, kPdFlagResetInline).
enum class LabResetVerdict : std::uint8_t { Allowed, RefusedBusy, NeedConfirm, RefusedInline };
struct LabResetFacts {
    bool charger_test_busy;   // a charger-test run owns the link: lab ops are refused during it
    bool inline_mode;         // pd::Link latched a real sink behind the K2
    bool trigger_refusal;     // can_trigger() != None (a sink Rd or a foreign Request on the wire)
};
constexpr LabResetVerdict lab_reset_verdict(const LabResetFacts& f, bool flag_inline, bool flag_confirm) {
    if (f.charger_test_busy) return LabResetVerdict::RefusedBusy;                 // the run owns the link, flags or not
    if (flag_inline && !flag_confirm) return LabResetVerdict::NeedConfirm;        // the lab op needs both flags
    if ((f.inline_mode || f.trigger_refusal) && !(flag_inline && flag_confirm)) return LabResetVerdict::RefusedInline;  // as today
    return LabResetVerdict::Allowed;
}

// `pd attach` (remote only): takes the single Rd and asks the source for a contract. It follows the same two
// rules as every other way of putting voltage on the output: nothing above 5 V without the confirm flag (the
// wire flag `pd request` already uses), and no Rd / no TX while a sink sits behind the K2. A refused attach
// does nothing at all - no Rd, no TX, and no re-attach under a live link.
constexpr std::uint16_t kAttachDefaultMv = 5000;        // no target given: the safe 5 V contract
constexpr std::uint16_t attach_target_mv(std::uint16_t requested_mv) {
    return requested_mv == 0 ? kAttachDefaultMv : requested_mv;
}
enum class AttachVerdict : std::uint8_t { Allowed, RefusedBusy, RefusedInline, NeedConfirm };
struct AttachFacts {
    bool ports_busy;          // a charger-test run or an FC release owns the ports
    bool inline_mode;         // pd::Link latched a real sink behind the K2
    bool trigger_refusal;     // can_trigger() != None (a sink Rd or a foreign Request on the wire)
};
constexpr AttachVerdict attach_verdict(const AttachFacts& f, std::uint16_t target_mv, bool flag_confirm) {
    if (f.ports_busy) return AttachVerdict::RefusedBusy;                                   // the run owns the link
    if (f.inline_mode || f.trigger_refusal) return AttachVerdict::RefusedInline;           // no Rd, no TX, flag or not
    if (attach_target_mv(target_mv) > kAttachDefaultMv && !flag_confirm) return AttachVerdict::NeedConfirm;
    return AttachVerdict::Allowed;
}

// What an allowed attach does first. The only question is whether a capability list exists: with none, the K2 has no
// contract to pick from and must present Rd so the source sends one. It is NOT decided by the active-CC line: the
// passive boot already watches a waiting charger's Rp (line active, list empty), and that case must present Rd too
// (hardware 2026-11-11: "no suitable PDO" and no attach).
enum class AttachStep : std::uint8_t { PresentRd, SelectPdo };
constexpr AttachStep attach_step(bool caps_valid, std::uint8_t num_pdos) {
    return caps_valid && num_pdos != 0 ? AttachStep::SelectPdo : AttachStep::PresentRd;
}

// The hand-back (ROADMAP 2026-11-10 "An inline latch leaves the far sink on Type-C current"): hand the contract back
// with ONE Hard Reset - allowed only when the K2 owns an explicit contract (self-hold, a request) while a sink is
// latched inline, the far sink sent no Request of its own this attach, and no hand-back was done this attach yet;
// refused while a run owns the link. Automatic while the inline latch holds (k2::handback::Gate, confirm implied; user
// decision 2026-12-13); the lab `k2_remote.py pd handback --confirm` asks the same table with --confirm required.
// After the hand-back's Hard Reset the K2 stays silent (no Rd, no self-hold, no Request) until a detach this long after the
// reset: the reset's own VBUS gap (~1.5 s) is no detach. Also how long the inline latch must stay off for a new attach.
inline constexpr std::uint32_t kHandbackQuietMs = 5000;
enum class HandbackVerdict : std::uint8_t {
    Allowed, RefusedBusy, NeedConfirm, RefusedNotInline, RefusedNoContract, RefusedFarRequest, RefusedAgain
};
struct HandbackFacts {
    bool charger_test_busy;   // a charger-test run owns the link: lab ops are refused during it
    bool inline_mode;         // pd::Link latched a real sink behind the K2
    bool contract_owned;      // the K2 holds an explicit contract (self-hold or a request: sink Ready / held)
    bool far_request_seen;    // a foreign Request this attach (fusb302::far_sink_seen())
    bool handback_done;       // a hand-back was already done this attach
};
constexpr HandbackVerdict handback_verdict(const HandbackFacts& f, bool flag_confirm) {
    if (f.charger_test_busy) return HandbackVerdict::RefusedBusy;
    if (!flag_confirm) return HandbackVerdict::NeedConfirm;
    if (!f.inline_mode) return HandbackVerdict::RefusedNotInline;
    if (!f.contract_owned) return HandbackVerdict::RefusedNoContract;   // nothing to hand back
    if (f.far_request_seen) return HandbackVerdict::RefusedFarRequest;   // the far end already has its own contract
    if (f.handback_done) return HandbackVerdict::RefusedAgain;           // one hand-back per attach
    return HandbackVerdict::Allowed;
}
constexpr const char* handback_verdict_name(HandbackVerdict v) {
    return strpack::names<"?",
        strpack::Of<HandbackVerdict::Allowed, "allowed">,
        strpack::Of<HandbackVerdict::RefusedBusy, "protocol scan running">,
        strpack::Of<HandbackVerdict::NeedConfirm, "confirm needed">,
        strpack::Of<HandbackVerdict::RefusedNotInline, "not inline">,
        strpack::Of<HandbackVerdict::RefusedNoContract, "no contract owned">,
        strpack::Of<HandbackVerdict::RefusedFarRequest, "far sink Request seen this attach">,
        strpack::Of<HandbackVerdict::RefusedAgain, "already handed back this attach">>(v);
}

// Type-C current advertised by the source's Rp, from the FUSB302 BC_LVL (STATUS0 bits 1:0):
// 1 = default USB (500 mA), 2 = 1.5 A, 3 = 3 A. With a Rd on the line the level reads from the
// Rp/Rd divider, so callers keep the highest level seen since attach.
constexpr std::uint32_t typec_ma(std::uint8_t bc_lvl) {
    return bc_lvl == 1 ? 500 : bc_lvl == 2 ? 1500 : bc_lvl == 3 ? 3000 : 0;
}
// A source alone that sent no PD traffic at all this long after attach is a plain Type-C source.
inline constexpr std::uint32_t kTypeCOnlyMs = 3000;
// Advertised current of a Type-C-only source, 0 while it may still be a PD source (or not a source).
// Never while inline (a sink holds a contract, the caps went by before the K2 listened) and never once any
// PD message was seen this session: that source speaks PD, its caps were just missed.
inline std::uint32_t typec_only_ma(std::uint32_t attach_age_ms, bool caps_fresh, std::uint8_t bc_max,
                                   bool inline_mode = false, bool pd_traffic = false) {
    if (caps_fresh || inline_mode || pd_traffic || attach_age_ms < kTypeCOnlyMs) return 0;
    return typec_ma(bc_max);
}

// Auto-CRC is on only while an active operation runs (trigger, Identify, Get_Source_Cap,
// e-marker scan) and for a short linger after it, so the reply to the last message is still ACKed.
inline constexpr std::uint32_t kCrcLingerMs = 300;

class AutoCrcGate {
public:
    // `busy`: an active operation needs the chip to ACK. Returns the wanted Auto-CRC state.
    bool update(std::uint32_t now, bool busy) {
        if (busy) { on_ = true; busy_at_ = now; }
        else if (on_ && now - busy_at_ >= kCrcLingerMs) on_ = false;
        return on_;
    }
    bool on() const { return on_; }
    void reset() { on_ = false; }
private:
    bool on_ = false;
    std::uint32_t busy_at_ = 0;
};

// What keeps the chip fully active (Rd, Auto-CRC on, answers every message): the whole trigger
// contract, not only the message in flight. The driver returns to passive only when none is set and
// the linger has run out, or on detach.
// Two questions, two answers (k2/rd-release, hardware 2026-11-06: the armed e-marker spoof kept Rd on CC2 for good):
//   crc_demand: the chip must ACK (GoodCRC) what the partner sends. Everything below, the armed spoof included.
//   rd_demand:  the K2 acts as a sink and must look like one (Rd on the active line). The same set WITHOUT the spoof: the
//               spoof answers SOP' cable traffic, which is not a sink and needs no Rd.
struct CrcDemand {
    bool sink_active = false;   // the sink engine is negotiating, or holds a contract that is still in use (see ContractLinger)
    bool sink_held = false;     // a trigger contract is held (keep-alives, Ready state)
    bool ident = false;         // Identify is running
    bool getcap = false;        // a Get_Source_Cap is pending (or a VCONN swap runs)
    bool prep = false;          // a trigger is preparing (re-announce)
    bool run_start = false;     // a run start presents Rd (charger test START): the source's caps need a GoodCRC
    bool spoof = false;         // the e-marker spoof is armed: SOP' needs our GoodCRC, nothing else
    // A self-powered K2 (a key-mode or inherited Rd pin, see pd::self_hold_wanted) lives on the source it is attached to: it is
    // a sink from the attach on, so the source's caps are GoodCRC'd (a source that is never answered gives the attach up after
    // 7-10 s, OnePlus 120W 2026-11-06) and its 5 V contract is never lingered out. The Rd is the pinned one anyway.
    bool self_hold = false;
};
constexpr bool rd_demand(const CrcDemand& d) {
    return d.sink_active || d.sink_held || d.ident || d.getcap || d.prep || d.run_start || d.self_hold;
}
constexpr bool crc_demand(const CrcDemand& d) { return rd_demand(d) || d.spoof; }
// The armed spoof's demand: inline only inside the run's window, else only while the K2 presents an Rd of its own. A charger
// attaches to an Rd, so with none of ours its attach and its SOP' cable query belong to a sink behind the K2, also in the
// ~170 ms before the link latches inline (load or Request; OnePlus 15 inline, 2026-11-29).
constexpr bool spoof_demand(bool hook, bool inline_now, bool window, bool own_rd) { return hook && (inline_now ? window : own_rd); }

// A contract nobody holds (Ready at 5 V after `pd release`, after a run, after a re-read on a contract that was already
// there) keeps the sink "active" for this long after the last thing that used it, then the driver forgets it and Rd goes:
// the source sees the detach. Held contracts, negotiations in flight, Identify, Get_Source_Cap, a prepare and a run's own
// Rd are all "engaged" and never time out. Before this the Ready contract kept Rd and Auto-CRC until a reboot.
inline constexpr std::uint32_t kSinkIdleLingerMs = 30000;
// A charger may list in two steps (`two-step-list`: a UGREEN 65W adds its AVS offer about 0.4 s after the attach): a list that
// has stood this long is the whole one (the twin live proof, a followed request).
inline constexpr std::uint32_t kListGrowMs = 500;
// A page with a PD stage open on the contract (Trigger's Value / Confirm / Live) touches it on every update: while fresh the
// contract counts as engaged, so the linger cannot drop Rd under the user (hw-1205: the woken list aged out at Confirm).
inline constexpr std::uint32_t kInUseMs = 1000;   // a few page ticks: a page that stops updating lets the linger run again
class InUse {
public:
    void touch(std::uint32_t now) { at_ = now; seen_ = true; }
    bool fresh(std::uint32_t now) const { return seen_ && now - at_ < kInUseMs; }
    void reset() { seen_ = false; }
private:
    bool seen_ = false;
    std::uint32_t at_ = 0;
};

class ContractLinger {
public:
    // `engaged`: anything but a bare contract in use. True while the contract still counts: engaged, or within the
    // linger after the last engaged pass. Never engaged = never counts.
    bool update(std::uint32_t now, bool engaged) {
        if (engaged) { at_ = now; seen_ = true; return true; }
        return seen_ && now - at_ < kSinkIdleLingerMs;
    }
    void reset() { seen_ = false; }
private:
    bool seen_ = false;
    std::uint32_t at_ = 0;
};

// A charger whose Source_Capabilities went unanswered while Auto-CRC was off stops announcing and
// ignores a Request. The prepare cycles the CC lines (the source restarts and re-sends its caps, now
// ACKed) and sends the Request 5 ms after those caps.
inline constexpr std::uint32_t kPrepOpenMs = 150;        // CC lines open: the source sees a detach
inline constexpr std::uint32_t kPrepWaitCapsMs = 2500;   // wait for the re-announce (Anker A2343: ~1.5-2 s after the detach), then send anyway
inline constexpr std::uint32_t kPrepRetryOpenMs = 400;  // second, longer open when the first brought no caps back
inline constexpr std::uint32_t kPrepRequestDelayMs = 5;  // the request goes out ~5 ms after the caps

class TriggerPrep {
public:
    enum class Act : std::uint8_t { None, OpenCc, CloseCc, Send, Answer };   // Answer: a Send that answers the caps just in
    // `caps_acked`: the caps on hand were received with Auto-CRC on, so the source is in a live PD state.
    void start(std::uint32_t now, std::uint32_t caps_count, bool caps_acked) {
        t0_ = now;
        count0_ = caps_count;
        step_ = caps_acked ? Step::Send : Step::Open;
        opened_ = false;
        retried_ = false;
    }
    void abort() { step_ = Step::Idle; }
    bool active() const { return step_ != Step::Idle; }
    // Auto-CRC is wanted from the CC close on (and for the immediate send), not while the lines are open.
    bool crc_wanted() const { return step_ == Step::Wait || step_ == Step::Delay || step_ == Step::Send; }
    Act tick(std::uint32_t now, std::uint32_t caps_count) {
        switch (step_) {
        case Step::Idle: return Act::None;
        case Step::Send: step_ = Step::Idle; return Act::Send;
        case Step::Open:
            if (!opened_) { opened_ = true; return Act::OpenCc; }
            if (now - t0_ >= (retried_ ? kPrepRetryOpenMs : kPrepOpenMs)) { step_ = Step::Wait; t1_ = now; return Act::CloseCc; }
            return Act::None;
        case Step::Wait:
            if (caps_count != count0_) { step_ = Step::Delay; t1_ = now; }
            else if (now - t1_ >= kPrepWaitCapsMs) {
                if (!retried_) { retried_ = true; opened_ = false; t0_ = now; step_ = Step::Open; return Act::None; }
                step_ = Step::Idle; return Act::Send;
            }
            return Act::None;
        case Step::Delay:
            if (now - t1_ >= kPrepRequestDelayMs) { step_ = Step::Idle; return Act::Answer; }
            return Act::None;
        }
        return Act::None;
    }
private:
    enum class Step : std::uint8_t { Idle, Open, Wait, Delay, Send };
    Step step_ = Step::Idle;
    bool opened_ = false;
    bool retried_ = false;
    std::uint32_t t0_ = 0, t1_ = 0, count0_ = 0;
};

// Attach sessions. The id changes on every attach and every detach; Source_Capabilities belong to
// the session they arrived in. A Request needs caps of the current session: after a detach and a
// re-scan the old list may still sit in memory, but nobody ever offered it to this attach.
class CapsSession {
public:
    void attach() { ++id_; caps_id_ = 0; }
    void detach() { ++id_; caps_id_ = 0; }
    void caps_rx() { caps_id_ = id_; }
    bool fresh() const { return caps_id_ != 0 && caps_id_ == id_; }
    std::uint32_t id() const { return id_; }
private:
    std::uint32_t id_ = 0, caps_id_ = 0;
};

}  // namespace k2::pd
