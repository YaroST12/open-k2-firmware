// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check engine: a pure state machine that runs the no-load spec checks against a live PD source and judges each
// measurement against its spec limit (result.hpp). It never touches hardware: the Env seam is the only way out (the firmware binds it
// to fusb302::sink_request, the transition capture and friends, so the sink's own guards - TX-OK gate, monitor ceiling, one Request at
// a time - always apply). poll(now_ms) runs from the main loop. Host-tested in tests/test_pdspec_engine.cpp with a fake Env.
//
// Families, in run order, each one ending back at a 5 V contract (the shared restore):
//   Transitions  every ordered pair of fixed levels (plan.hpp walk): Accept / PS_RDY timing, VBUS start, PS_RDY in band, rise and
//                fall time, overshoot, settled accuracy. Down-steps carry the PS_RDY-early and fall-time checks (no load: the
//                source's own discharge).
//   Pps          the programmable sweep (PPS APDOs, then the SPR AVS APDO; plan.hpp Sweep): per window steps of 20 / 100 / 500 mV
//                (AVS 100 / 500 / 1000 mV) up to the maximum and back, then the two slams. Monotonic, accuracy, in band and
//                PS_RDY within tPpsSrcTrans* / tAvsSrcTrans*, overshoot (vPpsValid / vAvsValid), transient; Get_PPS_Status at the
//                top and the end of every PPS pass.
//   PpsKeepAlive a PPS contract with the sink's keep-alive silenced: when does the source Hard Reset.
//   EprKeepAlive the same in EPR mode (needs EPR, the cable proof and an EPR fixed level at or below the cap, from the live or the EPR list).
//   HardReset    the K2 Hard Resets the top fixed level: VBUS to vSafe0V, off time, turn-on, first capabilities.
//   Detach       the K2 takes its Rd away at the top fixed level: VBUS to vSafe0V (the bleeder), then Rd back and a 5 V contract.
//
// Safety: only advertised levels at or below the monitor ceiling, through the sink's guards; a measured VBUS above the ceiling + 5 %,
// a load on the output, an inline link or a source that does not come back stop the run; every stop silences nothing, keeps the Rd on
// and releases to 5 V (finish()). The keep-alive silence is also bounded by the sink itself (k2/pd/pd_sink.hpp).
#pragma once

#include <array>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <span>

#include "k2/core/strpack.hpp"
#include "k2/pd/caps_ask.hpp"
#include "k2/pd/caps_sane.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/prog_track.hpp"
#include "k2/pd/pd_spec_timing.hpp"
#include "k2/pdspec/analyze.hpp"
#include "k2/pdspec/list_epoch.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/pdspec/prog_judge.hpp"
#include "k2/pdspec/result.hpp"
#include "k2/pdspec/toggle.hpp"

namespace k2 { class PdSpecSession; }

