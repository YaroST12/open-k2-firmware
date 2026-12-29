// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Which CC lines the FUSB302 side pulls down with Rd, pure logic (host-tested in tests/test_pd_ccmode.cpp).
//
// A plain boot is fully passive: SWITCHES0 = measure
// only, no Rd ever. Any Rd while a laptop and a dock attach through the K2 costs the link its USB3 (the
// laptop sees Rd/Rd or a doubled Rd and settles at USB2 + Billboard; hardware 2026-11-03). So:
//   - plain boot: no Rd. Attach, orientation and PD are found by listening (comparator + BMC RX).
//   - PLUS / OK held at power-up (bootmode.hpp): ONE Rd pinned for the whole session (sink mode), never Rd on both lines:
//     Rd/Rd is the Debug Accessory signature, a source that sees it on a direct plug turns its Rp off and stays off until a
//     physical detach (OnePlus 120W brick, hardware 2026-11-06).
//   - an explicit active feature (charger test, PD trigger / request, Identify, protocol lab) may present
//     Rd on the ACTIVE line only, for its duration, and never while a sink is downstream (inline).
#pragma once
#include <cstdint>
#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_link.hpp"

namespace k2::pd {

// Rd lines to present: bit0 = CC1, bit1 = CC2. `pinned` = boot-mode Rd bits (0 = plain boot),
// `active_op` = an explicit active feature is running, `cc` = the active line (1/2, 0 = none yet).
constexpr std::uint8_t rd_lines(std::uint8_t pinned, bool active_op, bool inline_sink, std::uint8_t cc) {
    if (inline_sink) return 0;
    // A pinned Rd (PLUS = CC2, OK = CC1) follows the active line once one is known: the key's own Rd is hardware, ours
    // belongs where the charger is, so the charger still holds VBUS after the key is released. Never both lines: a stale
    // pinned 3 collapses to the active line, or to CC2 while none is known.
    if ((pinned & 3) != 0) return cc == 1 ? 1 : cc == 2 ? 2 : (pinned & 3) == 1 ? std::uint8_t(1) : std::uint8_t(2);
    if (active_op && cc != 0) return cc == 1 ? 1 : 2;
    return 0;
}

// The Rd lines a run start asks for (`lines`, start_rd_lines) once a boot-mode pin (`pin`, 0 = plain boot) exists: the start's
// "either line while no CC is known" would add a second Rd to the pinned one, which is the Debug Accessory signature. With a pin the
// pair collapses onto the line the pin follows (the active line `cc`, else the pinned one); a single line and a plain boot's
// pair pass through.
constexpr std::uint8_t key_rd_lines(std::uint8_t lines, std::uint8_t pin, std::uint8_t cc) {
    if (lines != 3 || (pin & 3) == 0) return lines;
    return cc == 1 ? 1 : cc == 2 ? 2 : (pin & 3) == 1 ? std::uint8_t(1) : std::uint8_t(2);
}

// A run start (charger test START, PD trigger / request entry) with no sink inline: a charger alone on the
// bottom port never turns VBUS on without Rd, and plain boot has none. Present Rd on the line that sees Rp;
// 3 = either line, none detected yet (the driver puts its Rd on one at a time, never both: fusb302 idle_rd).
// Inline: never (the sink's own Rd must be alone on the line).
constexpr std::uint8_t start_rd_lines(bool inline_sink, std::uint8_t cc) {
    if (inline_sink) return 0;
    return cc == 1 ? 1 : cc == 2 ? 2 : 3;
}

inline constexpr std::int32_t kStartVbusMv = 4500;     // the run preflight wants a live 5 V source
inline constexpr std::uint32_t kStartVbusWaitMs = 5000;  // how long Rd gets to bring VBUS up (the C135 switches it on ~190 ms after Rd; the averaged VBUS reading lagged that by seconds until 1559ae0)
inline constexpr std::uint32_t kStartContractWaitMs = 3000;  // the start's own Request (PDO 1) in flight: Accept + PS_RDY take 100-250 ms (X865, C135); never wait longer than this
inline constexpr std::uint32_t kStartCapsWaitMs = 2000;  // VBUS up, still no Source_Capabilities: PD silence this long means a non-PD source (spec tTypeCSinkWaitCap 310-620 ms; C135 ~670 ms after Rd)

// The start acts as a sink while it waits (a source whose Source_Capabilities get no GoodCRC never settles):
// Auto-CRC is on (pd::CrcDemand::run_start) and PDO 1 (5 V) is requested once, on the attached line, when the caps
// arrive. Never with a sink inline, never twice, never over a negotiation that is already running.
// What stands in the way of that Request, as bits for the black box: inline 1, no CC attached 2, sink engine busy 4,
// already requested 8, legacy-only session 16 (the source must be left without a contract). No VBUS reading is among
// them: caps arriving prove VBUS is up (a slow-ramp charger sends them at 0.6 V), and the source's
// SenderResponseTimer (24-30 ms, the C135 allows ~57) does not wait for a measurement.
constexpr std::uint8_t start_request_blockers(bool inline_sink, std::uint8_t cc, bool sink_idle, bool requested,
                                              bool legacy_only = false) {
    return std::uint8_t((inline_sink ? 1 : 0) | (cc == 0 ? 2 : 0) | (sink_idle ? 0 : 4) | (requested ? 8 : 0) |
                        (legacy_only ? 16 : 0));
}
constexpr bool start_request_wanted(bool rd_start, bool inline_sink, std::uint8_t cc, bool sink_idle, bool requested,
                                    bool legacy_only = false) {
    return rd_start && start_request_blockers(inline_sink, cc, sink_idle, requested, legacy_only) == 0;
}

// Source_Capabilities that went by while Auto-CRC was on were GoodCRC'd by the chip, and that GoodCRC starts the source's
// SenderResponseTimer (24-30 ms): only a Request stops it, silence ends in a Hard Reset (OnePlus 120W, 2026-11-06: a pd-reread's
// first caps were acked, nothing answered, Hard Reset 27 ms later, VBUS to 0.4 V for 650 ms). Whatever turned Auto-CRC on, the K2
// Requests PDO 1 itself unless the answer is somebody else's. Blockers, as bits: caps not acked 1 (the source heard nothing, no
// timer runs), a real sink inline 2 (it owns the answer), no CC attached 4, legacy-only session 8 (PD-silent: the source must be
// left without a contract), sink engine busy 16 (a negotiation is running), prepare running 32 (it re-announces, then Requests),
// requested already in this frame 64 (the run-start / resume branch just asked).
constexpr std::uint8_t acked_caps_blockers(bool acked, bool inline_sink, std::uint8_t cc, bool legacy_only, bool sink_idle,
                                           bool prep_running, bool requested_now) {
    return std::uint8_t((acked ? 0 : 1) | (inline_sink ? 2 : 0) | (cc == 0 ? 4 : 0) | (legacy_only ? 8 : 0) | (sink_idle ? 0 : 16) |
                        (prep_running ? 32 : 0) | (requested_now ? 64 : 0));
}
constexpr bool acked_caps_need_request(bool acked, bool inline_sink, std::uint8_t cc, bool legacy_only, bool sink_idle,
                                       bool prep_running, bool requested_now) {
    return acked_caps_blockers(acked, inline_sink, cc, legacy_only, sink_idle, prep_running, requested_now) == 0;
}

// Self-hold (k2/selfpower-pd-contract). A K2 that lives on the brick it tests (a key-mode boot, or the pin a warm reset
// inherited: `pin` != 0) cannot be PD-silent while attached: its Auto-CRC off meant the brick's Source_Capabilities were never
// GoodCRC'd, the source retried for 7-10 s and then went to PE_SRC_Disabled for the attach (OnePlus 120W, hardware 2026-11-06);
// reviving PD needs a detach or a Hard Reset, either one cuts VBUS and the K2 dies with it. So from the attach on the chip
// GoodCRCs, the caps get a plain 5 V Request (PDO 1) at a modest operating current within tSenderResponse, and the sink stays
// Ready answering re-announces. Never on a plain (HID-powered) boot, never with a sink inline (its answer), never in the
// PD-silent legacy session. A pin of 3 is no pin (Rd on both lines is the Debug Accessory signature).
inline constexpr std::uint16_t kSelfHoldMa = 1000;   // operating current (and max) of that Request: the K2 draws a few mA, the PDO's 3 A stays the source's
constexpr bool self_hold_wanted(std::uint8_t pin, bool inline_sink, bool legacy_only) {
    return ((pin & 3) == 1 || (pin & 3) == 2) && !inline_sink && !legacy_only;
}

// Rd is needed for the start when no sink is inline and VBUS is not up yet (unknown, -1, counts as down), or when VBUS
// pulses with no sink (k2/pd/vbus_pulse.hpp): its tops are not a source that is up, and only an Rd holds it.
[[gnu::noinline]] constexpr bool start_needs_rd(bool inline_sink, std::int32_t vbus_mv, bool vbus_pulsing) {
    return !inline_sink && (vbus_mv < kStartVbusMv || vbus_pulsing);
}

// The START reads the cable's e-marker itself (VCONN from us, SOP' on CC) only on a dead line: VBUS below vSafe0V
// (unknown counts as down) and no source's Rp on the wire. An awake source hears that traffic, and the Lenovo C135
// answered it with a Hard Reset 180 ms after the Rd that followed (hardware 2026-11-03). A pulsing VBUS is a live source
// between its pulses, not a dead line.
constexpr bool start_scan_wanted(std::int32_t vbus_mv, bool rp_on_line, bool vbus_pulsing) {
    return vbus_mv < kVSafe0Mv && !rp_on_line && !vbus_pulsing;
}

// Pace of the START's blocking wait. service() (the PD engine's receive and answer) has to run about as often as the main
// loop does (1 ms + its own register reads): a source's SenderResponseTimer is 24-30 ms (Baseus 140W ~30 ms) and the old
// 20 ms delay + a ~30 ms two-register power read made every pass ~56 ms, so the Request left too late and the source sent
// a Hard Reset (Black Box 2026-11-04). What does not need that pace runs every kStartWaitSlowMs: the attach scan (a
// full CC measurement when nothing is attached yet) and the VBUS read (one register; none once VBUS is up, the wait
// has latched that).
inline constexpr std::uint32_t kStartWaitStepMs = 1;
inline constexpr std::uint32_t kStartWaitSlowMs = 20;
constexpr bool start_wait_slow_due(std::uint32_t now, std::uint32_t last_ms) { return now - last_ms >= kStartWaitSlowMs; }
constexpr bool start_wait_vbus_due(std::uint32_t now, std::uint32_t last_ms, std::int32_t vbus_mv) {
    return vbus_mv < kStartVbusMv && start_wait_slow_due(now, last_ms);
}

inline constexpr std::uint32_t kStartWakeAfterMs = 1500;   // a PD Spec wait that took the source dark (the warm re-attach) wakes it once if VBUS is still down this long after
inline constexpr std::uint32_t kRdOffGapMs = 1500;        // THE Rd-off gap, one value everywhere (the detach hold, the wait's retry, the plain wake, a dark give-up, the warm START's emulated plug): a source needs a clean detach this long before it sees a sink again
inline constexpr std::uint32_t kStartCableReadMs = 4000;   // after the Hard Reset that shows the presented cable: how long the source gets to send its SOP' Discover Identity
inline constexpr std::uint32_t kStartVbusAttachedWaitMs = 10000;  // a charger is attached (Rp seen) but still silent: C135 after a hard reset at the Rd, 2026-11-03
constexpr std::uint32_t start_vbus_wait_ms(bool attached) { return attached ? kStartVbusAttachedWaitMs : kStartVbusWaitMs; }   // how long the wait for VBUS lasts (the screen's countdown too)

// The Rd-off gap as one timer: begin(now) when the Rd goes off, over(now) once kRdOffGapMs have passed, cancel() when anything else takes the
// line or the attach is no longer wanted. arm() is begin() for a caller with no clock at hand: the gap counts from the next over() call.
class RdGap {
public:
    [[gnu::noinline]] void begin(std::uint32_t now) { until_ = now + kRdOffGapMs; st_ = St::Run; mid_ = false; }
    void arm() { st_ = St::Lazy; }
    void cancel() { st_ = St::Idle; }
    bool active() const { return st_ != St::Idle; }
    bool mid(std::uint32_t now) {   // true once, half way through the gap: the caller logs VBUS there (did the source really lose the plug?)
        if (st_ != St::Run || mid_ || static_cast<std::int32_t>(now - (until_ - kRdOffGapMs / 2)) < 0) return false;
        return mid_ = true;
    }
    bool over(std::uint32_t now) {
        if (st_ == St::Lazy) begin(now);
        return st_ == St::Run && static_cast<std::int32_t>(now - until_) >= 0;
    }

private:
    enum class St : std::uint8_t { Idle, Lazy, Run };
    St st_ K2_BSS_INIT(St::Idle);
    std::uint32_t until_ K2_BSS_INIT(0);
    bool mid_ K2_BSS_INIT(false);
};

// Wait for the source after Rd went on: VBUS up (kStartVbusMv), then the Source_Capabilities (the run's confirmation
// proposal and its Request need them: caps arriving after the wait re-arm the confirm window, hardware 2026-11-03 run 6).
// Ready when VBUS is up and the caps are valid, or kStartCapsWaitMs after VBUS first came up (a source that does not
// speak PD). TimedOut after kStartVbusWaitMs without VBUS (the existing preflight then refuses with its own reason).
class VbusWait {
public:
    enum class State : std::uint8_t { Idle, Waiting, Ready, TimedOut };
    void begin(std::uint32_t now) { t0_ = now; up_ = false; caps_ = false; st_ = State::Waiting; }
    // `request_pending`: the sink engine is still negotiating the start's own Request. The wait then holds for up to
    // kStartContractWaitMs after the caps, so the run's preview, a refusal's release and the Runner never act on a sink
    // that is mid-exchange (one owner of the Request: hardware 2026-11-04, UGREEN X865, two Requests raced one Accept).
    State update(std::uint32_t now, std::int32_t vbus_mv, bool attached = false, bool caps_valid = false, bool request_pending = false) {
        if (st_ != State::Waiting) return st_;
        if (vbus_mv >= kStartVbusMv && !up_) { up_ = true; t_up_ = now; }
        if (up_ && caps_valid && !caps_) { caps_ = true; t_caps_ = now; }
        if (up_) {
            if (caps_valid) {
                if (!request_pending || static_cast<std::int32_t>(now - t_caps_) >= static_cast<std::int32_t>(kStartContractWaitMs)) st_ = State::Ready;
            } else if (static_cast<std::int32_t>(now - t_up_) >= static_cast<std::int32_t>(kStartCapsWaitMs)) st_ = State::Ready;
        } else if (static_cast<std::int32_t>(now - t0_) >= static_cast<std::int32_t>(start_vbus_wait_ms(attached))) st_ = State::TimedOut;
        return st_;
    }
    State state() const { return st_; }
private:
    std::uint32_t t0_ K2_BSS_INIT(0), t_up_ K2_BSS_INIT(0), t_caps_ K2_BSS_INIT(0);
    bool up_ K2_BSS_INIT(false), caps_ K2_BSS_INIT(false);
    State st_ K2_BSS_INIT(State::Idle);
};

// The detach rule of the charger test and the twin: Rd is off (the unit detached); the source has dropped its output once VBUS has been
// below vSafe0V for kDetachDarkHoldMs. At most kDetachDarkMs, and kDetachQuickMs where the source never lets go: a USB-A port has no CC
// (never_dark(): a detach that never dipped makes every later one short), or the caller says so (quick: no source list heard, VBUS never
// left 5 V). reset() = a new run (reset(true): a port with no CC, the first detach is the short one too); begin(now) = the Rd just went
// off; update() is true once the wait is over. A negative reading (no measurement) is neither a dip nor a dark line.
inline constexpr std::uint32_t kDetachDarkMs = 10000, kDetachDarkHoldMs = 300, kDetachQuickMs = 1500;
class DarkWait {
public:
    void reset(bool never_dark = false) { never_dark_ = never_dark; }
    void begin(std::uint32_t now);
    // hold_ms: how long the line must be dark; only the charger test asks a shorter one.
    bool update(std::uint32_t now, std::int32_t vbus_mv, bool quick = false, std::uint32_t hold_ms = kDetachDarkHoldMs);
    bool never_dark() const { return never_dark_; }

private:
    std::uint32_t t0_ K2_BSS_INIT(0), dark_ms_ K2_BSS_INIT(0);
    bool dark_ K2_BSS_INIT(false), dipped_ K2_BSS_INIT(false), never_dark_ K2_BSS_INIT(false);
};

// The START's wait for a source after the Rd went on, shared by the charger test and PD Spec: one VbusWait, the attach scan every
// kStartWaitSlowMs (scan_due), and ONE retry when the source never showed VBUS (retry_due, then pause() with the caller's RdGap: the caller
// takes the Rd off, gap_over() says when it may go on, restart() runs a fresh VBUS wait once the Rd is back; a refused Rd just leaves the wait
// as it was). The caller owns the Rd calls, the log and the screen's own clock. mark_retried() = a wake that stands in for the retry.
class StartWait {
public:
    using State = VbusWait::State;
    void begin(std::uint32_t now) { retry_ = paused_ = false; restart(now); }
    void restart(std::uint32_t now);
    void end() { vw_ = VbusWait(); retry_ = paused_ = false; }
    void mark_retried() { retry_ = true; }
    State state() const { return vw_.state(); }
    bool paused() const { return paused_; }
    bool retried() const { return retry_; }
    bool scan_due(std::uint32_t now);
    State update(std::uint32_t now, std::int32_t vbus_mv, bool attached = false, bool caps_valid = false, bool request_pending = false) {
        return vw_.update(now, vbus_mv, attached, caps_valid, request_pending);
    }
    bool retry_due() const { return vw_.state() == State::TimedOut && !retry_; }
    void pause(std::uint32_t now, RdGap& gap);
    void begin_gapped(std::uint32_t now, RdGap& gap) { begin(now); paused_ = true; gap.begin(now); }   // a START whose Rd is already off: the gap runs from now, the wait resumes when gap_over() says so
    bool gap_over(std::uint32_t now, RdGap& gap);

private:
    VbusWait vw_;
    std::uint32_t slow_ K2_BSS_INIT(0);
    bool retry_ K2_BSS_INIT(false), paused_ K2_BSS_INIT(false);
};

// Pre-caps SOP' attach-sniff window: on a non-spoof attach, hold Auto-CRC off (CONTROL1 = 0x67, ENSOP1 on) for up to
// kAttachSniffMs so the FUSB302 does not GoodCRC the charger's SOP' Discover Identity or drop the cable's reply.
// Ends as soon as the cable's SOP' reply arrives, Source_Capabilities arrives, or the window expires.
inline constexpr std::uint32_t kAttachSniffMs = 1000;
constexpr bool attach_sniff_hold_crc(bool active, bool spoof_armed, bool done, bool cable_valid,
                                     bool caps_acked, std::uint32_t now, std::uint32_t attach_at) {
    if (!active || spoof_armed || done || cable_valid || caps_acked) return false;
    return static_cast<std::uint32_t>(now - attach_at) < kAttachSniffMs;
}

// The cable reading (an e-marker read or a wire ACK) across the K2's own re-attaches. fusb302::physical_cable() is bound to one attach
// session, and every Rd-off / Rd-on the K2 makes itself (a charger-test unit cycle, the Rd-off gaps, the release at Done before a
// chained PD Spec, its settle and wake, a Hard Reset it sends) starts a new one: the cable read at the charger test's START was gone by
// the next unit and by the chain (hardware 2026-12-09, Baseus 140W + 5 A EPR cable: "cable: off (3 A, 20 V)", false cable-rule fails).
// k2_off(now) = the K2 just took the line down itself; a reading taken on an open line (the START's scan before the Rd) is armed the
// same way. on_attach() adopts an armed reading within kEmarkKeepMs; on_detach() keeps it only while armed. Any other detach, an inline
// sink, a different answer or the bound passing drops it (one Drop reason, logged by the caller once). Never kept while inline.
// The bound: the longest gap the K2 holds itself is a charger-test unit's dark wait (kDetachDarkMs) before unit_attach; the chain's
// settle and plain wake (3 x kRdOffGapMs) and a Hard Reset's VBUS cycle are shorter. kDetachDarkMs + 5 s covers it with the attach
// scan's pace and stays short enough that an unplug and a different charger later is not taken for the same plug.
inline constexpr std::uint32_t kEmarkKeepMs = kDetachDarkMs + 5000;
class EmarkKeep {
public:
    enum class Drop : std::uint8_t { None, Detach, Bound, Inline, Differs, NewPlug };
    // A reading. attached: taken inside a session (it is that session's); on an open line it waits for the next attach (armed).
    Drop take(std::uint16_t mv, std::uint16_t ma, bool attached, std::uint32_t now) {
        const Drop d = valid_ && (mv != mv_ || ma != ma_) ? Drop::Differs : Drop::None;
        mv_ = mv; ma_ = ma; valid_ = true; armed_ = !attached; t_ = now;
        return d;
    }
    void k2_off(std::uint32_t now) { if (valid_) { armed_ = true; t_ = now; } }
    // The session ended: kept only inside a K2 gap that is still within the bound.
    Drop on_detach(std::uint32_t now, bool inline_sink) {
        if (!valid_) return Drop::None;
        if (inline_sink) return drop(Drop::Inline);
        if (!armed_) return drop(Drop::Detach);
        return expired(now) ? drop(Drop::Bound) : Drop::None;
    }
    // A new session: true = adopt the reading (mv / ma); why = the reason one was dropped instead.
    bool on_attach(std::uint32_t now, bool inline_sink, Drop& why) {
        why = Drop::None;
        if (!valid_) return false;
        why = inline_sink ? Drop::Inline : !armed_ ? Drop::NewPlug : expired(now) ? Drop::Bound : Drop::None;
        if (why != Drop::None) { drop(why); return false; }
        armed_ = false; t_ = now;
        return true;
    }
    Drop drop_inline() { return valid_ ? drop(Drop::Inline) : Drop::None; }
    // Between the K2's Rd-off and the attach it is waiting for: the reading stands in for the session's.
    bool live(std::uint32_t now, bool inline_sink) const { return valid_ && armed_ && !inline_sink && !expired(now); }
    std::uint32_t age(std::uint32_t now) const { return now - t_; }
    std::uint16_t mv() const { return mv_; }
    std::uint16_t ma() const { return ma_; }
    bool valid() const { return valid_; }

private:
    bool expired(std::uint32_t now) const { return now - t_ > kEmarkKeepMs; }
    Drop drop(Drop d) { valid_ = armed_ = false; return d; }
    std::uint32_t t_ K2_BSS_INIT(0);
    std::uint16_t mv_ K2_BSS_INIT(0), ma_ K2_BSS_INIT(0);
    bool valid_ K2_BSS_INIT(false), armed_ K2_BSS_INIT(false);
};

}  // namespace k2::pd