namespace k2::pdspec {

// The fixed transitions and the programmable passes share one record pool (RAM: the K2_PDSPEC build's stack budget). The Transitions
// family runs first and fills it from the front; the passes follow its last record. Fixed levels and programmable windows both come
// from SPR positions 1..7 (plan.hpp scan) plus at most one EPR node, so the largest mix is 7 SPR + 1 EPR fixed levels: 56 transitions
// and no pass. Every APDO takes a fixed level's place, and 4 passes (112 B) fit where its 2n transitions (40n B) were.
constexpr std::size_t pool_need(std::size_t spr_fixed, std::size_t prog, bool epr) {
    const std::size_t n = spr_fixed + (epr ? 1 : 0);
    return (n > 1 ? n * (n - 1) : 0) * sizeof(TransRec) + prog * kClasses * sizeof(PassRec);
}
inline constexpr std::size_t kPoolBytes = pool_need(kMaxNodes - 1, 0, true);

// The toggle map and P55's up/down compare (RAM the main loop's stack would otherwise lose): lent like the record pool, from the same
// buffer's bytes past kPoolBytes (Env::probe_pool). kUdLevels: per request on a 100 mV grid from the pass's lowest one, the up leg's
// residual less the pass's first, in 5 bits (+-15 units of 10 mV, AVS 20 mV: a +90 mV high up leg is kept whole; 0 = none, value + 16);
// 224 cover a 22.3 V window (EPR AVS from 15 V to 36 V). One byte past the cells: a cell is read as the 16 bits it starts in.
inline constexpr std::size_t kUdLevels = 224;
inline constexpr unsigned kUdBits = 5;
// The probe stage's variables (Engine::probe_*; the stage itself, Engine::pr_, stays: probe_stage() reads it before a start).
struct ProbeVars {
    bool acc = false;               // the probe level in flight got its Accept
    bool judge = false;             // ... and is an entry / handoff move (T60 / T70)
    bool reask = false;             // ... the same Request again: its level is the reference of the first one (kEnLanded)
    bool ud_based = false;          // P55: the pass's first residual is in ud_base
    std::uint8_t resumes = 0;       // the resets of the pass in flight
    std::uint8_t k = 0, k2 = 0;     // entry: the window; handoff: the pair; window probes: w_
    std::uint8_t i = 0, n = 0;      // the step within the item, and the items done in the stage (per-window caps)
    std::int16_t ud_base = 0;       // P55's up/down compare (the levels in ProbeState::ud): the pass's first residual, its lowest request
    std::uint16_t ud_lo = 0;
    std::int32_t bits = 0;          // the move's kEn* bits so far
    std::int32_t first = 0;         // the level the move's first PS_RDY gave
    std::int32_t c = 0;             // zoom: the level it centres on; revisit: the level; backlash: the centre
    std::int32_t lo = 0, hi = 0;    // backlash: the lowest and highest level read at the centre
    std::uint32_t t1 = 0, settle = 0, dwell = 0;
    std::int32_t sum = 0, ns = 0;
};
// The result matrix rides here too: like the record pool it lives as long as the result (2026-12-11: 312 B of .bss back to the PSP).
struct ProbeState {
    ToggleDetector det{};
    ToggleMap tmap{};
    SpanList spans{};
    std::array<std::uint8_t, (kUdLevels * kUdBits + 7) / 8 + 1> ud{};
    ProbeVars v{};
    Matrix mx{};
};
inline constexpr std::size_t kProbeBytes = sizeof(ProbeState);
static_assert(alignof(ProbeState) <= 4, "lent from an int16_t buffer aligned to 4");
constexpr bool pool_fits_every_list() {
    for (std::size_t s = 1; s <= kMaxNodes - 1; ++s)
        for (std::size_t p = 0; s + p <= kMaxNodes - 1 && p <= kMaxProg; ++p)
            for (const bool e : {false, true})
                if (pool_need(s, p, e) > kPoolBytes) return false;
    return true;
}
static_assert(pool_fits_every_list(), "the record pool holds the transitions and passes of every SPR list");
constexpr bool pool_wire_fits_blob() {
    for (std::size_t s = 1; s <= kMaxNodes - 1; ++s)
        for (std::size_t p = 0; s + p <= kMaxNodes - 1 && p <= kMaxProg; ++p)
            for (const bool e : {false, true}) {
                const std::size_t n = s + (e ? 1 : 0);
                if ((n > 1 ? n * (n - 1) : 0) * kTransBytes + p * kClasses * kPassBytes > kMaxRecBytes) return false;
            }
    return true;
}
static_assert(pool_wire_fits_blob(), "the blob's record bytes (kMaxRecBytes) hold every pool on the wire");

struct Snapshot {
    bool attached = false;        // a PD source with valid Source_Capabilities is on the line
    bool inline_link = false;     // a sink sits behind the K2: nothing may be sent
    bool self_powered = false;    // VBUS is the K2's own supply (or a boot-pinned Rd)
    pd::SinkState state = pd::SinkState::Idle;
    pd::SinkResult result = pd::SinkResult::None;
    std::uint8_t pos = 0;
    std::uint16_t mv = 0;
    bool epr_mode = false;
    std::uint8_t epr_fail = 0;    // the last EPR_Mode Enter Failed's reason (0 = none since the last Enter)
    std::uint32_t req_us = 0, accept_us = 0, ps_rdy_us = 0;   // the sink's edge stamps, bit 0 set when real
    std::uint32_t accept_at = 0, ps_rdy_at = 0;               // the sink's ms stamps
    std::uint32_t hard_resets = 0, source_hard_resets = 0;    // K2-sent / source-sent
    std::uint16_t rejects_rx = 0, waits_rx = 0;               // Reject / Wait received, saturating counts
    std::uint16_t sce_refusals = 0;                           // Not_Supported answers to Get_Source_Cap_Extended (saturating count)
    std::uint32_t epr_ka_at = 0;                              // the sink's ms stamp of its last EPR_KeepAlive (0 = none yet)
    std::uint32_t caps_rx = 0;
    // The sink's last Get_PPS_Status (pd::Sink::request_pps_status): its state, a sequence number bumped when an ask ends, the ask's
    // TX_START and the answer's RX edge (us, bit 0 set when real), and the raw PPSSDB fields.
    pd::PpsAsk pps_ask = pd::PpsAsk::None;
    std::uint8_t pps_seq = 0;
    std::uint32_t pps_ask_us = 0, pps_rx_us = 0;
    std::uint16_t pps_mv_raw = 0xFFFF;
    std::uint8_t pps_ma_raw = 0xFF, pps_flags = 0;
    std::int32_t vbus_mv = 0, ibus_ma = 0;
    std::uint32_t now_us = 0;
};

enum class Stop : std::uint8_t { None, Done, Cancelled, Overvoltage, Load, NoRecovery, Stuck, NoPd, Inline, Timeout, CapsChanged };
// What the run did about a Source_Capabilities it could not stand on (Env::on_caps): refused at START. A run that stops on the list
// later says so through Engine::caps_change() (result.hpp CapsChange).
enum class CapsEv : std::uint8_t { Refused };
// The guard that fired for a Stop::Overvoltage: site 1 = over the monitor ceiling + 5 %, 2 = over the step's limit for kOvPolls polls,
// 3 = a level that never settled below its limit; phase = the engine's phase then; the VBUS and the limit it was judged against.
struct OvWhere { std::uint8_t site = 0, phase = 0; std::uint16_t vbus_mv = 0, limit_mv = 0; };

constexpr const char* stop_name(Stop s) {
    return strpack::names<"?",
        strpack::Of<Stop::None, "running">, strpack::Of<Stop::Done, "done">, strpack::Of<Stop::Cancelled, "cancelled">,
        strpack::Of<Stop::Overvoltage, "VBUS over the limit">, strpack::Of<Stop::Load, "load on the output">,
        strpack::Of<Stop::NoRecovery, "source did not come back">, strpack::Of<Stop::Stuck, "step stuck">,
        strpack::Of<Stop::NoPd, "no PD contract">, strpack::Of<Stop::Inline, "link inline">,
        strpack::Of<Stop::Timeout, "run time cap">, strpack::Of<Stop::CapsChanged, "source list changed">>(s);
}

enum class StartResult : std::uint8_t { Ok, Busy, NoCaps, Inline, SelfPowered, NoMonitor, Running, BadCaps, NoCable };
constexpr const char* start_name(StartResult r) {
    return strpack::names<"?",
        strpack::Of<StartResult::Ok, "ok">, strpack::Of<StartResult::Busy, "ports busy">,
        strpack::Of<StartResult::NoCaps, "no PD source">, strpack::Of<StartResult::Inline, "link inline">,
        strpack::Of<StartResult::SelfPowered, "K2 powered by the charger">,
        strpack::Of<StartResult::NoMonitor, "no power monitor">, strpack::Of<StartResult::Running, "already running">,
        strpack::Of<StartResult::BadCaps, "bad source list">, strpack::Of<StartResult::NoCable, "cable not presented">>(r);
}

// Which keep-alive the sink holds back: one kind at a time, so an EPR contract keeps its EPR_KeepAlive while the PPS timeout is timed.
using Silence = pd::KaSilence;

enum class Family : std::uint8_t { Transitions, Pps, PpsKeepAlive, EprKeepAlive, HardReset, Detach, Count };
inline constexpr std::size_t kFamilies = static_cast<std::size_t>(Family::Count);
inline constexpr std::uint8_t kAllFamilies = (1u << kFamilies) - 1;   // the run units (the low bits of the family mask, result.hpp kFam*)
// The family-mask bits that select a run unit: the sweep runs when any of its windows (PPS, AVS, EPR AVS) is selected.
constexpr std::uint16_t unit_bits(Family f) {
    switch (f) {
        case Family::Transitions: return kFamFixed;
        case Family::Pps: return kFamPps | kFamAvs | kFamEprAvs;
        case Family::PpsKeepAlive: return kFamPpsTimeout;
        case Family::EprKeepAlive: return kFamEprTimeout;
        case Family::HardReset: return kFamReset;
        case Family::Detach: return kFamDetach;
        case Family::Count: break;
    }
    return 0;
}
constexpr const char* family_name(Family f) {
    switch (f) {
        case Family::Transitions: return K2_P("Transitions");
        case Family::Pps: return K2_P("PPS/AVS");
        case Family::PpsKeepAlive: return K2_P("PPS timeout");
        case Family::EprKeepAlive: return K2_P("EPR timeout");
        case Family::HardReset: return K2_P("Hard Reset");
        case Family::Detach: return K2_P("Detach");
        case Family::Count: break;
    }
    return "?";
}

// The main loop's longest stage over a window (us, its k2::stage::Id).
struct LoopStall {
    std::uint32_t us = 0;
    std::uint8_t stage = 0;
};

// The engine's seam. The firmware has one Env, the session, and calls it directly (no vtable); a host test derives its own and is
// called through the interface.
#ifdef __arm__
#define K2_ENV_VIRTUAL
#define K2_ENV_PURE
#define K2_ENV_OVERRIDE
using EnvT = PdSpecSession;
#else
#define K2_ENV_VIRTUAL virtual
#define K2_ENV_PURE = 0
#define K2_ENV_OVERRIDE override
using EnvT = class Env;
#endif

class Env {
public:
    K2_ENV_VIRTUAL Snapshot snapshot() K2_ENV_PURE;
    K2_ENV_VIRTUAL const pd::SourceCaps& caps() K2_ENV_PURE;
    K2_ENV_VIRTUAL std::uint32_t cap_mv() K2_ENV_PURE;                    // the monitor ceiling a request may ask for
    K2_ENV_VIRTUAL bool epr_proof() K2_ENV_PURE;                          // the cable proof EPR levels need
    // The EPR AVS APDO a Deep run met (kOptEprAvs): its position (0 = none) and the APDO, which the live list loses when the run leaves
    // EPR mode.
    K2_ENV_VIRTUAL std::uint8_t epr_avs(pd::Pdo& out) { (void)out; return 0; }
    K2_ENV_VIRTUAL pd::Err request(const pd::Choice& c) K2_ENV_PURE;      // the sink's own guards apply; Ok = queued
    K2_ENV_VIRTUAL void release() K2_ENV_PURE;                            // back to 5 V (PDO 1)
    K2_ENV_VIRTUAL bool hard_reset() K2_ENV_PURE;                         // a K2 Hard Reset on the wire; false = refused
    K2_ENV_VIRTUAL void rd_off(bool off) K2_ENV_PURE;                     // the detach gap: Rd away (true) / back as a fresh attach (false)
    K2_ENV_VIRTUAL void keepalive_silence(Silence s) K2_ENV_PURE;         // the sink holds that keep-alive back (bounded by the sink itself)
    K2_ENV_VIRTUAL pd::Err ask_pps_status() K2_ENV_PURE;                  // a Get_PPS_Status through the sink's guards; Ok = queued
    // The PDO order check: the source's Revision (valid = an RMDO was heard), one Get_Revision through the sink's guards (Ok = queued;
    // the default refuses) and the EPR list heard whole beside the live one (nullptr = none; never asked for here).
    K2_ENV_VIRTUAL pd::Revision source_revision() { return {}; }
    K2_ENV_VIRTUAL pd::Err ask_revision() { return pd::Err::NoCaps; }
    K2_ENV_VIRTUAL const pd::SourceCaps* epr_list() { return nullptr; }
    // The caps power rules: Source_Capabilities_Extended's SPR / EPR PDP (0 = not read) and whether the source saw a 5 A cable.
    K2_ENV_VIRTUAL std::uint8_t ext_pdp_w(bool epr) { (void)epr; return 0; }
    // The SCEDB was heard on this attach, and one Get_Source_Cap_Extended through the sink's guards (Ok = queued; the default refuses, as
    // does a PD 2.0 source: no SCEDB to ask for). The stage asks until it is heard, a few times (kSceAttempts).
    K2_ENV_VIRTUAL bool sce_heard() { return ext_pdp_w(false) != 0 || ext_pdp_w(true) != 0; }
    K2_ENV_VIRTUAL pd::Err ask_sce() { return pd::Err::BadChoice; }   // BadChoice: nothing to ask (no SCEDB on this link / Env)
    // Get_Source_Cap before each settle window (START and every re-attach) when the run presented a cable the source read: a cable-gated
    // list (pd/caps_ask.hpp) answers only that. caps_gated() = there is such a cable (false: no ask, no wait, no note); cable_quiet() = the
    // source's cable talk is over (the ask waits for it, bounded); ask_caps() sends (Ok = queued, Busy = retried).
    K2_ENV_VIRTUAL bool caps_gated() { return false; }
    K2_ENV_VIRTUAL bool cable_quiet() { return true; }
    K2_ENV_VIRTUAL pd::Err ask_caps() { return pd::Err::BadChoice; }   // BadChoice: no cable-gated list to ask for
    // One EPR_Get_Source_Cap through the sink's guards (Ok = queued; BadChoice = PDO 1 has no EPR bit, nothing to ask; the default refuses)
    // and whether its answer is still awaited. The stage asks it when the source flags EPR and the cable is an EPR one.
    K2_ENV_VIRTUAL pd::Err ask_epr_list() { return pd::Err::BadChoice; }
    K2_ENV_VIRTUAL bool epr_list_pending() { return false; }
    K2_ENV_VIRTUAL bool cable_5a() { return false; }
    // The cable the source saw: the PD Spec's choice (an armed spoof, or Off) joined with the e-marker the K2 read; id 0 = no choice (the
    // cable rules stay off, cable_5a() is the only cable fact).
    K2_ENV_VIRTUAL Cable cable() { return {}; }
    // The live Source_Capabilities came after the K2 answered the source's Get_Sink_Cap_Extended with its SKEDB (AVS bit set) on this
    // attach: an R3.3 source has no reason left to defer its SPR AVS APDO (USB PD R3.3 3.2.4 item 3).
    K2_ENV_VIRTUAL bool caps_after_skedb() { return false; }
    // The cable limit's re-attach (Check::CableLimit), called in the detach gap: present the K2's own 3 A / 20 V identity from the Rd's
    // return on (false = it cannot be shown). limit_asked() = the source read the identity in force (true with none: a real cable).
    K2_ENV_VIRTUAL bool limit_present() { return false; }
    K2_ENV_VIRTUAL bool limit_asked() { return true; }
    // The transition capture: arm and trigger now with a post window of post_us (false = no capture: busy or no monitor), frozen yet,
    // the PD edges from its markers, the analysis of the frozen window, and release.
    K2_ENV_VIRTUAL bool capture_start(std::uint32_t post_us) K2_ENV_PURE;
    K2_ENV_VIRTUAL bool capture_frozen() K2_ENV_PURE;
    K2_ENV_VIRTUAL Edges capture_edges(std::uint32_t from_us) K2_ENV_PURE;
    K2_ENV_VIRTUAL TransitionOut capture_transition(const TransitionIn& in) K2_ENV_PURE;
    K2_ENV_VIRTUAL StepOut capture_step(const StepIn& in) K2_ENV_PURE;
    K2_ENV_VIRTUAL void capture_stop() K2_ENV_PURE;
    // Names the capture just started: the target PDO and mV, and the blob row it measures (a TransRec index, or for a programmable move
    // (pass) its PassRec index). For a reader of the live capture; nothing is judged on it.
    K2_ENV_VIRTUAL void capture_label(std::uint8_t /*pos*/, std::uint16_t /*mv*/, std::size_t /*row*/, bool /*pass*/) {}
    // Reporting hooks (the firmware logs [PDSPEC] lines; the defaults do nothing).
    K2_ENV_VIRTUAL std::span<std::uint8_t> record_pool() { return {}; }
    K2_ENV_VIRTUAL std::span<std::uint8_t> probe_pool() { return {}; }   // >= kProbeBytes, aligned for ProbeState; else start() answers Busy
    K2_ENV_VIRTUAL void on_item(Family, std::uint8_t /*idx*/, std::uint8_t /*total*/) {}
    K2_ENV_VIRTUAL void on_note(const char*) {}
    K2_ENV_VIRTUAL void on_caps(CapsEv, pd::CapsFault, std::uint8_t /*pos of the first bad PDO*/) {}
    // The source's list settled (a window: START, and every re-attach): how many Source_Capabilities it sent in it and how long it took.
    K2_ENV_VIRTUAL void on_settle(std::uint8_t /*lists*/, std::uint16_t /*ms*/) {}
    // The K2's own traffic that moves a source's list is on the wire (the sink's vendor chain and the re-announce after it, a survey read):
    // a window does not close while it is. on_settled: the list a window closed on, and how long it waited for that traffic (ms).
    K2_ENV_VIRTUAL bool settle_busy() { return false; }
    K2_ENV_VIRTUAL void on_settled(const pd::SourceCaps& /*list*/, std::uint16_t /*busy_ms*/) {}
    // What the earlier runs of this group judged (list_epoch.hpp): a list that changes mid-run ends the run as a finished segment and the next
    // one skips what is judged. null = no group: a list that changed is a stop, as before.
    K2_ENV_VIRTUAL Judged* judged() { return nullptr; }
    K2_ENV_VIRTUAL void on_finish(Stop) {}
    // One measurement of a programmable move (its APDO in m.a & 15), the Accept and Get_PPS_Status included: a caller that keeps
    // per-APDO results (the Deep charger test's range rows) folds it in; the merged aggregates are unchanged by it.
    K2_ENV_VIRTUAL void on_apdo(Check, const Meas&) {}
    // A pass's shape (judge_pass): the fine pass's effective resolution, its longest flat run and the jump that ended it (0 = none;
    // classes above 0 report 0), the fit's gain error (0.01 %) and offset (mV; both 0 = no fit). The step and gain checks' evidence.
    K2_ENV_VIRTUAL void on_shape(std::uint8_t /*pos*/, std::uint8_t /*cls*/, std::int32_t /*res_mv*/, std::uint16_t /*flat*/, std::int32_t /*jump_mv*/,
                          std::int32_t /*gain_e4*/, std::int32_t /*offset_mv*/) {}
    // A level looked at longer (Ph::Hold): its APDO, set point, the spread seen and how long it was held (ms).
    K2_ENV_VIRTUAL void on_hold(std::uint8_t /*pos*/, std::uint16_t /*mv*/, std::int32_t /*spread_mv*/, std::uint32_t /*ms*/) {}
    // A toggle window of the APDO the probes just finished (Engine::toggles() keeps them all), and a resume after a reset (the level
    // the run was asking for, the resumes of this pass).
    K2_ENV_VIRTUAL void on_toggle(const Toggle&) {}
    // The levels of that APDO's passes whose step window spread in doubt with the pass's holds used up: not judged on spread by P25.
    K2_ENV_VIRTUAL void on_unheld(std::uint8_t /*pos*/, std::uint16_t /*n*/) {}
    K2_ENV_VIRTUAL void on_span(const UdSpan&) {}   // an up/down span (P55) of that APDO
    // Every hit as it comes: a toggle level (updown false) or a request over P55's up/down limit; kept false = past the list's caps.
    K2_ENV_VIRTUAL void on_hit(bool /*updown*/, std::uint8_t /*pos*/, std::int32_t /*req_mv*/, std::int32_t /*size_mv*/, bool /*kept*/) {}
    K2_ENV_VIRTUAL void on_resume(std::uint8_t /*pos*/, std::uint16_t /*mv*/, std::uint8_t /*n*/) {}
    // The main loop's longest stage since loop_stall_reset() (k2/core/stage_meter.hpp run window): START resets it, the end keeps it in
    // the result, so a K2 that stalled (host traffic) says so beside the timings it made suspect.
    K2_ENV_VIRTUAL LoopStall loop_stall() { return {}; }
    K2_ENV_VIRTUAL void loop_stall_reset() {}

protected:
    ~Env() = default;   // never deleted through the interface (a virtual destructor would pull operator delete into the link)
};

// Timing of the engine itself (ms).
inline constexpr std::uint32_t kStepMaxMs = 10000;       // a Request not resolved by the sink after this: Stuck
inline constexpr std::uint32_t kBusyMs = 3000;           // a refused-for-now Request is retried this long
inline constexpr std::uint32_t kSettleMaxMs = 12000;     // a setup level waits this long for VBUS (an unloaded fall is slow)
inline constexpr std::uint32_t kSettleQuietMs = 300;     // ... and VBUS must have been in its band this long
inline constexpr std::uint32_t kFrozenMaxMs = 3000;      // the capture must freeze by then after the step
inline constexpr std::uint32_t kLiveBandMaxMs = 15000;   // a fall that leaves the capture window is followed live this long
inline constexpr std::uint32_t kLiveBandPolls = 3;       // ... and counts as in the band after this many polls inside it
inline constexpr std::uint32_t kPpsKaWaitMs = pd::spec::kPpsTimeoutMaxMs + 5000;   // no Hard Reset by then: none
inline constexpr std::uint32_t kEprKaWaitMs = 3000;
inline constexpr std::uint32_t kResetWatchMs = 6000;     // a Hard Reset / detach path is followed this long
inline constexpr std::uint32_t kDetachHoldMs = 200;      // Rd stays away this long after VBUS reached vSafe0V
inline constexpr std::uint32_t kDetachMaxMs = 3000;      // ... and never longer than this
inline constexpr std::uint32_t kRecoverMs = 10000;       // after a reset: a 5 V contract again by then, or NoRecovery
inline constexpr std::uint32_t kRecoverAskMs = 3000;      // a source back without a contract of ours: ask for 5 V after this
inline constexpr std::uint32_t kReleaseMs = 12000;       // the 5 V restore must be confirmed by then
inline constexpr std::uint32_t kDarkFinalMs = 3000;      // a stop on a dark line ends once it has stayed dark this long
inline constexpr std::uint32_t kLimitEprMs = 3000;       // the EPR entry's answer, and the way out of EPR mode again
inline constexpr std::uint32_t kStartMs = 10000;         // a contract must exist by then
inline constexpr std::uint32_t kRevisionMs = 300;        // Get_Revision -> its answer (tSenderResponse; a PD 3.0 source says Not_Supported)
// Get_Source_Cap_Extended -> its answer: USB PD R3.3 9.2.9.1.1 (PE_SNK_Get_Source_Cap_Ext) starts the SenderResponseTimer, 7.31.2 gives it
// 27..50 ms (tSenderResponse), and a source that misses it just sends nothing (the sink is back in Ready, the DPM informed). A lost
// message is not retried by the protocol layer (GoodCRC retries are 7.31.1's nRetryCount), so the stage asks again: 150 ms = the 50 ms
// tSenderResponse plus the sink's own queue and the poll pace, kSceAttempts times at most.
inline constexpr std::uint32_t kSceMs = 150;
inline constexpr std::uint32_t kEprListMs = 2000;          // EPR_Get_Source_Cap -> the whole list (the sink's own window is 1.5 s)
inline constexpr std::uint8_t kSceAttempts = 3;
inline constexpr std::uint32_t kMaxRunMs = 1200000;      // 20 min
// The settle window after START and every re-attach: the source's list unchanged this long is the list the run plans and judges on,
// and a list that never holds still that long inside kCapsSettleMaxMs is a stop.
inline constexpr std::uint32_t kCapsSettleMs = 1000, kCapsSettleMaxMs = 5000;
// A window that waited for the K2's own traffic (Env::settle_busy) counts the quiet time from its end and may run this much longer.
inline constexpr std::uint32_t kCapsBusyExtraMs = 4000;
// What moved the list a segment ended on: the K2's last move on the line within kActWindowMs (a Request: the level asked for, a Hard Reset,
// a detach), else nothing (the source changed it by itself). The new list's id and the pass's counts of changes.
inline constexpr std::uint32_t kActWindowMs = 5000;
enum class Act : std::uint8_t { None, Request, HardReset, Detach };
struct SegInfo {
    std::uint8_t act = 0, act_pos = 0, events = 0, fresh = 0;
    std::uint16_t act_mv = 0;
    std::uint32_t new_id = 0;   // list_id of the list the segment ended on (the next segment's start)
};
inline constexpr std::uint32_t kPostFixedUs = 1500000;   // capture window after a fixed step's Request
inline constexpr std::uint32_t kPostStepUs = 300000;     // ... after a small programmable step's Request
// ... after a large one (a slam, an AVS step over 1 V): the 275 / 325 ms limit plus the 50 ms tail the level is read from, with room
// to see how late a slow one is (an unloaded fall to the minimum).
inline constexpr std::uint32_t kPostLargeUs = 700000;
inline constexpr std::uint32_t kPostLargeEprUs = 1100000;   // ... an EPR AVS one: the 760 ms limit, the tail, the same room
inline constexpr std::int32_t kLoadAbortMa = 100;
inline constexpr std::uint8_t kLoadPolls = 5;
inline constexpr std::uint8_t kOvPolls = 3;
// The step guard: VBUS over a level + 10 % + 1 V for kOvPolls polls is an overvoltage stop (an overshoot spike stays a measurement).
constexpr std::int32_t ov_limit_mv(std::int32_t level_mv) { return level_mv + level_mv / 10 + 1000; }
// A setup move with no PS_RDY: the output stayed up. 85 % of the lowest programmable level (3.3 V), the share under which the charger test
// calls a dropped level lost (pattern pps-off-at-no-load).
inline constexpr std::int32_t kNeverUpMv = 2800;
inline constexpr std::int32_t kMonoAllowMv = 8;          // a 20 mV step may read this much the wrong way (monitor noise)
// The hold (Ph::Hold): a level whose step window spread by more than stable_doubt_mv is watched kHoldMs more, one that moved the wrong
// way kHoldLongMs (a level can sit on the wrong phase of a toggle for seconds: UGREEN 65W at 7.92 V held +100 mV over ~2 s of reads);
// both end as soon as the spread passes the stable limit. At most kHoldsPerPass per pass, so a source that is unsteady everywhere
// does not stretch the run by seconds per step.
inline constexpr std::uint32_t kHoldMs = 1000, kHoldLongMs = 3000;
inline constexpr std::uint8_t kHoldsPerPass = 8;
// The probes (Engine "Probes"). A probe level is read at poll pace: from settle ms after its PS_RDY to dwell ms (mean and HoldTrack).
inline constexpr std::uint8_t kMaxResumes = 2;            // resumes after a reset per pass (and per window's probes), then the family stops
inline constexpr std::uint32_t kRevisitHoldMs = 3000;     // a toggle level looked at again from above
inline constexpr std::uint8_t kRevisitsPerWin = 4, kZoomsPerWin = 2;
inline constexpr std::int32_t kZoomSpanMv = 100, kZoomStepMv = 20;   // a coarse hit: 20 mV levels from 100 mV over it to 100 mV under
inline constexpr std::uint8_t kBacklashCycles = 5;        // per centre: 5 reads from a step above, 5 from a step below
inline constexpr std::uint32_t kEntrySettleMs = 350, kEntryReadMs = 150;   // entry / handoff: after tPpsSrcTransLarge / tAvs.. + room
inline constexpr std::int32_t kRestoreMaxMv = 5500;      // a 5 V restore is confirmed at or under this
inline constexpr std::uint32_t kSuspectAcceptUs = 300;   // an edge-stamp Accept faster than this is not credible
// The millisecond fallback (no usable edge stamp, no capture): the Accept's read lags the real edge by up to a service pass, the Request
// leaves up to a pass after send(); each side of a difference of two read times is off by about one pass.
inline constexpr std::int32_t kMsFallbackAcceptGapUs = 5000, kMsFallbackRdyGapUs = 2000;
// The age a live VBUS reading can have (the normal mode refreshes every ~4.5 ms on an INA226, 4.8 ms on an INA237): added to the bracket of every value timed
// from live polling (the capture's own samples carry their real spacing instead).
inline constexpr std::uint32_t kVbusPeriodMs = 5;

// The variables of a run. A struct of its own, without a constructor, so a fresh engine is one clear and the few values that are not
// zero: as members of Engine each was set by itself (600 B of start code).
struct EngineState {
    enum class Ph : std::uint8_t {
        FamStart, Goto, Settle, Measure, Frozen, LiveBand, Status, KaWait, ResetWatch, DetachGap, Recover, Restore, Finishing, Done,
        Epr,       // before that: the source's EPR list (EPR_Get_Source_Cap) for a source that flags EPR (begin_epr says when)
        Revision,  // before the first family: the source's answer to the one Get_Revision the PDO order needs
        Sce,       // before that: the source's Source_Capabilities_Extended (the PDP of the caps power rules), asked until heard
        CapsWait,  // between those and the first family, and after every re-attach: the source's list settles (kCapsSettleMs unchanged)
        Hold,      // a programmable level that looked unsteady: watched live before its level is judged (judge_level)
        Probe,     // a probe level (entry, handoff, zoom, revisit, backlash): asked, then read at poll pace (probe_poll)
        Limit,     // the last stage's EPR entry over a cable under 5 A (limit_poll)
        GetCaps    // before the START stages and every re-attach window: Env::ask_caps's Get_Source_Cap and its answer (caps_ask_poll)
    };
    enum class After : std::uint8_t { Measure, PpsSteps, PpsNext, PpsKa, EprKa, HardReset, Detach, Family, Probe };
    // The probes of the programmable family: entry and handoff before the passes, per window after its passes the zooms, revisits and
    // backlash. Pr = the stage; ProbeVars::i the step within its item.
    enum class Pr : std::uint8_t { None, Entry, Handoff, Zoom, Revisit, Backlash };
    enum class Rs : std::uint8_t { Pass, PassStart, Probe, ProbeStop };   // where a resume picks up (ProbeStop: the probe stage ends)

    struct LastAct { std::uint8_t kind = 0, pos = 0; std::uint16_t mv = 0; std::uint32_t at = 0; };
    struct Level {
        ProgMove mv{};
        std::int32_t final_mv = 0;
        std::int32_t spread_mv = 0;     // the step window's spread (StepOut::spread_mv); the hold's adds to it
        bool spread_known = false;
        bool up = false;
        std::uint8_t a = 0, b = 0;
    };


    // Member order is flash: 1-byte flags/enums first (offset 0..~45 B, Thumb-1 ldrb/strb), then 2-byte, then 4-byte/ptrs, then structs/arrays;
    // the most used first in each.
    bool hr_epr_ = false;   // the K2's Hard Reset went out in EPR mode
    bool prog_meas_ = false;   // the measurements in flight are a programmable move's: Env::on_apdo gets them too
    Stop stop_ = Stop::None;
    Family fam_ = Family::Transitions;
    std::uint8_t heard_rev_ = 0;        // the PD revision heard, major << 4 | minor (0x20, 0x30 .. 0x33; 0 = not heard)
    Ph ph_ = Ph::FamStart;
    After after_ = After::Family;
    std::uint8_t item_ = 0, items_ = 0;
    std::uint8_t tgt_pos_ = 0;
    bool sent_ = false;
    std::uint8_t bad_ = 0;              // walk nodes the source refused (bit per node): pairs with them are left out
    bool cont_ = false;
    std::uint8_t cw_lists_ = 0;
    bool cw_reset_ = false;   // after a re-attach (compared with the run's list), else the start (the run's list is made from it)
    bool ask_heard_ = false;
    bool captured_ = false;
    bool live_first_ = false, live_unseen_ = false;
    std::uint8_t w_ = 0, cls_ = 0;      // the window (L_.prog) and the step class of the pass in flight
    std::uint8_t wp_ = 0;               // the pass in flight within its window (pass_step)
    Part part_ = Part::Whole;
    Pr pr_ = Pr::None;
    bool prev_valid_ = false;           // prev_mv_ was reached by a measured step of the pass (a setup move or a jump leaves it false)
    bool have_pend_ = false, asked_top_ = false, asked_end_ = false;
    std::int8_t dir_ = 0;               // the direction of the last measured move
    bool hold_want_ = false;
    bool running_ = false, finishing_ = false, cancel_ = false, release_unconfirmed_ = false;
    std::uint8_t holds_pass_ = 0;
    Rs rs_ = Rs::Pass;
    bool resume_ = false;               // a reset is being recovered from: resume_go, not the next family
    std::uint8_t resumes_run_ = 0;
    bool st_sent_ = false;
    std::uint8_t st_seq0_ = 0;
    CapsNote note_ = CapsNote::None;
    bool rev_sent_ = false;
    bool epr_sent_ = false;             // EPR_Get_Source_Cap queued (the stage's one ask)
    bool sce_tried_ = false;            // Get_Source_Cap_Extended was asked for (or could not get through): a SCEDB not heard by then is lost
    std::uint8_t sce_sent_ = 0;         // asks made (kSceAttempts at most)
    bool self_ = false;                 // the K2 runs on the charger's VBUS: the checks that cut it are skipped
    bool relist_ = false;               // the PPS timeout's re-attach (pps_withdrawn): a detach gap that judges nothing, once a run
    std::uint8_t load_polls_ = 0;
    std::uint8_t suspect_ = 0;   // timings judge_time left out (saturating)
    Fine fine_ = Fine::Zones;           // the 20 mV pass's preset (opts: kOptFull20, kOptPhone)
    std::uint8_t ov_polls_ = 0;
    bool same_ = false;
    // The setup move that cost the contract was Accepted, its PS_RDY never came and VBUS stayed up: a finding once the source is back.
    bool never_pend_ = false;
    bool deep_ = false;                 // the charger test's Deep stage: no cable limit stage
    bool lim_shown_ = false, lim_sent_ = false, lim_done_ = false;   // the cable limit stage: identity on, EPR asked for, judged
    LimitFind lim_{};                   // ... the offer over the cable
    pd::PdoType tgt_type_ = pd::PdoType::Fixed;   // of the level asked for (kept, as lvl_mv_)
    bool lost_pend_ = false, lost_dark_ = false;   // a contract lost with no Hard Reset (lost): counted once VBUS went dark and the source is back
    std::uint8_t loss_a_ = 0, loss_b_ = 0, lost_a_ = 0, lost_b_ = 0;   // source_reset's where (result.hpp kLossPos), counted / pending

    std::uint16_t mask_ = kFamAll;
    std::uint16_t tgt_mv_ = 0;
    std::uint16_t lvl_mv_ = 0;          // the level asked for in mV, a fixed PDO's too (kept: the list is gone once the contract is)
    std::uint16_t wait_mv_ = 0;         // the last VBUS read while the Request waited for its PS_RDY (before the K2's own Hard Reset)
    std::uint16_t rej0_ = 0, wait0_ = 0;
    std::uint16_t cw_busy_ms_ = 0;                      // ... the window's age at the last one (ms)
    std::uint16_t unheld_ = 0;          // the window's levels in doubt not held (holds_pass_ used up): logged at its probes' end
    std::uint16_t holds_ = 0;
    std::uint16_t sce0_ = 0;            // Snapshot::sce_refusals at the start: a rise is the source's Not_Supported, final

    EnvT* env_ = nullptr;
    ProbeState* pb_ = nullptr;          // in the lent probe pool (start)
    Toggle* pr_t_ = nullptr;            // the toggle the zoom / revisit is about (into ProbeState::tmap)
    Judged* jd_ = nullptr;              // Env::judged() at the start
    std::uint32_t t0_ = 0, end_ms_ = 0;
    std::uint32_t send_t0_ = 0, phase_t_ = 0, band_since_ = 0;
    std::uint32_t accept0_ = 0, hard0_ = 0;
    std::int32_t from_mv_ = 0;
    bool rd_off_ = false, silenced_ = false, asked_ = false, left_ready_ = false;
    std::int32_t allowed_mv_ = 5000;    // the highest level the step in flight may show (the overvoltage guard)
    std::int32_t top_mv_ = 5000;        // the highest level of the run (the guard between steps: resets, recovery)
    std::uint32_t seen_rx_ = 0;
    std::uint32_t same_id_ = 0;
    std::uint32_t cw_t0_ = 0, cw_last_ = 0, cw_sig_ = 0, cw_rx_ = 0;
    std::uint32_t cw_busy_last_ = 0, cw_busy_t_ = 0;   // Env::settle_busy was set in this window (first poll, last poll)
    std::uint32_t ask_rx_ = 0;   // caps_rx of the last answered ask: one ask per list (ask_heard_)
    std::uint32_t from_us_ = 0;
    std::uint32_t live_t_ = 0, live_n_ = 0, last_poll_ = 0, poll_gap_ = 0;
    std::size_t base_ = 0, rec_ = 0;    // the window's first pass record, and the pass in flight's
    std::int32_t cur_mv_ = 0;           // the level last requested
    std::int32_t prev_mv_ = 0;          // the last settled level the next move's monotonic check compares with
    std::int32_t ema_mv_ = 0;
    std::uint32_t hold_ms_ = 0;
    std::uint32_t sce_due_ = 0;         // the next ask is due then (the last one's answer window ends)
    std::uint32_t ka_t0_ = 0, ka_extra_ = 0, rd_back_ = 0, off_at_ = 0, dark_since_ = 0;
    std::uint32_t hr0_ = 0, caps0_ = 0, src_resets_ = 0;
    // The record pool (borrowed via Env::record_pool(), up to kPoolBytes): n_tr_ TransRec from the front, then n_pass_ PassRec. Empty
    // when no pool was lent (the charger test's spec section reads agg() only).
    std::span<std::uint8_t> pool_{};
    std::size_t n_tr_ = 0;
    std::size_t n_pass_ = 0;

    // --- Large structs & arrays last ---
    Levels L_{};
    Walk walk_{};
    Cable cable_{};                     // the cable the source saw (Env::cable at the start)
    // The run's list: the first seven PDO words of the settled list the plan stands on (0 = no object). A list that differs later,
    // other than by more current, stops the run (list_diff). seen_rx_ = the Source_Capabilities count the guard judged last.
    std::uint32_t run_[7] = {};
    CapsChange chg_{};
    SegInfo seg_{};
    LastAct act_{};                     // the K2's last move on the line
    pd::CapsAsk ask_{};                 // GetCaps (cw_reset_ says which window follows it)
#if K2_SPECROWS
    std::array<std::uint16_t, kMaxNodes> fixed_mv_{};   // the mV of L_.fixed[k]
#endif
    OvWhere ov_{};
    TransRec cur_{};
    Sweep sw_{};
    Move pend_{};                       // a move held back while Get_PPS_Status is asked
    Level lv_{};
    HoldTrack hold_{};
    GainFit fit_{};
    StepStats steps_{};
    StepBase step_base_{};              // *_step's base: past unsteady levels, and the skip after a failed step
    RangeTrack range_{};
    Order order_{};                     // start(): the PDO order findings, judged once the revision is known
    pd::Pdo ka_pdo_{};                  // the EPR timeout's level as plan() took it from the EPR list (kept past a Hard Reset)
    ResetTrack track_{};
    std::array<Agg, kChecks> agg_{};
    Timers tm_{};
};

class Engine : EngineState {
public:
    // One engine per run: the session emplaces a fresh one for every start (no reset path that could leave a field behind).
    explicit Engine(EnvT& env);

    // families: the family mask (result.hpp kFam*; 0 = all of them, a mask without kFamNew is an old one: fam_normal). The ones left out
    // read "not selected". opts: kOptFull20 sweeps the whole window at 20 mV (else three 10-step windows); kOptEprAvs adds the EPR AVS
    // window (plan.hpp scan).
    StartResult start(std::uint32_t now_ms, std::uint16_t families = 0, std::uint8_t opts = 0);
    void cancel() { if (running_ && !finishing_) cancel_ = true; }
    void poll(std::uint32_t now_ms);

    bool running() const { return running_; }
    bool finished() const { return !running_ && stop_ != Stop::None; }
    Stop stop() const { return stop_; }
    // Which guard ended a Stop::Overvoltage run (site 0 = none), for the log line: see OvWhere.
    const OvWhere& ov_where() const { return ov_; }
    // The list change that ended a Stop::CapsChanged run (null for any other end): the run's list, the one that differs, where.
    const CapsChange* caps_change() const { return chg_.why != ChgWhy::None ? &chg_ : nullptr; }
    // The run ended because the source's list changed under it (Stop::Done): the caller starts the next segment on the new list.
    bool continues() const { return cont_; }
    // The settled list is one an earlier presentation of the START judged (same_id() = its id): the run ended at once, nothing to save.
    bool same_as() const { return same_; }
    std::uint32_t same_id() const { return same_id_; }
    const SegInfo& seg() const { return seg_; }
    std::uint32_t list_id_run() const { return list_id(run_); }
    const std::uint32_t* list_words() const { return run_; }   // the run's seven list words   // the list the run stood on
    bool release_unconfirmed() const { return release_unconfirmed_; }
    Family family() const { return fam_; }
    std::uint8_t item() const { return item_; }
    std::uint8_t items() const { return items_; }
    std::uint32_t elapsed_ms(std::uint32_t now_ms) const { return running_ ? now_ms - t0_ : end_ms_ - t0_; }
    const std::array<Agg, kChecks>& agg() const { return agg_; }
    const Agg& agg(Check c) const { return agg_[static_cast<std::size_t>(c)]; }
    const Matrix& matrix() const { return pb_->mx; }   // the verdict per (check, level), of a started engine: the record's matrix
    const Timers& timers() const { return tm_; }
    std::uint8_t suspects() const { return suspect_; }
    std::uint16_t holds() const { return holds_; }   // levels looked at longer (Ph::Hold) over the run
    std::span<const TransRec> trans() const {
        return n_tr_ ? std::span<const TransRec>{std::launder(reinterpret_cast<const TransRec*>(pool_.data())), n_tr_}
                     : std::span<const TransRec>{};
    }
    std::span<const PassRec> passes() const {
        return n_pass_
                   ? std::span<const PassRec>{std::launder(reinterpret_cast<const PassRec*>(pool_.data() + n_tr_ * sizeof(TransRec))),
                                              n_pass_}
                   : std::span<const PassRec>{};
    }
    CapsNote caps_note() const { return note_; }
    std::uint8_t opts() const { return fine_ == Fine::Full ? kOptFull20 : fine_ == Fine::Phone ? kOptPhone : 0; }
    std::uint16_t score() const { return pdspec::score(agg_); }
    const Levels& levels() const { return L_; }
#if K2_SPECROWS
    // The level of fixed position pos in mV (0 = not a level of this run).
    std::uint16_t fixed_mv(std::uint8_t pos) const {
        for (std::uint8_t k = 0; k < L_.n_fixed; ++k) if (L_.fixed[k] == pos) return fixed_mv_[k];
        return 0;
    }
#endif
    // The run units selected (a bit per Family, the status and the page's bar), and the whole family mask in force.
    std::uint8_t families() const {
        std::uint8_t m = 0;
        for (std::size_t f = 0; f < kFamilies; ++f) if (mask_ & unit_bits(Family(f))) m = static_cast<std::uint8_t>(m | 1u << f);
        return m;
    }
    std::uint16_t fam_mask() const { return mask_; }
    // The caps findings that passed as a note (a pass with a finding bit, caps_meas), and the PD revision heard (2, 3; 0 = none).
    std::uint8_t notes() const {
        unsigned n = 0;
        for (std::size_t c = static_cast<std::size_t>(Check::PdpFixed); c <= static_cast<std::size_t>(Check::PdpEpr); ++c)
            if (agg_[c].n && !agg_[c].fails && agg_[c].worst) ++n;
        return static_cast<std::uint8_t>(n);
    }
    std::uint8_t heard_rev() const { return heard_rev_; }
    Cable cable() const { return cable_; }
    // The level the run is asking for now (pos = its PDO position, mv = the level), or the reset families; for the charger test page.
    struct Point { enum class Kind : std::uint8_t { None, Fixed, Pps, Avs, Reset } kind = Kind::None; std::uint8_t pos = 0; std::uint16_t mv = 0; };
    Point point() const {
        if (!running()) return {};
        if (fam_ == Family::HardReset || fam_ == Family::Detach) return {Point::Kind::Reset, 0, 0};
        if (!tgt_pos_ || tgt_pos_ > caps().num_pdos) return {};
        const pd::Pdo& d = pdo(tgt_pos_);
        return {d.type == pd::PdoType::Fixed ? Point::Kind::Fixed : d.type == pd::PdoType::Avs ? Point::Kind::Avs : Point::Kind::Pps,
                tgt_pos_, static_cast<std::uint16_t>(level_mv(tgt_pos_, tgt_mv_))};
    }
    enum class PhaseKind : std::uint8_t { None, Setup, Measure, Hold, KeepAlive, Reset, Detach, Restore, Probe };
    struct Live {
        Point::Kind kind = Point::Kind::None;
        PhaseKind phase = PhaseKind::None;
        std::uint8_t pos = 0;
        std::uint8_t cls = 0;         // pass class 0..3 (3 = slam), or probe_stage() 1..5 when phase == Probe
        std::uint8_t from_pos = 0;    // Transitions: starting PDO position
        std::uint16_t from_mv = 0;
        std::uint16_t target_mv = 0;
        std::uint16_t lo_mv = 0;      // programmable window lo / hi (for sweep %)
        std::uint16_t hi_mv = 0;
        std::uint16_t band_lo = 0;    // pass window (band_hi < band_lo when none)
        std::uint16_t band_hi = 0;
        std::uint16_t limit_ma = 0;   // PDO current limit (mA)
        std::uint16_t limit_w = 0;    // EPR AVS PDP (W)
        bool band_centred = false;
        bool judged = false;
        bool pps_down = false;
    };
    Live live() const;

private:
    // rdy_unjudged: the PS_RDY time was a suspect one over its limit (judge_time): no value for a pass record.
    struct Lat {
        bool acc = false, rdy = false, never = false, rdy_bad = false, rdy_unjudged = false, acc_exact = false, rdy_exact = false;
        std::uint32_t acc_us = 0, rdy_us = 0;
        std::int32_t rdy_gap = 0;   // the PS_RDY time's bracket (the ms fallback's)
    };
    // A time from edge / TX_START stamps is exact and judged. A main-loop time (a capture marker of a frame with no edge, the sink's ms
    // stamps) is late by the longest pass in between: flagged suspect; judged when it passes (it only overstates), else counted in
    // suspect_ and left out (no penalty). True when judged.
    bool judge_time(Check c, const Meas& m, bool exact);

    // ---- helpers ----
    static bool due(std::uint32_t now, std::uint32_t t) { return static_cast<std::int32_t>(now - t) >= 0; }
    // An EPR position the live list does not carry (the SPR list outside EPR mode): the EPR timeout's level from the copy plan() kept
    // (a Hard Reset drops the EPR list), any other from the EPR list heard on this attach.
    const pd::Pdo& pdo(std::uint8_t pos) const {
        const pd::SourceCaps& c = caps();
        if (pos <= c.num_pdos) return c.pdos[pos - 1];
        if (pos == L_.epr_ka && ka_pdo_.max_mv) return ka_pdo_;
        const pd::SourceCaps* el = epr_list();
        return el && pos <= el->num_pdos ? el->pdos[pos - 1] : c.pdos[pos - 1];
    }
    bool listed(std::uint8_t pos) const;
    const pd::SourceCaps& caps() const;
    const pd::SourceCaps* epr_list() const;
    std::int32_t level_mv(std::uint8_t pos, std::uint16_t mv) const { return mv ? mv : pdo(pos).max_mv; }
    bool programmable(std::uint8_t pos) const { return pos && pdo(pos).type != pd::PdoType::Fixed; }
    void meas(Check c, const Meas& m, bool also_bad = false);   // out of line (engine.cpp): the record in flight (K2_SPECROWS) and Env::on_apdo
    void judge_move(const ProgMove& mv, const StepOut& o, const Edges& e, const Snapshot& s, PassRec& r);   // judge_prog, reported per APDO
    void skip(Check c, Skip why) { auto& a = agg_[static_cast<std::size_t>(c)]; if (a.n == 0 && a.skip == Skip::None) a.skip = why; }
    void skip_family(Family f, Skip why);
    void never_rdy(bool large);
    void next_family();
    void begin_family(std::uint32_t now);
    bool prog_offered();
    void go(std::uint8_t pos, std::uint16_t mv, After after, std::uint32_t now);
    [[gnu::noinline]] void aim(std::uint8_t pos, std::int32_t mv, std::int32_t from_mv, Ph ph, std::uint32_t now);
    [[gnu::noinline]] std::int32_t held_mv(const Snapshot& s) const;
    bool send(std::uint32_t now);
    int outcome(const Snapshot& s) const;   // 0 pending, 1 Ok, -1 refused (old contract kept), -2 failed (contract gone)
    bool settled(const Snapshot& s) const;
    void measure_begin(std::uint32_t now);
    void measure_done(const Snapshot& s, std::uint32_t now);
    // acc_exact: the Accept time the capture was analysed from is an edge stamp (else VBUS start is a suspect time, judge_time).
    [[gnu::noinline]] void band_meas(std::int32_t us, std::int32_t gap_us);   // the entry into the new level's band: rise / fall time
    [[gnu::noinline]] void level_meas(std::int32_t mv);                       // the level it settled at
    void transition_end(std::uint32_t now) { push_tr(cur_); next_item(now); }
    void judge_transition(const TransitionOut& o, const Edges& e, bool acc_exact, std::uint32_t now);
    void judge_prog(const ProgMove& mv, const StepOut& o, const Edges& e, const Snapshot& s, PassRec& r);
    // The level of the move judge_prog left in lv_: stable (spread over its steady part or the hold), then monotonic and track.
    void judge_level(PassRec& r, std::int32_t spread_mv, bool spread_known, std::int32_t tog_spread_mv);
    void hold_poll(const Snapshot& s, std::uint32_t now);
    void next_item(std::uint32_t now);
    void restore(std::uint32_t now);
    void recover_begin(std::uint32_t now);
    void unsilence();
    void skip_cols(std::uint32_t cols);
    void finish(Stop why, std::uint32_t now);
    bool guards(const Snapshot& s, std::uint32_t now);
    bool over(std::uint8_t site, std::int32_t vbus_mv, std::int32_t limit_mv, std::uint32_t now);
    void plan();                                   // L_, the walk, the note, the order, the level guard and the run's list, from the live list
    bool caps_moved(std::uint32_t caps_rx, std::uint32_t now);   // a new Source_Capabilities outside a window: tolerate or stop (false = stopped)
    bool list_ok(std::uint32_t now);               // the live list against the run's: corrupt or changed stops (false = stopped)
    ChgWhy list_diff(const pd::SourceCaps& c, std::uint8_t& pos) const;
    void stop_list(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t fault, std::uint8_t pos, bool epr, std::uint32_t now);
    void fill_chg(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t fault, std::uint8_t pos, bool epr, std::uint32_t now);
    void segment_end(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t pos, std::uint32_t now);   // a list change under a group: this run ends Done, the next goes on
    bool pair_judged(std::uint8_t item) const { return jd_ && jd_->pair_done(pdo(node(item)).raw, pdo(node(item + 1)).raw); }
    // The word of the level a keep-alive family stands on (the first PPS APDO, or the EPR level), for the group's done-set.
    std::uint32_t ka_word(bool epr) const {
        if (epr) return L_.epr_ka ? (L_.epr_ka == L_.epr ? pdo(L_.epr_ka).raw : ka_pdo_.raw) : 0;
        for (std::uint8_t k = 0; k < L_.n_prog; ++k) if (L_.prog[k].kind == ProgKind::Pps) return pdo(L_.prog[k].pos).raw;
        return 0;
    }
    void note_act(Act k, std::uint8_t pos, std::uint16_t mv, std::uint32_t now) { act_ = {static_cast<std::uint8_t>(k), pos, mv, now ? now : 1}; }
    void caps_wait_begin(std::uint32_t now, bool reset);
    void caps_wait(const Snapshot& s, std::uint32_t now);
    Lat latencies(const Edges& e, const Snapshot& s, Check rdy_c, std::int32_t rdy_lim_us, std::uint8_t a, std::uint8_t b);
    void after(const Snapshot& s, std::uint32_t now);
    void refused(std::uint32_t now);
    void lost(const Snapshot& s, std::uint32_t now);
    void note_loss();
    void live_band(const Snapshot& s, std::uint32_t now);
    void ka_wait(const Snapshot& s, std::uint32_t now);
    void reset_watch(const Snapshot& s, std::uint32_t now);
    // The last stage (fam_ = Family::Count), Check::CableLimit: the offers and the EPR entry over a cable under 5 A. The cable in force when
    // it is one; else, after a run of every family on a charger that can give more, one re-attach with the K2's own 3 A identity.
    void limit_begin(std::uint32_t now);
    void limit_offers(std::uint32_t now);   // on the settled list: the SPR offers, then the EPR entry when PDO 1 flags EPR
    void limit_poll(const Snapshot& s, std::uint32_t now);
    void limit_judge(bool entered, std::uint8_t reason);
    std::uint32_t limit_ma() const { return lim_shown_ ? 3000 : cable_.max_ma; }
    void detach_begin(std::uint32_t now);
    void detach_gap(const Snapshot& s, std::uint32_t now);
    void recover(const Snapshot& s, std::uint32_t now);
    const Prog& prog() const;
    [[gnu::noinline]] bool win_epr(const Prog& p) const { return p.kind == ProgKind::Avs && epr_pos(p.pos) != 0; }
    // Whether the window's family is selected (PPS / AVS / EPR AVS walk); win_next() steps w_ to the next selected one.
    bool win_has(const Prog& p) const { return (mask_ & (p.kind == ProgKind::Pps ? kFamPps : win_epr(p) ? kFamEprAvs : kFamAvs)) != 0; }
    // ... and not swept already by an earlier list of the group (the APDO's own word).
    bool win_sel(const Prog& p) const { return win_has(p) && !(jd_ && jd_->win_done(pdo(p.pos).raw)); }
    bool win_next() { while (++w_ < L_.n_prog) if (win_sel(L_.prog[w_])) return true; return false; }
    void pass_begin(std::uint32_t now);
    void pass_go(std::uint32_t now);   // to the start of pass wp_ of the window (a setup move when not there), then pass_begin
    void prog_next(std::uint32_t now);
    void pass_end(std::uint32_t now);
    const std::array<Check, 11>& prog_checks_meter() const;
    void judge_pass();   // the pass's shape at its end (prog_shape.hpp): gain, range, the step statistics
    void status_begin(std::uint32_t now);
    void status_poll(const Snapshot& s, std::uint32_t now);
    static std::int32_t pps_status_faults(const Snapshot& s, std::int32_t target_mv);
    std::uint32_t request_origin(const Snapshot& s) const;
    void reattach_judge(std::uint32_t now);
    bool pps_withdrawn(const pd::SourceCaps& c) const;
    CapsRules caps_rules_now();
    bool epr_heard() const;   // an EPR list heard whole: the claim is R3.1 at least (claim_rev)
    void judge_order();   // the PDO order and the caps power rules, on the revision known by now
    void sce_poll(std::uint32_t now);
    void ask_poll(std::uint32_t now);
    void begin_epr(std::uint32_t now);     // after the SCEDB: the EPR list when it is wanted, then begin_order
    void caps_ask_begin(std::uint32_t now, bool reset);   // GetCaps, then the START stages (reset false) or the re-attach window
    void caps_ask_poll(const Snapshot& s, std::uint32_t now);
    void start_stages(std::uint32_t now);  // the SCEDB, else begin_epr
    bool sound(const pd::SourceCaps& c, bool epr, std::uint32_t now);
    bool epr_list_ok(std::uint32_t now);   // false = a corrupt EPR list stopped the run
    void begin_order(std::uint32_t now);   // after the SCEDB: the one Get_Revision when the order or the caps rules want it, else judged now
    void track_gap(std::uint32_t now);
    std::uint8_t node(std::size_t i) const { return L_.fixed[walk_.node[i]]; }
    // ---- probes (engine.cpp "probes") ----
    void passes_begin(std::uint32_t now);           // the first window's first pass (after entry and handoff)
    void probe_stage(Pr p, std::uint32_t now);      // start a stage at its first item
    void probe_next(std::uint32_t now);             // the next step of the stage in flight (or the next stage)
    void probe_go(std::uint8_t pos, std::int32_t mv, std::uint32_t settle_ms, std::uint32_t dwell_ms, std::uint32_t now);
    void probe_setup(std::uint8_t pos, std::int32_t mv, std::uint32_t now) { go(pos, static_cast<std::uint16_t>(mv), After::Probe, now); }
    void probe_entry(std::uint8_t pos, std::int32_t mv, std::uint32_t now);   // an entry / handoff level, asked and asked again
    void probe_poll(const Snapshot& s, std::uint32_t now);
    void probe_done(std::uint32_t now);
    void probe_refused(std::uint32_t now);
    void probe_item_end();                          // the item in flight is over (done, refused or reset): the next one
    void probes_end(std::uint32_t now);             // the window's probes are over: its toggles reported, the next window or 5 V
    void move_meas(std::int32_t bits);              // T60 / T70 of the move in flight
    std::int32_t spr_mid(const Prog& p) const;      // the middle of the window's part from 5 V up (entry, handoff)
    std::int32_t grid(const Prog& p) const { return p.kind == ProgKind::Avs ? 100 : 20; }
    std::int32_t snap(const Prog& p, std::int32_t mv) const;
    bool spr_win(std::uint8_t k) const { return k < L_.n_prog && win_sel(L_.prog[k]) && !win_epr(L_.prog[k]); }
    std::uint8_t spr_from(std::uint8_t k) const { while (k < L_.n_prog && !spr_win(k)) ++k; return k; }
    void toggle_push(std::int32_t req_mv, std::int32_t out_mv, std::int32_t spread_mv, std::uint8_t a);
    void toggle_drain(bool cut, bool landing = false);   // judge what the detector holds (all of it at a cut)
    void updown();   // P55 (lv_): the up leg's level kept, the down leg's compared with it
    Toggle* probe_toggle(std::uint8_t skip_flags);   // the window's first toggle with none of skip_flags
    void resume_go(std::uint32_t now);

public:
    // The toggle windows found so far (the APDO, window, size, phase and looks of each): the carrier of the map (log lines today).
    std::span<const Toggle> toggles() const { return pb_ ? pb_->tmap.list() : std::span<const Toggle>{}; }
    std::uint8_t toggles_dropped() const { return pb_ ? pb_->tmap.dropped() : 0; }
    // The up/down spans (P55): requests whose level on a pass's way down differs from the way up.
    std::span<const UdSpan> spans() const { return pb_ ? pb_->spans.list() : std::span<const UdSpan>{}; }
    std::uint8_t spans_dropped() const { return pb_ ? pb_->spans.dropped() : 0; }
    ProbeLists probe_lists() const { return {toggles(), toggles_dropped(), spans(), spans_dropped()}; }   // the record's and blob's lists
    std::uint8_t resumes() const { return resumes_run_; }
    bool probing() const { return running_ && pr_ != Pr::None; }   // a probe stage is in flight (not a pass)
    std::uint8_t probe_stage() const { return static_cast<std::uint8_t>(pr_); }   // 0 none, 1 entry, 2 handoff, 3 zoom, 4 revisit, 5 backlash

private:
    void push_tr(const TransRec& r) {
        if (n_pass_ == 0 && (n_tr_ + 1) * sizeof(TransRec) <= pool_.size()) ::new (pool_.data() + n_tr_++ * sizeof(TransRec)) TransRec(r);
    }
    // The storage of the pass in flight (rec_: a new class's record at n_pass_, or for the part under 5 V the one its class made over the
    // part above), or nullptr when the pool is full; pass_slot() is the record pass_begin made there.
    std::uint8_t* pass_raw() {
        const std::size_t off = n_tr_ * sizeof(TransRec) + rec_ * sizeof(PassRec);
        return off + sizeof(PassRec) <= pool_.size() ? pool_.data() + off : nullptr;
    }
    PassRec* pass_slot() {
        std::uint8_t* m = pass_raw();
        return m ? std::launder(reinterpret_cast<PassRec*>(m)) : nullptr;
    }
};


// ---------------------------------------------------------------------------------------------------------------------------------------

// The checks a family owns (the skip reasons go to these).
constexpr bool owns(Family f, Check c) {
    switch (f) {
        case Family::Transitions: return (family(c) == 'T' || family(c) == 'F') && !probe_move_check(c);
        case Family::Pps: return family(c) == 'P' || family(c) == 'A' || family(c) == 'E' || family(c) == 'X' || probe_move_check(c);
        case Family::PpsKeepAlive: return c == Check::PpsKeepAlive;
        case Family::EprKeepAlive: return c == Check::EprKeepAlive;
        case Family::HardReset: return c == Check::HrSafe0V || c == Check::HrRecover || c == Check::HrTurnOn || c == Check::HrCaps;
        case Family::Detach: return c == Check::DetachSafe0V || c == Check::Reattach || c == Check::ReattachCaps;
        case Family::Count: break;
    }
    return false;
}


// The fault bits of the last answer (result.hpp kPs*). PPSSDB: Output Voltage u16 in 20 mV (0xFFFF = not supported), Output Current u8
// in 50 mA (0xFF = not supported), Real Time Flags u8 (bit 0 reserved, bits 2..1 PTF, bit 3 OMF, bits 7..4 reserved).
constexpr std::int32_t pps_status_faults(pd::PpsAsk ask, std::uint16_t raw_mv, std::uint8_t raw_ma, std::uint8_t flags, std::int32_t target_mv) {
    if (ask == pd::PpsAsk::NotSupported) return kPsNotSupported;
    if (ask != pd::PpsAsk::Got) return kPsNoAnswer;
    std::int32_t bits = 0;
    if (raw_mv != 0xFFFF) {
        const std::int32_t tol = (target_mv * std::int32_t(pd::spec::kPpsStatusVoltPermille) / 1000 + 10) / 20 * 20;
        const std::int32_t mv = std::int32_t(raw_mv) * 20;
        if (mv < target_mv - tol || mv > target_mv + tol) bits |= kPsVoltage;
    }
    if (raw_ma > 3 && raw_ma != 0xFF) bits |= kPsCurrent;
    if (flags & 0x08) bits |= kPsOmf;
    if ((flags & 0xF1) || ((flags >> 1) & 3) > 1) bits |= kPsFlags;
    return bits;
}

}  // namespace k2::pdspec
