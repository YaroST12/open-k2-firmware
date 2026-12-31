// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fast-charge trigger engine, see k2/fastcharge/fc_engine.hpp. Pure logic over fc::Env; no hardware here.
#include "k2/fastcharge/fc_engine.hpp"

#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/afc.hpp"
#include "k2/pd/pd_link.hpp"

#include <cstdlib>
#include "k2/core/strpack.hpp"

namespace k2::fc {

namespace {
constexpr std::uint32_t kDischargeMs = 100, kFloatDpMs = 100, kBiasMs = 50;   // HVDCP handshake, method A
constexpr std::uint32_t kRedetectHoldMs = 500;   // a new D+/D- detection after a session: both lines 0 V for this long (inferred)
constexpr std::uint32_t kDropTimeoutMs = 2000, kDropPollMs = 10;
constexpr std::uint32_t kPreHoldMs = 300;        // an early bias nobody asks for again within this is released
constexpr int kPreMinMv = 4750, kPreMaxMv = 5500;   // vSafe5V: a dip or a rise under an early bias releases the lines
constexpr std::uint32_t kBandTimeoutMs = 3000, kLostMs = 1000, kPrevHoldMs = 1000;
constexpr std::uint32_t kScpJoinSettleMs = 2000;   // FCP 12 V -> 5 V on a join; past it the join falls back to a fresh SCP start
constexpr std::uint32_t kScpJoinBaselineMs = 300;  // then this long at vSafe5V before the first SCP read (the units' Baseline floor)
constexpr std::uint32_t kScpRbLateMs = 200, kScpRbRetryMs = 50;   // SCP set readback: see scp_readback(); the pause between two pairs
constexpr int kScpRbMoveMv = 10;                                  // least VBUS move that counts for a small step
constexpr std::uint32_t kQc3JoinSettleMs = 8000;   // QC2 back to 5 V on a QC3 join: an unloaded output falls slowly (the Runner's own release wait)
constexpr std::uint32_t kQc3TransitionMs = 12000;
constexpr std::uint32_t kQc3GapMs = 20;     // least time between two polls of the pulse loop; a new target from a still level does not wait for it (set_target)
constexpr std::uint32_t kQc3StillMs = 500;  // Baseus starts slewing ~200 ms after the pulses
constexpr std::uint32_t kQc3PlusDeadMs = 300;   // ... and this for a QC3+ batch after one that moved nothing, VBUS still at the entry level
constexpr int kQc3SwingMv = 250;              // two rest values at most this far apart (one QC3 step) can be one level swinging
// QC3+ pulses that left VBUS where it was: three probe batches of a session that never moved (every QC3+ charger seen moved on its first),
// or about 1 V worth once it had.
constexpr int kQc3NoResponsePulses = 50, kQc3NoAnswerPulses = 30;
// QC3 entry: 1000 ms after the handshake, then D+ 0.6 V / D- 3.3 V and 200 ms before pulsing.
// QC2 5 V state (D- low) before the continuous-mode levels. 1000 ms had no recorded reason; settle times are unknown (QC_RESEARCH 2).
constexpr std::uint32_t kQc3EnterWaitMs = 200, kQc3BaselineMs = 200;
constexpr int kQc3BatchPulses = 4;       // 4 x 4.5 ms: a blocking list stays under 20 ms
constexpr int kQc3MaxDownLeadMv = 2000;  // most unarrived QC3 down: a slow unloaded output 4 V behind got VBUS cut (OnePlus 120W USB-A)
constexpr int kQc3PlusBatchPulses = 50;
constexpr int kPlusCoarseMoveMv = 150;   // a QC3+ up batch moving this much at 2.5 x the nominal per pulse is QC3-sized
constexpr int kQc3CoarseMinPulses = 5;   // up pulses a batch needs before its per-pulse step can call the charger QC3-like
// A QC3 floor (OnePlus 120W, 2026-12-15: 9 V -> 5.025 V, then every 7-pulse batch moved VBUS 3 mV or less): this many settled down
// pulses with no move, from a charger that answered down pulses this session or sits at 5 V.
constexpr int kQc3FloorPulses = 3;
constexpr int kQc3MoveMv = 15, kQc3ProbePulses = 10;   // movement worth counting; size of the step-learning batch  // 50 x 90 us = 4.5 ms
constexpr int kMinQc3Mv = 3600;
// A Class A charger asked for more than its 12 V top (QC3 Class B ramp): it climbs to 12 V and then ignores every pulse. Two settled up
// batches that left VBUS in the 12 V band unmoved end the session as NoBand (what the 12 s band timeout ends it as, ~10 s sooner). A QC3
// charger whose top is under a 12 V target's pass band ends the same way.
constexpr int kQc3ClassAMaxMv = 12000, kQc3ClassABandMv = 11400, kQc3DeadBatches = 2;
constexpr int kQc3StepSameMv = 5;   // two readings of the same QC3 step
constexpr bool vooc_family(Proto p) { return p == Proto::Vooc || p == Proto::SuperVooc || p == Proto::SuperVooc65; }
constexpr std::uint32_t kVoocRxTimeoutUs = 15000;  // one listen slice per poll: long, a frame that falls between slices is lost
constexpr int kVoocGuardMv = 5000;                 // abort above 110 % of this (5.5 V): the K2 never asks a VOOC adapter for more
constexpr std::uint32_t kUfcsSilenceMs = 500;      // a running session that hears nothing at all for this long is lost
constexpr std::uint32_t kUfcsBusyRetryMs = 100;    // Refuse "busy": the Request again after this (the standard names no wait)
constexpr std::uint32_t kUfcsExitMs = 200;         // Exit_UFCS_Mode: the sink's check window (reference 5.3), the cap on the ACK wait
constexpr std::uint32_t kUfcsNoPingMs = 150;       // past the source's tWaitPing (110-120 ms): it left UFCS mode without us
constexpr int kUfcsTries = 3;                      // asks per phase (Get_Output_Capabilities, Request) before "no response"
// Quiet behind the last frame heard (our ACK goes out with it) before a question. The reference asks 12 ms at most; an Anker A120M asked
// 1 ms behind our ACK sent its last message again without its payload, then a Soft_Reset (2026-12-30).
constexpr std::uint32_t kUfcsAskQuietMs = 20;
constexpr std::uint32_t kUfcsLastAsksMs = 2500;    // stop(ask): the Exit goes out this long after it at the latest
constexpr std::uint32_t kUfcsBlameMs = 2000;       // a reset or loss this soon after a question is logged as following it
// The opener's retransmit interval, the listen window before "no response" and the opener code are the
// UFCS tuner's (k2/fastcharge/ufcs_tune.hpp; defaults 20 ms, 500 ms, Get_Output_Capabilities). The first
// ufcs::kFastTries openers go out at the retransmit pace (inferred), the rest at the keep-alive
// pace so a slow source is not flooded. A source's UFCS side may need hundreds of ms after the handshake
// to start (nothing in the reference bounds it), and the old ~60 ms window could not tell "silent" from "late".
constexpr std::uint32_t kVivoStepMs = 50, kVivoTickMs = 100, kVivoEntryMs = 2000, kVivoSilenceMs = 2000;
constexpr int kVivoRampMv = 100, kVivoReleaseSends = 3, kVivoMaxNotices = 4;
constexpr std::uint32_t kAfcRetryLowMs = 100; // D- low before the one retry of an unanswered first exchange
bool g_accp_reset = false;   // accp_exit_set(0): the A/B knob, RAM only
}  // namespace

void accp_exit_set(std::uint8_t mode) { g_accp_reset = mode == 0; }
std::uint8_t accp_exit_mode() { return g_accp_reset ? 0 : 1; }

const char* name(Proto p) {
    static constexpr auto kNames = strpack::texts<
        "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"
>;
    const auto i = static_cast<std::size_t>(p);
    return i < std::size(kNames) ? kNames[i] : "?";
}

const char* name(State s) {
    static constexpr auto kNames = strpack::texts<"idle", "negotiating", "active", "failed">;
    const auto i = static_cast<std::size_t>(s);
    return i < std::size(kNames) ? kNames[i] : "?";
}

const char* log_name(State s, Fail f) {
    return s == State::Failed && f == Fail::Detected ? K2_P("detected") : name(s);
}

const char* name(Fail f) {
    static constexpr auto kNames = strpack::texts<
        "none", "need confirm", "over limit", "no power monitor", "busy", "unsupported",
        "no handshake", "no response", "voltage not reached", "overvoltage", "source lost", "aborted",
        "PD or load active", "no answer", "handshake ok", "detected", "acked, no change",
        "set not taken", "no VBUS", "no ready answer"
>;
    const auto i = static_cast<std::size_t>(f);
    return i < std::size(kNames) ? kNames[i] : "?";
}

Fail Engine::validate(Proto p, int& target_mv, bool confirmed) const {
    const int ceiling = env_.ceiling_mv();
    if (ceiling <= 0) return Fail::NoMonitor;
    if (env_.hv_locked() && target_mv > kLockMv) return Fail::OverLimit;   // the HID-cable loop 5 V lock
    switch (p) {
    case Proto::Qc2:
        if (!qc::qc2_levels(target_mv)) return Fail::Unsupported;
        if (target_mv > ceiling) return Fail::OverLimit;
        break;
    case Proto::Qc3:
    case Proto::Qc3Plus:
        if (target_mv < kMinQc3Mv) return Fail::Unsupported;
        target_mv = qc::clamp_qc3_mv(target_mv, ceiling);
        if (target_mv < kMinQc3Mv) return Fail::OverLimit;
        break;
    case Proto::Fcp:
        if (!accp::fcp_vout_code(target_mv)) return Fail::Unsupported;
        if (target_mv > ceiling) return Fail::OverLimit;
        break;
    case Proto::Scp:
        // 11 V unless the adapter's own limit registers (read by an earlier session) say it goes higher or lower.
        target_mv = accp::clamp_scp_mv(target_mv, ceiling, caps_.scp.valid ? caps_.scp.max_mv : accp::kScpMaxMv);
        if (target_mv < accp::kScpMinMv) return Fail::OverLimit;
        break;
    case Proto::Afc:
        if (!afc::afc_byte(target_mv)) return Fail::Unsupported;
        if (target_mv > ceiling) return Fail::OverLimit;
        break;
    case Proto::Ufcs:
        if (target_mv < ufcs::kMinMv || target_mv > ceiling) return Fail::OverLimit;
        target_mv = ufcs::units_to_mv(ufcs::mv_to_units(target_mv));
        break;
    case Proto::Vivo:   // 5 V, or 7..11 V (the unidentified-charger window)
        target_mv = (target_mv + 50) / 100 * 100;
        if (target_mv != vivo::kSafeMv && (target_mv < vivo::kStartMv || target_mv > vivo::kUnidentifiedMaxMv))
            return Fail::Unsupported;
        if (target_mv > ceiling) return Fail::OverLimit;
        break;
    case Proto::Vooc:
    case Proto::SuperVooc:
    case Proto::SuperVooc65:
        target_mv = kConfirmAboveMv;   // the adapter is only listened to: the output stays at 5 V
        break;
    default:
        return Fail::Unsupported;
    }
    if (target_mv > kConfirmAboveMv && !confirmed) return Fail::NeedConfirm;
    return Fail::None;
}

bool Engine::reg_read(std::uint8_t reg, std::uint8_t& out) {
    const auto tx = accp::read_frame(reg);
    std::uint8_t rx[3] = {};
    if (!env_.xfer(tx, rx)) return false;
    const auto v = accp::parse_read(rx);
    if (!v) return false;
    out = *v;
    acked_ = true;
    return true;
}

bool Engine::reg_write(std::uint8_t reg, std::uint8_t val) {
    const auto tx = accp::write_frame(reg, val);
    std::uint8_t rx[2] = {};
    if (!env_.xfer(tx, rx) || !accp::parse_write_ack(rx)) return false;
    acked_ = true;
    return true;
}

bool Engine::reg_write16(std::uint8_t reg, std::uint16_t val) {
    const auto tx = accp::write16_frame(reg, val);
    std::uint8_t rx[2] = {};
    if (!env_.xfer(tx, rx) || !accp::parse_write_ack(rx)) return false;
    acked_ = true;
    return true;
}

// The register scripts. FCP: read caps (must be non-zero), write voltage, current,
// enable. SCP: type checks, limits (logged only), control bytes, initial 5 V / 3.5 A, then the target.
void Engine::build_script() {
    using Op = Action::Op;
    using Chk = Action::Chk;
    script_n_ = 0;
    scp_lone_ = false;
    auto add = [&](Op op, Chk chk, std::uint8_t reg, std::uint16_t val, std::uint16_t wait) {
        if (script_n_ < script_.size()) script_[script_n_++] = {op, chk, reg, val, wait};
    };
    auto set_v = [&](int mv) {
        if (scp_short_ == Short::On && mv > accp::kScpMaxMv8 && std::abs(mv - entry_mv_) >= kScpSetTolMv) {   // the one write it was seen to follow
            scp_lone_ = true;
            return add(Op::Write16, Chk::Soft, accp::kRegScpVapply, static_cast<std::uint16_t>(mv), 0);
        }
        add(Op::Write, Chk::None, accp::kRegScpVset, accp::hi8(mv), 0);
        add(Op::Write, Chk::None, accp::kRegScpVset + 1, accp::lo8(mv), 0);
        // FH22 USB-A: the applied set takes only a multi-byte write; adapters that refuse it (NACK) keep the paths below.
        add(Op::Write16, Chk::Soft, accp::kRegScpVapply, static_cast<std::uint16_t>(mv), 0);
        // Anker Prime A2343: only the 8-bit register moves the output (16-bit writes are stored and ignored).
        if (mv <= accp::kScpMaxMv8) add(Op::Write, Chk::None, accp::kRegScpVset8, accp::scp_vset8(mv), 0);
    };
    if (proto_ == Proto::Fcp) {
        if (state_ == State::Negotiating && phase_ != Phase::Script && phase_ != Phase::Band)
            add(Op::Read, Chk::NonZero, accp::kRegFcpCaps, 0, 0);
        add(Op::Write, Chk::None, accp::kRegFcpVout, *accp::fcp_vout_code(target_mv_), 10);
        add(Op::Write, Chk::Soft, accp::kRegFcpIout, accp::kFcpIoutCode, 10);   // refused with a NACK by some adapters; the voltage write still counts
        add(Op::Write, Chk::None, accp::kRegFcpVoutEn, 1, 0);
    } else if (proto_ == Proto::Scp) {
        // The identifying reads once per session, the init once (a retarget of a kept detect session starts with it), later levels
        // only move the voltage (and the current limit when it changed).
        if (!scp_read_) {
            scp_read_ = true;
            add(Op::Read, Chk::Bit4Set, accp::kRegScpType0, 0, 0);
            add(Op::Read, Chk::Log, accp::kRegScpType1, 0, 0);
            for (std::uint8_t r = 0; r < 8; r++) add(Op::Read, Chk::Log, accp::kRegScpLimits + r, 0, 0);
        }
        if (scp_ma_ <= 0) return;   // detect only: type bits and limits read, nothing written
        if (caps_.scp.valid) scp_ma_ = std::min(scp_ma_, caps_.scp.max_ma);   // a first script patches this after its limit read
        const auto iset = [&] {
            add(Op::Write, Chk::None, accp::kRegScpIset, accp::hi8(scp_ma_), 0);
            add(Op::Write, Chk::None, accp::kRegScpIset + 1, accp::lo8(scp_ma_), 0);
            add(Op::Write, Chk::None, accp::kRegScpIset8, static_cast<std::uint8_t>(std::min(255, scp_ma_ / 50)), 0);
            scp_iset_ma_ = scp_ma_;
        };
        bool init = false;
        if (!scp_on_) {
            scp_on_ = init = true;
            add(Op::Write, Chk::None, accp::kRegScpCtrl0, accp::kScpCtrl0Enable, accp::kScpEnableWaitMs);
            add(Op::Write, Chk::None, accp::kRegScpCtrl1, accp::kScpCtrl1Value, 0);
            set_v(accp::kScpInitMv);
            iset();
        } else if (scp_ma_ != scp_iset_ma_) {
            iset();
        }
        if (!(init && target_mv_ == accp::kScpInitMv)) set_v(target_mv_);
    }
}

void Engine::begin_script() {
    script_i_ = 0;
    go(Phase::Script, 0);
}

// The current limit written before the target is held to the adapter's reported maximum; the write actions were built
// before the limit registers were read, so they are rewritten in place.
void Engine::patch_scp_current() {
    scp_ma_ = std::min(scp_ma_, caps_.scp.max_ma);
    scp_iset_ma_ = scp_ma_;
    for (std::size_t i = script_i_ + 1; i < script_n_; i++) {
        Action& w = script_[i];
        if (w.op != Action::Op::Write) continue;
        if (w.reg == accp::kRegScpIset) w.val = accp::hi8(scp_ma_);
        else if (w.reg == accp::kRegScpIset + 1) w.val = accp::lo8(scp_ma_);
        else if (w.reg == accp::kRegScpIset8) w.val = static_cast<std::uint8_t>(std::min(255, scp_ma_ / 50));
    }
}

void Engine::run_script() {
    using Chk = Action::Chk;
    const Action& a = script_[script_i_];
    std::uint8_t v = 0;
    if (a.op == Action::Op::Read) {
        if (!reg_read(a.reg, v)) return abort(Fail::NoResponse);
        env_.log_reg(a.reg, v);
        if (proto_ == Proto::Scp && a.reg >= accp::kRegScpLimits && a.reg < accp::kRegScpLimits + scp_lim_.size()) {
            scp_lim_[a.reg - accp::kRegScpLimits] = v;
            if (a.reg == accp::kRegScpLimits + scp_lim_.size() - 1) {   // the whole block is in: the adapter's capabilities
                caps_.scp = accp::scp_caps_decode(scp_lim_);
                if (caps_.scp.valid && scp_ma_ > 0) {
                    // Never ask above what it reported: a target past its maximum ends the session before anything is written,
                    // the current limit is lowered to its maximum.
                    if (target_mv_ > caps_.scp.max_mv) return abort(Fail::OverLimit);
                    patch_scp_current();
                }
            }
        }
        if ((a.chk == Chk::NonZero && v == 0) || (a.chk == Chk::Bit4Set && (!accp::scp_supported(v) || v == 0xFF))) {   // 0xFF: an idle/floating line, not a register
            return abort(Fail::Unsupported);
        }
        if (a.chk == Chk::Bit4Set) joined_ = false;   // the joined session answers SCP: it is the session from here on
    } else {
        const bool wide = a.op == Action::Op::Write16;
        const bool acked = wide ? reg_write16(a.reg, a.val) : reg_write(a.reg, static_cast<std::uint8_t>(a.val));
        if (wide) {
            env_.log_write(a.reg, accp::hi8(a.val), acked);
            env_.log_write(static_cast<std::uint8_t>(a.reg + 1), accp::lo8(a.val), acked);
        } else {
            env_.log_write(a.reg, static_cast<std::uint8_t>(a.val), acked);
        }
        if (!acked && a.chk != Chk::Soft) return abort(Fail::NoResponse);
        if (wide) scp_wide_ = acked;
        if (wide && !acked && scp_lone_) return scp_full_set();
    }
    due_ms_ = env_.now_ms() + a.wait_ms;
    if (++script_i_ < script_n_) return;
    if (proto_ == Proto::Scp && scp_ma_ <= 0) return abort(Fail::Detected);   // every identifying read answered
    band_ms_ = env_.now_ms();
    keep_fail_ = 0;
    if (proto_ == Proto::Scp) {
        adapter_mv_ = 0;   // the set readback judged below must come after this script's writes
        rb_seen_ = rb_match_ = false;
        scp_rest_mv_ = std::max(0, env_.vbus_mv());
        keep_i_ = 0;
        phase_ = Phase::ScpKeep;
        due_ms_ = band_ms_;
    } else {
        phase_ = Phase::Band;
    }
}

// SCP watchdog: ACCP traffic at least every 100 ms (the charger drops out after 500 ms of silence).
// Cycles through the 16-bit voltage (0xB8/0xB9) and current (0xBA/0xBB) readbacks, one byte a pass. Right after a level's writes the two
// voltage bytes are read back to back, again every kScpRbRetryMs until the set is judged (scp_readback).
void Engine::keep_alive() {
    static constexpr std::uint8_t kRegs[4] = {accp::kRegScpVread, accp::kRegScpVread + 1, accp::kRegScpIread,
                                              accp::kRegScpIread + 1};
    std::uint8_t v = 0;
    if (reg_read(kRegs[keep_i_], v)) {
        keep_fail_ = 0;
        keep_raw_[keep_i_] = v;
        if (keep_i_ == 1) { adapter_mv_ = accp::be16(keep_raw_[0], keep_raw_[1]); scp_readback(); }
        if (keep_i_ == 3) adapter_ma_ = accp::be16(keep_raw_[2], keep_raw_[3]);
    } else if (++keep_fail_ >= 3) {
        return abort(env_.vbus_mv() >= target_mv_ * 85 / 100 ? Fail::NoResponse : Fail::SourceLost);   // relative to the target
    }
    keep_i_ = (keep_i_ + 1) % 4;
    due_ms_ = env_.now_ms() + accp::kScpKeepAliveMs;
    if (rb_seen_ || state_ != State::Negotiating) return;
    if (keep_fail_) { keep_i_ = 0; return; }   // a miss keeps the pace: three of them take as long as ever
    if (keep_i_ == 1) due_ms_ -= accp::kScpKeepAliveMs;
    else { keep_i_ = 0; due_ms_ -= accp::kScpKeepAliveMs - kScpRbRetryMs; }
}
// Is the level's set readback good to judge the band with? A match counts at once only when VBUS moved with it: some adapters echo a
// set they do not follow, and then a second match kScpRbLateMs after the writes is asked, as long as a mismatch is read again before
// it is believed (an adapter whose registers lag its ACK).
void Engine::scp_readback() {
    const bool late = env_.now_ms() - band_ms_ >= kScpRbLateMs, match = std::abs(adapter_mv_ - target_mv_) <= kScpSetTolMv;
    const bool moved = match && scp_moved(env_.vbus_mv());
    if (late && scp_lone_ && !moved) return scp_full_set();
    if (match ? moved || (late && rb_match_) : late) rb_seen_ = true;
    rb_match_ = match;
}
// The short set was refused or not followed: this level again with every write, and no short set for the rest of the session.
void Engine::scp_full_set() {
    scp_short_ = Short::Never;
    build_script();
    begin_script();
}
// VBUS went toward the target since the level was asked: half the step, 100 mV of a large one.
bool Engine::scp_moved(int vbus) const {
    const int step = target_mv_ - entry_mv_, up = step > 0 ? vbus - entry_mv_ : entry_mv_ - vbus;
    return up >= std::clamp(std::abs(step) / 2, kScpRbMoveMv, kScpNoChangeMv);
}

// Send the message built in utx_ and keep it until its ACK arrives (reverse-engineered: every message
// that is not an ACK / NCK is acknowledged; no ACK within the receive window means the same frame, same number, goes out again).
void Engine::ufcs_track(std::size_t n, UKind kind, std::uint32_t now) {
    utx_n_ = static_cast<std::uint8_t>(n);
    utx_kind_ = kind;
    utx_id_ = uid_;
    utx_ms_ = now;
    uretx_ = 0;
    env_.ufcs_send({utx_.data(), n});
}

void Engine::ufcs_send_ctl(std::uint8_t cmd, UKind kind) {
    ufcs_track(ufcs::encode_control(utx_, cmd, uid_, env_.ufcs_tuner()), kind, env_.now_ms());
}

void Engine::ufcs_send_request(int pos, int mv, int ma) {
    ufcs_track(ufcs::encode_request(utx_, uid_, pos, mv, ma, env_.ufcs_tuner()), UKind::Main, env_.now_ms());
    prev_mv_ = std::max(prev_mv_, applied_mv_);
    applied_mv_ = mv;
    change_ms_ = env_.now_ms();
}

// The message sent last again, same number (no ACK, or an NCK).
void Engine::ufcs_resend(std::uint32_t now) {
    const std::span<const std::uint8_t> pending{ux_.data(), ux_n_};   // a half frame the source started, if any
    ++uretx_;
    env_.log_ufcs_retry(ufcs_what(), phase_ == Phase::UfcsPing && utx_kind_ == UKind::Main ? utries_ : uretx_, pending);
    utx_ms_ = now;
    env_.ufcs_send({utx_.data(), utx_n_});
}

const char* Engine::ufcs_what() const {
    switch (utx_kind_) {
    case UKind::Keep: return "ping";
    case UKind::Refuse: return K2_P("refuse");
    case UKind::Soft: return "soft";
    case UKind::Main: break;
    }
    return phase_ == Phase::UfcsPing ? "open" : phase_ == Phase::UfcsCaps ? "caps" : "req";
}

// A fresh negotiation: numbering from 0, nothing in flight, nothing owed.
void Engine::ufcs_clear() {
    uid_ = 0;
    utx_n_ = 0;
    uretx_ = 0;
    uwait_ = false;
    usoft_ = false;
    usrst_ = false;
    upend_ = UPend::None;
    uref_ = false;
    usrc_valid_ = false;
    uecho_ = uheard_ = false;
    ubusy_retried_ = false;
}

// The information questions (reference 4.2), one at a time in the gaps of the keep-alive. They are not tracked in utx_: a Request, a
// Ping and the Exit go out as if none were in the air. No retransmit, no retry: an answer, a Refuse or kResponseWaitMs of silence ends one.
[[gnu::noinline]] void Engine::ufcs_ask(std::uint32_t now) {
    if (uleave_ && now - phase_ms_ >= kUfcsLastAsksMs) return ufcs_exit();   // a source that never leaves a gap
    if (uq_) {
        const bool accepted = caps_.msgs.state[uq_ - 1u] == ufcs::Answer::Accepted;   // a Verify_Request, its response due
        if (now - uq_ms_ < (accepted ? ufcs::kVerifyWaitMs : ufcs::kResponseWaitMs)) return;
        if (accepted) uq_ = 0;
        else ufcs_answered(uq_ - 1, ufcs::Answer::Silent, 0, {});
        return;
    }
    if (!uasks_ || now - ulast_rx_ < kUfcsAskQuietMs) return;
    if (uleave_ && (uq_muted_ || phase_ != Phase::UfcsKeep)) return ufcs_exit();   // the source reset the link: no more questions
    // Holding a level, nothing in flight or owed, and the next Ping not about to be due.
    if (phase_ != Phase::UfcsKeep || uq_muted_ || utx_n_ > 0 || uref_ || upend_ != UPend::None || now + ufcs::kAckWaitMs >= due_ms_) return;
    const int a = ufcs::next_ask(caps_.msgs, uasks_);
    if (a < 0) {
        if (uleave_) ufcs_exit();
        return;
    }
    caps_.msgs.state[static_cast<std::size_t>(a)] = ufcs::Answer::Pending;
    uq_ = uq_last_ = static_cast<std::uint8_t>(a + 1);
    uq_ms_ = now;
    usrc_valid_ = false;   // its answer is no retransmission of the message before it, even under the same number
    const std::uint8_t cmd = ufcs::kAskDefs[static_cast<std::size_t>(a)].cmd;
    const ufcs::Tuner& tn = env_.ufcs_tuner();
    std::array<std::uint8_t, ufcs::kAskDataMax + 6> b{};
    std::size_t n;
    if (a < ufcs::kAsksInfo) {
        n = ufcs::encode_control(b, cmd, uid_, tn);
    } else {
        std::array<std::uint8_t, ufcs::kAskDataMax> p{};
        n = ufcs::encode_data(b, cmd, {p.data(), ufcs::ask_data(a, env_.entropy(), p)}, uid_, tn);
    }
    env_.ufcs_send({b.data(), n});
    uid_ = static_cast<std::uint8_t>((uid_ + 1) & 0xF);   // the number is used up: its ACK matches nothing tracked
}

// A message that answers a question (data of its kind, a Refuse naming it, or an Accept while no Request is open): recorded, and
// nothing else comes of it.
[[gnu::noinline]] bool Engine::ufcs_reply(const ufcs::Frame& f) {
    if (!f.data) {
        if (f.cmd != ufcs::kCtlAccept || phase_ != Phase::UfcsKeep || uq_ <= ufcs::kAsksInfo) return false;
        ufcs_answered(uq_ - 1, ufcs::Answer::Accepted, 0, {});
        return true;
    }
    int a = -1;
    if (f.cmd == ufcs::kDataRefuse) {
        ufcs::Refusal r;
        if (ufcs::decode_refuse(f.payload, r)) a = ufcs::ask_of_refusal(caps_.msgs, r);
        if (a >= 0) ufcs_answered(a, ufcs::Answer::Refused, r.reason, {});
    } else {
        a = ufcs::ask_of_reply(caps_.msgs, f.cmd);
        if (a >= 0) ufcs_answered(a, ufcs::Answer::Answered, 0, f.payload);
    }
    return a >= 0;
}

[[gnu::noinline]] void Engine::ufcs_answered(int ask, ufcs::Answer how, std::uint8_t reason, std::span<const std::uint8_t> payload) {
    ufcs::record(caps_.msgs, ask, how, reason, payload);
    if (uq_ == ask + 1 && !(how == ufcs::Answer::Accepted && ask == ufcs::kAskVerify)) uq_ = 0;
    env_.log_ufcs_info(ask, caps_.msgs);
}

// The source reset the link, or is gone, soon after a question: said in the log, and it is asked nothing more.
[[gnu::noinline]] void Engine::ufcs_blame() {
    const std::uint32_t ms = env_.now_ms() - uq_ms_;
    if (!uq_last_ || ms >= kUfcsBlameMs) return;
    env_.log_ufcs_after(uq_last_ - 1, ms);
    uq_muted_ = true;
    uq_last_ = 0;
    if (uq_) ufcs_answered(uq_ - 1, ufcs::Answer::Silent, 0, {});
}

// A main message was answered before its ACK came (the source skipped it): the answer counts as the ACK.
void Engine::ufcs_implicit_ack() {
    if (utx_n_ > 0 && utx_kind_ == UKind::Main) {
        utx_n_ = 0;
        uid_ = static_cast<std::uint8_t>((uid_ + 1) & 0xF);
    }
}

void Engine::rx_shift(std::size_t n) {
    if (n == 0) return;
    for (std::size_t i = n; i < ux_n_; ++i) ux_[i - n] = ux_[i];
    ux_n_ -= n;
}

// Next complete frame from the receive accumulator (valid until the next call), false when none yet.
bool Engine::ufcs_take(ufcs::Frame& f) {
    rx_shift(ux_drop_);
    ux_drop_ = 0;
    if (ux_n_ < ux_.size()) ux_n_ += env_.ufcs_recv(std::span(ux_).subspan(ux_n_));
    for (;;) {
        std::size_t used = 0;
        auto why = ufcs::Why::None;
        const auto r = ufcs::decode({ux_.data(), ux_n_}, f, used, &why, env_.ufcs_tuner());
        if (r == ufcs::Parse::Ok) {
            const std::size_t len = f.data ? f.payload.size() + 6 : 5;
            if (used > len) env_.log_ufcs_drop({ux_.data(), ux_n_}, used - len, ufcs::Why::NoSync);   // noise ahead of the sync
            ux_drop_ = used;
            return true;
        }
        if (used == 0 && ux_n_ == ux_.size()) { used = ux_n_; why = ufcs::Why::Overflow; }   // a full buffer without a frame is garbage
        if (used > 0) {
            env_.log_ufcs_drop({ux_.data(), ux_n_}, used, why);
            rx_shift(used);
        }
        if (r == ufcs::Parse::Need) return false;
    }
}

// Every message except Ack / Nack is acknowledged with the sender's message id.
// The ACK of our tracked message: the numbering moves on. Strictly by message number; any other ACK is stray.
void Engine::ufcs_on_ack(const ufcs::Frame& f, std::uint32_t now) {
    if (utx_n_ == 0 || f.id != utx_id_) return;
    const UKind kind = utx_kind_;
    utx_n_ = 0;
    if (kind == UKind::Soft) {   // both sides restarted their counters (8.2.3.5); the exchange begins again
        ufcs_source_reset(now);
        return;
    }
    uid_ = static_cast<std::uint8_t>((uid_ + 1) & 0xF);
    if (kind == UKind::Keep) usoft_ = false;
    if (kind != UKind::Main) return;
    if (phase_ == Phase::UfcsPing) {                       // the opener was heard
        utries_ = 1;
        if (env_.ufcs_tuner().opener == ufcs::kCtlGetOutputCap) {
            go(Phase::UfcsCaps, ufcs::kResponseWaitMs);   // it was the capabilities request itself
            uwait_ = true;
        } else {
            go(Phase::UfcsCaps, 0);
            upend_ = UPend::Caps;                         // the capabilities request follows after tMsgTransDelay
            upend_ms_ = now + ufcs::kMsgTransDelayMs;
        }
    } else if (phase_ == Phase::UfcsCaps || phase_ == Phase::UfcsRequest) {
        uwait_ = true;                                    // the answer is due within tReceiverResponse (plus slack)
        due_ms_ = now + ufcs::kResponseWaitMs;
    }
}

// Both sides have cleared their state: numbering from 0, nothing in flight, the contract void. In every phase of a
// live session (Request, Power wait, Keep) the opening starts over: the opener (Ping), Get_Output_Capabilities,
// then the Request for the current target. A source that resets again before its Power_Ready is not answered with
// a third try (see ufcs_on_msg).
[[gnu::noinline]] void Engine::ufcs_source_reset(std::uint32_t now) {
    ufcs_blame();
    uid_ = 0;
    utx_n_ = 0;
    uretx_ = 0;
    uwait_ = false;
    uref_ = false;
    usrc_valid_ = false;
    utries_ = 0;
    go(Phase::UfcsPing, env_.ufcs_tuner().retry_ms);
    upend_ = uleave_ ? UPend::None : UPend::Ping;   // behind stop(ask) there is nothing to open again: the Exit follows (ufcs_ask)
    upend_ms_ = now + ufcs::kMsgTransDelayMs;
}

// A message of the source that is not an ACK / NCK (already acknowledged by the caller).
void Engine::ufcs_on_msg(const ufcs::Frame& f, std::uint32_t now) {
    if (ufcs_reply(f)) return;
    if (!f.data) {
        switch (f.cmd) {
        case ufcs::kCtlSoftReset:
            if (usrst_) return ufcs_give_up(phase_ == Phase::UfcsKeep || phase_ == Phase::UfcsPower ? Fail::SourceLost : Fail::NoResponse);
            usrst_ = true;
            return ufcs_source_reset(now);
        case ufcs::kCtlAccept:
            if (phase_ != Phase::UfcsRequest) return;
            ufcs_implicit_ack();
            uwait_ = false;
            upend_ = UPend::None;
            return go(Phase::UfcsPower, ufcs::kPowerWaitMs);   // tPowerSupply: Power_Ready comes before VBUS is judged
        case ufcs::kCtlPowerReady:
            if (phase_ != Phase::UfcsPower) return;
            usoft_ = false;
            usrst_ = false;
            band_ms_ = now;
            lost_ms_ = 0;
            return go(Phase::UfcsKeep, ufcs::kKeepaliveMs);
        default: break;
        }
    } else if (f.cmd == ufcs::kDataOutputCap) {
        const std::size_t n = ufcs::decode_caps(f.payload, caps_.ufcs);
        if (phase_ == Phase::UfcsKeep) {   // a refreshed list: keep it for the next Request
            if (n > 0) caps_.ufcs_n = n;
            return;
        }
        if (phase_ != Phase::UfcsPing && phase_ != Phase::UfcsCaps) return;
        caps_.ufcs_n = n;
        ufcs_implicit_ack();
        uwait_ = false;
        ufcs::Pick pk;
        if (caps_.ufcs_n == 0) return abort(Fail::NoResponse);
        if (!ufcs::pick({caps_.ufcs.data(), caps_.ufcs_n}, target_mv_, env_.ceiling_mv(), pk, ufcs_ma_)) return abort(Fail::NoBand);
        upk_ = pk;
        upend_ = UPend::Request;
        upend_ms_ = now + ufcs::kMsgTransDelayMs;
        utries_ = 1;
        return go(Phase::UfcsRequest, 0);
    } else if (f.cmd == ufcs::kDataRefuse) {
        if (phase_ == Phase::UfcsCaps) return abort(Fail::NoResponse);
        // Busy (table 24, 0x03: temporarily unable to respond) is not an answer about the level: the same Request once more
        // after kUfcsBusyRetryMs, then a second busy gives the level up like any other reason.
        if (ufcs::Refusal r; phase_ == Phase::UfcsRequest && !ubusy_retried_ && ufcs::decode_refuse(f.payload, r) &&
                             r.reason == ufcs::kRefuseBusy) {
            ubusy_retried_ = true;
            ufcs_implicit_ack();
            uwait_ = false;
            upend_ = UPend::Request;
            upend_ms_ = now + kUfcsBusyRetryMs;
            env_.log_ufcs_busy_retry(kUfcsBusyRetryMs);
            return;
        }
        if (phase_ == Phase::UfcsRequest || phase_ == Phase::UfcsPower) return abort(Fail::NoBand);   // the level is refused
        return;
    }
    if (const std::uint8_t why = ufcs::refuse_reason(f.data, f.cmd); why != 0 && !uref_) {
        uref_ = true;                       // answered with a Refuse once our ACK has had tMsgTransDelay
        uref_id_ = f.id;
        uref_type_ = f.data ? 1 : 0;
        uref_cmd_ = f.cmd;
        uref_reason_ = why;
        uref_ms_ = now + ufcs::kMsgTransDelayMs;
    }
}

// The message in flight went unanswered nMsgRetryCount times: a Soft_Reset (once), then the hardware reset.
void Engine::ufcs_escalate(std::uint32_t now) {
    const bool running = phase_ == Phase::UfcsKeep || phase_ == Phase::UfcsPower;
    if (utx_kind_ == UKind::Soft || usoft_) return abort(running ? Fail::SourceLost : Fail::NoResponse);
    usoft_ = true;
    uwait_ = false;
    upend_ = UPend::None;
    (void)now;
    ufcs_send_ctl(ufcs::kCtlSoftReset, UKind::Soft);
}

// Something the sink owes the source goes out as soon as nothing is in flight: a Refuse, then a queued main message.
void Engine::ufcs_send_queued(std::uint32_t now) {
    if (utx_n_ > 0) return;
    if (uref_ && now >= uref_ms_) {
        uref_ = false;
        ufcs_track(ufcs::encode_refuse(utx_, uid_, uref_id_, uref_type_, uref_cmd_, uref_reason_, env_.ufcs_tuner()), UKind::Refuse, now);
        return;
    }
    if (upend_ == UPend::None || now < upend_ms_) return;
    const UPend what = upend_;
    upend_ = UPend::None;
    if (what == UPend::Ping) ufcs_send_ctl(env_.ufcs_tuner().opener, UKind::Main);
    else if (what == UPend::Caps) ufcs_send_ctl(ufcs::kCtlGetOutputCap, UKind::Main);
    else ufcs_send_request(upk_.pos, upk_.mv, upk_.ma);
    uwait_ = false;
}

void Engine::ufcs_poll(std::uint32_t now) {
    const ufcs::Tuner& tn = env_.ufcs_tuner();
    if (phase_ == Phase::UfcsOpen) {   // one handshake step a pass (no pass over ufcs::kBurstMaxUs), then the UART
        const ufcs::HsStep s = env_.ufcs_open_step(!uopen_);
        uopen_ = s == ufcs::HsStep::Pending;
        if (uopen_) return;
        if (s == ufcs::HsStep::Failed) return abort(Fail::NoHandshake);
        uart_up_ = true;
        ux_n_ = ux_drop_ = 0;
        ulast_rx_ = now;
        ufcs_clear();
        // The first frame after the handshake is the tuner's opener (default Ping, message number 0): the
        // source acknowledges it, then Get_Output_Capabilities follows (the order of the Baseus FH22 charger log).
        // Retransmits keep the number; the first few go out at the tuner's pace, the rest at the keep-alive pace.
        utries_ = 0;
        go(Phase::UfcsPing, tn.retry_ms);
        ufcs_send_ctl(tn.opener, UKind::Main);
        return;
    }

    ufcs::Frame f;
    int acked_id = -1;   // the message number acknowledged last in this pass
    while (ufcs_take(f)) {
        env_.log_ufcs_frame(f);
        if (f.addr != ufcs::kAddrSink) {   // not for us: our own transmission looping back (D+/D- shorted), or someone else's
            const std::size_t len = f.data ? f.payload.size() + 6 : 5;
            if (utx_n_ == len && ux_drop_ >= len && std::equal(utx_.begin(), utx_.begin() + len, ux_.begin() + (ux_drop_ - len)))
                uecho_ = true;             // byte for byte the frame we sent last
            continue;                      // no ACK, no state change, not a sign of life
        }
        uheard_ = true;
        ulast_rx_ = now;
        if (!f.data && f.cmd == ufcs::kCtlAck) {
            ufcs_on_ack(f, now);
            continue;
        }
        if (!f.data && f.cmd == ufcs::kCtlNack) {   // the source did not take the message: again, same number, at once
            if (utx_n_ == 0 || f.id != utx_id_) continue;
            if (uretx_ >= ufcs::kMsgRetryCount && !(phase_ == Phase::UfcsPing && utx_kind_ == UKind::Main)) {
                ufcs_escalate(now);
            } else {
                if (phase_ == Phase::UfcsPing && utx_kind_ == UKind::Main) {
                    ++utries_;
                    due_ms_ = now + ufcs::open_interval_ms(tn, utries_);
                }
                ufcs_resend(now);
            }
            if (phase_ == Phase::Off) return;
            continue;
        }
        // Every other message is acknowledged with its own number at once. A source whose ACK came late retransmits
        // (same number, same bytes) up to three times; copies that were all waiting in this one read share one ACK
        // (an ACK matches by number, a second one for the same number would only be noise on the wire).
        const bool again = usrc_valid_ && f.id == usrc_id_ && f.cmd == usrc_cmd_ && f.data == usrc_data_;   // its retransmission
        if (!(again && acked_id == f.id)) {
            std::array<std::uint8_t, 8> b{};
            env_.ufcs_send({b.data(), ufcs::encode_control(b, ufcs::kCtlAck, f.id, tn)});
        }
        acked_id = f.id;
        ulast_rx_ = env_.now_ms();   // a question counts its quiet from the end of our ACK
        usrc_valid_ = true;
        usrc_id_ = f.id;
        usrc_cmd_ = f.cmd;
        usrc_data_ = f.data;
        if (again) continue;
        ufcs_on_msg(f, now);
        if (phase_ == Phase::Off) return;
    }

    now = env_.now_ms();   // the frames above took time: a wait begun in them must not lie ahead of it

    // Our own opener back and nothing else by its first retransmit: the pair is still shorted, its pull-up raised D+ once D- was
    // released and the handshake only looked answered. A failed attempt like the others: again, ufcs::kHsAttempts in all. The last
    // one keeps its listen window.
    if (phase_ == Phase::UfcsPing && uecho_ && !uheard_ && now >= due_ms_ && uhs_ + 1 < ufcs::kHsAttempts) {
        uhs_++;
        uart_up_ = false;
        env_.ufcs_close();
        return go(Phase::UfcsOpen, 0);
    }

    // Time: the opener's own schedule, an unanswered message, a late answer, the supply wait.
    if (phase_ == Phase::UfcsPing && now - phase_ms_ >= tn.listen_ms) {
        if (!uecho_ || uheard_) return abort(Fail::NoResponse);
        env_.log_ufcs_echo();              // only our own frames came back and nothing else: the handshake was a false positive
        return abort(Fail::NoHandshake);
    }
    if (utx_n_ > 0) {
        if (phase_ == Phase::UfcsPing && utx_kind_ == UKind::Main) {
            if (now >= due_ms_) {
                ++utries_;
                due_ms_ = now + ufcs::open_interval_ms(tn, utries_);
                ufcs_resend(now);
            }
        } else if (now - utx_ms_ >= ufcs::kAckWaitMs) {
            if (uretx_ < ufcs::kMsgRetryCount) ufcs_resend(now);
            else ufcs_escalate(now);
            if (phase_ == Phase::Off) return;
        }
    }
    if (uwait_ && now >= due_ms_) {   // acknowledged but never answered: ask again with a new number
        uwait_ = false;
        if (utries_ >= kUfcsTries) return abort(Fail::NoResponse);
        ++utries_;
        if (phase_ == Phase::UfcsCaps) {
            upend_ = UPend::Caps;
        } else {
            ufcs::Pick pk;
            if (!ufcs::pick({caps_.ufcs.data(), caps_.ufcs_n}, target_mv_, env_.ceiling_mv(), pk, ufcs_ma_)) return abort(Fail::NoBand);
            upk_ = pk;
            upend_ = UPend::Request;
        }
        upend_ms_ = now;
    }
    ufcs_send_queued(now);
    ufcs_ask(now);

    if (phase_ == Phase::UfcsPower) {
        if (now >= due_ms_) abort(Fail::NoReady);   // no Power_Ready within tPowerSupply: hardware reset (8.3.3)
        return;
    }
    if (phase_ == Phase::UfcsKeep) {
        if (now - ulast_rx_ >= kUfcsSilenceMs) return abort(Fail::SourceLost);
        if (utx_n_ == 0 && !uref_ && upend_ == UPend::None && now >= due_ms_) {
            ufcs_send_ctl(tn.keepalive, UKind::Keep);
            due_ms_ = now + ufcs::kKeepaliveMs;
        }
        const int vbus = reached_mv_;
        if (in_band(target_mv_, vbus)) {
            state_ = State::Active;
            lost_ms_ = 0;
        } else if (state_ == State::Active) {
            if (lost_ms_ == 0) lost_ms_ = now;
            else if (now - lost_ms_ >= kLostMs) abort(Fail::SourceLost);
        } else if (now - band_ms_ >= kBandTimeoutMs) {
            abort(Fail::NoBand);
        }
    }
}

// Next complete VIVO frame from the receive accumulator, false when none yet.
bool Engine::vivo_take(vivo::Reply& r) {
    rx_shift(ux_drop_);
    ux_drop_ = 0;
    if (ux_n_ < ux_.size()) ux_n_ += env_.ufcs_recv(std::span(ux_).subspan(ux_n_));
    for (;;) {
        std::size_t used = 0;
        const auto p = vivo::decode({ux_.data(), ux_n_}, r, used);
        if (p == vivo::Parse::Ok) { ux_drop_ = used; return true; }
        if (used == 0 && ux_n_ == ux_.size()) used = ux_n_;
        if (used > 0) rx_shift(used);
        if (p == vivo::Parse::Need) return false;
    }
}

void Engine::vivo_send(const vivo::Canned& c) { env_.ufcs_send({c.bytes.data(), c.len}); }

// Command-3 frame: 2000 mA for the canned 5 V level, 6000 mA above it.
void Engine::vivo_send_volt(int mv) {
    std::array<std::uint8_t, 10> f{};
    const std::size_t n = vivo::encode_voltage(f, mv == vivo::kSafeMv ? vivo::kCannedMa : vivo::kDefaultMa,
                                               static_cast<std::uint16_t>(mv));
    env_.ufcs_send({f.data(), n});
    vreq_ = mv;
    prev_mv_ = std::max(prev_mv_, applied_mv_);
    applied_mv_ = mv;
    change_ms_ = env_.now_ms();
}

// Ask for 5 V a few times before the UART goes away, so the source does not rely on its watchdog.
void Engine::vivo_release() {
    if (!uart_up_ || proto_ != Proto::Vivo || phase_ == Phase::VivoOpen) return;
    for (int i = 0; i < kVivoReleaseSends; i++) vivo_send_volt(vivo::kSafeMv);
}

void Engine::vivo_advance(std::uint32_t now) {
    if (++vi_ < vivo::kSequence.size()) {
        vivo_send(vivo::kSequence[vi_]);
        due_ms_ = now + kVivoStepMs;
        return;
    }
    // Sequence done: 5 V stays on the canned level, anything higher starts at 7 V and ramps.
    vivo_send_volt(target_mv_ == vivo::kSafeMv ? vivo::kSafeMv : vivo::kStartMv);
    band_ms_ = now;
    lost_ms_ = 0;
    go(Phase::VivoRun, kVivoTickMs);
}

void Engine::vivo_poll(std::uint32_t now) {
    if (phase_ == Phase::VivoOpen) {
        if (!env_.vivo_open()) return abort(Fail::NoHandshake);
        uart_up_ = true;
        ux_n_ = ux_drop_ = 0;
        ulast_rx_ = now;
        vheard_ = false;
        utries_ = 0;
        vi_ = 0;
        vivo_send(vivo::kSequence[0]);
        return go(Phase::VivoSeq, kVivoStepMs);
    }
    vivo::Reply r;
    while (vivo_take(r)) {
        // Only the charger's own frames count: a reply or the entry notice. Any other checksum-valid frame is the K2's
        // own request coming back through a D+/D- short (a plain DCP), which proves nothing about the source.
        if (r.cmd != vivo::kReplyCmd && r.cmd != vivo::kNoticeCmd) continue;
        ulast_rx_ = now;
        vheard_ = true;
        if (r.cmd == vivo::kNoticeCmd) {   // entry notice: answer it, and start over while still in the sequence
            if (++utries_ > kVivoMaxNotices) continue;
            vivo_send(vivo::kNoticeAck);
            if (phase_ == Phase::VivoSeq && vi_ > 0) {
                vi_ = 0;
                vivo_send(vivo::kSequence[0]);
                due_ms_ = now + kVivoStepMs;
            }
        } else if (phase_ == Phase::VivoSeq && vivo::acks(r, vivo::kSequence[vi_].bytes[2])) {
            vivo_advance(now);
        }
    }
    if (phase_ == Phase::VivoSeq) {
        if (!vheard_ && now - phase_ms_ >= kVivoEntryMs) return abort(Fail::NoResponse);
        if (vheard_ && now - ulast_rx_ >= kVivoSilenceMs) return abort(Fail::SourceLost);
        if (now >= due_ms_) {   // a charger that has not spoken yet gets the first frame again, never the next
            if (vheard_) vivo_advance(now);
            else { vivo_send(vivo::kSequence[vi_]); due_ms_ = now + kVivoStepMs; }
        }
        return;
    }
    // VivoRun: ramp towards the target in 100 mV steps, keepalive in between, all on a 100 ms tick.
    if (now >= due_ms_) {
        due_ms_ = now + kVivoTickMs;
        if (vreq_ != target_mv_) {
            const int up = std::min(vreq_ + kVivoRampMv, target_mv_), down = std::max(vreq_ - kVivoRampMv, target_mv_);
            vivo_send_volt(vreq_ < target_mv_ ? up : down);
            if (vreq_ == target_mv_) band_ms_ = now;
        } else {
            vivo_send(vivo::kKeepalive);
        }
    }
    if (in_band(target_mv_, reached_mv_)) {
        state_ = State::Active;
        lost_ms_ = 0;
    } else if (state_ == State::Active) {
        if (lost_ms_ == 0) lost_ms_ = now;
        else if (now - lost_ms_ >= kLostMs) abort(Fail::SourceLost);
    } else if (vreq_ == target_mv_ && now - band_ms_ >= kBandTimeoutMs) {
        abort(Fail::NoBand);
    }
}

void fill_vooc_burst(std::span<Step> out) {
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = {i % 2 == 0 ? Drive::V3p3 : Drive::V0, Drive::HiZ, 300};
}

// VOOC wake, D- released (HiZ) so the adapter's D+/D- short carries it, then D+ / D- listen (inputs only). Odd tries play
// the phone's burst of the 2026-11-11 capture (reverse-engineered): D+ 40 x (3.3 V 300 us, 0 V 300 us), 24 ms, ending low;
// the adapter clocked its first ident 539 ms after it. Even tries play the 13-period train of the 2026-11-02 work: 13 x
// (0 V 506 us, 3.3 V 510 us, 0 V 1010 us, 3.3 V 1510 us), then 0 V / 3.3 V / 0 V for 500 us each; the no-phone run of
// 2026-11-11 read a frame 0.54 s after every one of those too. D- is never driven.
void Engine::vooc_wake() {
    ++vooc_tries_;
    env_.set_dm(Drive::HiZ);
    std::array<Step, kVoocBurstSteps> w;
    if (vooc_tries_ % 2 == 1) {
        fill_vooc_burst(w);
        env_.play(w);
    } else {   // built at run time: as a constexpr table it costs more flash (440 B) than the code that fills it
        std::size_t n = 0;
        for (int i = 0; i < 13; ++i) {
            w[n++] = {Drive::V0, Drive::HiZ, 506}; w[n++] = {Drive::V3p3, Drive::HiZ, 510};
            w[n++] = {Drive::V0, Drive::HiZ, 1010}; w[n++] = {Drive::V3p3, Drive::HiZ, 1510};
        }
        w[n++] = {Drive::V0, Drive::HiZ, 500}; w[n++] = {Drive::V3p3, Drive::HiZ, 500}; w[n++] = {Drive::V0, Drive::HiZ, 500};
        env_.play(std::span<const Step>{w.data(), n});
    }
    env_.set_dp(Drive::Listen);
    env_.set_dm(Drive::Sniff);
    go(Phase::VoocListen, 0);
    band_ms_ = env_.now_ms();
}

// The first move of a protocol that has no HVDCP handshake; start() calls it at once or when RedetectHold ends.
void Engine::begin_protocol() {
    const Proto p = proto_;
    if (p == Proto::Afc) {          // no HVDCP handshake: D+ at 0.6 V, D- released until the short is gone, then low and the ping
        env_.set_dp(Drive::V0p6);
        env_.set_dm(Drive::HiZ);   // released while the port may still hold its BC1.2 short (qc::afc_ping_due)
        dm0_mv_ = 0;
        afc_short_seen_ = false;
        go(Phase::AfcSettle, 0);
    } else if (p == Proto::Ufcs) {  // the handshake and the UART claim happen in ufcs_open_step()
        if (uopen_) { uopen_ = false; env_.ufcs_open_cancel(); }
        caps_.ufcs_n = ux_n_ = 0;
        caps_.msgs = {};
        uq_ = uq_last_ = 0;
        uasks_ = 0;
        uq_muted_ = false;
        ufcs_clear();
        utries_ = 0;
        uhs_ = 0;
        go(Phase::UfcsOpen, 0);
    } else if (p == Proto::Vivo) {  // no D+/D- handshake: vivo_open() claims the UART with the lines high-Z
        ux_n_ = 0;
        go(Phase::VivoOpen, 0);
    } else {                        // VOOC / SVOOC / SVOOC65: one detection, the same for all three
        vooc_frames_ = 0; vooc_ident_ = 0; vooc_full_ = vooc_vendor_;
        applied_mv_ = prev_mv_ = kVoocGuardMv;   // VBUS above 5.5 V at any point ends the session
        vooc_tries_ = 0;
        vooc_wake();
        go(Phase::VoocListen, 0);
        band_ms_ = env_.now_ms();
    }
}

bool Engine::vooc_inline_blocked() {
    const link::Reason r = env_.inline_reason();
    return r != link::Reason::None && !(inline_ok_ && r == link::Reason::PdContract && env_.silent_caps_only());
}

Fail Engine::admit(Proto p, int& target_mv, bool confirmed) const {
    if (state_ == State::Negotiating || state_ == State::Active) return Fail::Busy;
    return validate(p, target_mv, confirmed);
}
Fail Engine::precheck(Proto p, int target_mv, bool confirmed) const { return admit(p, target_mv, confirmed); }

Fail Engine::start(Proto p, int target_mv, bool confirmed, bool allow_inline, int scp_ma, int ufcs_ma) {
    if (const Fail f = admit(p, target_mv, confirmed); f != Fail::None) return f;
    if (allow_inline && !confirmed) return Fail::NeedConfirm;   // the override drives D+/D- with a sink possibly attached: both flags
    // VOOC detection never runs inline: the wake and the listen would sit on a phone's own VOOC lines. The override reaches it
    // only for the source's own unanswered caps (vooc_inline_blocked): no load, no Request.
    inline_ok_ = allow_inline;
    if ((!allow_inline || vooc_family(p)) && (vooc_family(p) ? vooc_inline_blocked() : env_.inline_reason() != link::Reason::None))
        return Fail::Inline;
    finish_exit();   // an Exit_UFCS_Mode wait still holding the lines ends now (its reset counts for the re-detection hold below)
    const bool biased = pre_ != Pre::Off && p <= Proto::Fcp;   // QC2, QC3, QC3+, AFC, FCP
    if (held_ || (pre_ != Pre::Off && !biased)) release_bus();   // the re-detection hold below counts from this release
    const std::uint32_t now = env_.now_ms();
    keep_ = accp_quiet_ = false;
    scp_read_ = scp_on_ = joined_ = false;
    scp_iset_ma_ = 0;
    proto_ = p;
    target_mv_ = target_mv;
    scp_ma_ = scp_ma;
    ufcs_ma_ = ufcs_ma;
    if (p == Proto::Scp) caps_.scp = {};   // validated against the previous session's limits; this session reads them again
    scp_floor_mv_ = scp_refused_mv_ = 0;
    scp_short_ = Short::Off;
    scp_still_ms_ = 0;
    adapter_mv_ = adapter_ma_ = 0;         // the readback of an earlier session says nothing about this one
    applied_mv_ = prev_mv_ = kConfirmAboveMv;   // until the data lines say otherwise, expect 5 V
    change_ms_ = now;
    reached_mv_ = 0;
    entry_mv_ = std::max(0, env_.vbus_mv());
    fail_ = Fail::None;
    state_ = State::Negotiating;
    band_ms_ = lost_ms_ = 0;
    sends_ = ok_sends_ = afc_n_ = 0;
    afc_retried_ = false;
    acked_ = vheard_ = false;
    if (biased) {   // the early bias is this session's handshake: go on where it stands, the no-drop limit counts from here
        const bool open = pre_ == Pre::Open;
        pre_ = Pre::Off;
        if (p == Proto::Afc) afc_from_bias(open);
        else if (open) hs_opened();
        return Fail::None;
    }
    // Re-detection right after a session: the lines stay at 0 V until the 500 ms hold since that release is over (pattern
    // qc-redetect-after-reset). Every protocol waits for it, not only the HVDCP ones: fctrig::start cancels the reset's own hold,
    // so a first move made inside it (the AFC settle, the VOOC wake, the UFCS / vivo UART claim) ran against a charger still
    // re-detecting. The openings that need no D+/D- handshake are deferred to RedetectHold's end.
    const std::uint32_t since = reset_seen_ ? now - reset_ms_ : kRedetectHoldMs;
    const std::uint32_t hold = since < kRedetectHoldMs ? kRedetectHoldMs - since : 0;
    if (p == Proto::Afc || p == Proto::Vooc || p == Proto::SuperVooc || p == Proto::SuperVooc65 || p == Proto::Ufcs ||
        p == Proto::Vivo) {
        if (hold > 0) {
            env_.set_dp(Drive::V0);
            env_.set_dm(Drive::V0);
            go(Phase::RedetectHold, hold);
            return Fail::None;
        }
        begin_protocol();
        return Fail::None;
    }
    env_.set_dp(Drive::V0);
    env_.set_dm(Drive::V0);
    if (p == Proto::Scp) {
        go(Phase::HsbReset, std::max<std::uint32_t>(qc::kHsbResetMs, hold));
        return Fail::None;
    }
    go(Phase::HsDischarge, std::max(kDischargeMs, hold));
    return Fail::None;
}

Fail Engine::join_scp(int target_mv, int scp_ma) {
    if (busy_ || held_ || proto_ != Proto::Fcp || state_ != State::Active || !acked_) return Fail::Unsupported;
    if (!inline_ok_ && env_.inline_reason() != link::Reason::None) return Fail::Inline;
    const Fail f = validate(Proto::Scp, target_mv, true);
    if (f != Fail::None) return f;
    const std::uint32_t now = env_.now_ms();
    const int from_mv = applied_mv_;
    prev_mv_ = guard_mv();
    proto_ = Proto::Scp;
    keep_ = false;
    scp_read_ = scp_on_ = false;
    joined_ = true;
    scp_iset_ma_ = 0;
    caps_.scp = {};
    scp_floor_mv_ = scp_refused_mv_ = 0;
    scp_short_ = Short::Off;
    scp_still_ms_ = 0;
    adapter_mv_ = adapter_ma_ = 0;
    target_mv_ = target_mv;
    scp_ma_ = scp_ma;
    change_ms_ = now;
    entry_mv_ = std::max(0, env_.vbus_mv());   // a 5 V target below it reads as a step down, not an overvoltage, until VBUS is back
    fail_ = Fail::None;
    state_ = State::Negotiating;
    band_ms_ = lost_ms_ = 0;
    env_.log_scp_join(false, entry_mv_);
    join_base_ms_ = 0;
    join_w_ = from_mv > kConfirmAboveMv ? 2 : 0;   // FCP's own 5 V first (poll() writes it): the detect row is a 5 V row
    go(Phase::Join, 0);
    return Fail::None;
}

// QC3 <-> QC3+ (charger test, user 2026-12-08): the continuous-mode session in hand, live at its level or held after a QC3+
// "no response", takes the other pulse size. The lines stay at D+ 0.6 V / D- 3.3 V; the step is learnt again from this mode's pulses.
// QC2 -> QC3: one HVDCP handshake serves both. The QC2 5 V levels first, then (Phase::Join) the continuous mode as after a handshake.
// joined_ until a pulse moved VBUS: an output that does not come back to 5 V, or first pulses that move nothing, get the full handshake.
Fail Engine::join_qc3(Proto p, int target_mv) {
    const bool qc3 = proto_ == Proto::Qc3 || proto_ == Proto::Qc3Plus;
    const bool live = state_ == State::Active && phase_ == Phase::Qc3Loop;
    const int vbus = std::max(0, env_.vbus_mv());
    // A Class A charger asked for 20 V: the output holds its 12 V under the 20 V code, the session is as alive as on the 12 V row
    const bool top = state_ == State::Negotiating && phase_ == Phase::Qc2Settle && target_mv_ == 20000 && in_band(12000, vbus);
    const bool qc2 = proto_ == Proto::Qc2 && p == Proto::Qc3 && (state_ == State::Active || top);
    if (busy_ || !(qc2 || (qc3 && (p == Proto::Qc3 || p == Proto::Qc3Plus) && p != proto_ && (live || held_)))) return Fail::Unsupported;
    if (!inline_ok_ && env_.inline_reason() != link::Reason::None) return Fail::Inline;
    const Fail f = validate(p, target_mv, true);
    if (f != Fail::None) return f;
    const std::uint32_t now = env_.now_ms();
    prev_mv_ = top ? vbus : std::max(guard_mv(), vbus);   // never up to the 20 V it did not follow
    held_ = keep_ = false;
    proto_ = p;
    qc3_pending_mv_ = qc3_cmd_n_ = 0;
    qc3_sent_ms_ = change_ms_ = band_ms_ = now;
    qc3_seen_mv_ = qc3_base_mv_ = entry_mv_ = vbus;
    qc3_rest_at(vbus);
    qc3_learned_ = qc3_down_seen_ = false;
    qc3_nomove_ = qc3_dead_ = qc3_floor_mv_ = qc3_step_prev_ = qc3_down_mv_ = plus_coarse_mv_ = 0;
    qc3_settle_.reset();
    qc3_step_mv_ = qc::step_mv(p == Proto::Qc3 ? qc::Mode::Qc3 : qc::Mode::Qc3Plus);
    target_mv_ = applied_mv_ = target_mv;
    fail_ = Fail::None;
    state_ = State::Negotiating;
    lost_ms_ = 0;
    if (qc2) {
        env_.set_dm(Drive::V0);   // first: D+ 0.6 V beside D- 0.6 V is the 12 V code
        env_.set_dp(Drive::V0p6);
        joined_ = true;
        join_base_ms_ = 0;
        join_w_ = 0;
        go(Phase::Join, 0);
        return Fail::None;
    }
    go(Phase::Qc3Loop, kQc3BaselineMs);
    return Fail::None;
}

#if K2_LAB
Fail Engine::probe_qc35() {
    if (busy_ || (proto_ != Proto::Qc3 && proto_ != Proto::Qc3Plus) || state_ != State::Active || phase_ != Phase::Qc3Loop) return Fail::Unsupported;
    if (env_.inline_reason() != link::Reason::None) return Fail::Inline;
    const int vbus = env_.vbus_mv();
    if (vbus < 0) return Fail::NoMonitor;
    if (env_.hv_locked() || env_.ceiling_mv() < qc35::kGuardMv) return Fail::OverLimit;
    if (vbus < qc35::kStartMinMv || vbus > qc35::kStartMaxMv) return Fail::Unsupported;
    keep_ = false;
    entry_mv_ = vbus;
    target_mv_ = applied_mv_ = prev_mv_ = qc35::kGuardMv;   // the guard band every poll checks
    state_ = State::Negotiating;
    qc35_.start();
    go(Phase::Qc35, 0);
    return Fail::None;
}

[[gnu::noinline]] void Engine::qc35_poll(std::uint32_t now, int vbus) {
    if (env_.inline_reason() != link::Reason::None) return abort(Fail::Inline);
    StepList<4> l;
    for (const char c : qc35_.tick(now, vbus)) {
        const Drive d = c == '+' ? Drive::V3p3 : Drive::V0p6;
        l.push(d, d, qc35::kPulseUs);
        l.push(Drive::V0p6, Drive::V3p3, qc35::kGapUs);
    }
    if (l.n) env_.play(l.span());
    if (qc35_.running()) return;
    env_.log_qc35(qc35_.tier(), qc35_.step_mv(), qc35_.ok());
    stop_now();
}
#endif   // K2_LAB

// A joined session the charger did not take: what start() does, from the lines at 0 V (they stay there for the strict handshake's own
// reset time, or QC3's re-detection hold, so no separate D+/D- reset), with the session's answers forgotten.
void Engine::fresh_start() {
    joined_ = false;
    if (proto_ == Proto::Scp) env_.log_scp_join(true, env_.vbus_mv());
    else env_.log_qc3_rejoin(env_.vbus_mv());
    const std::uint32_t now = env_.now_ms();
    acked_ = false;
    scp_read_ = scp_on_ = false;
    scp_iset_ma_ = 0;
    caps_.scp = {};
    adapter_mv_ = adapter_ma_ = 0;
    applied_mv_ = prev_mv_ = kConfirmAboveMv;
    change_ms_ = now;
    entry_mv_ = std::max(0, env_.vbus_mv());
    fail_ = Fail::None;
    state_ = State::Negotiating;
    band_ms_ = lost_ms_ = 0;
    env_.set_dp(Drive::V0);
    env_.set_dm(Drive::V0);
    if (proto_ == Proto::Scp) go(Phase::HsbReset, qc::kHsbResetMs);
    else go(Phase::HsDischarge, kRedetectHoldMs);
}

Fail Engine::set_target(int target_mv, bool confirmed, int ufcs_ma, int scp_ma) {
    if (state_ != State::Negotiating && state_ != State::Active && !held_) return Fail::Unsupported;
    if (vooc_family(proto_)) return Fail::Unsupported;   // detection only: the VOOC output never leaves 5 V
    if (phase_ == Phase::RedetectHold || phase_ == Phase::HsDischarge || phase_ == Phase::HsFloatDp || phase_ == Phase::HsBias ||
        phase_ == Phase::HsSample || phase_ == Phase::HsWaitDrop || phase_ == Phase::UfcsOpen ||
        phase_ == Phase::UfcsPing || phase_ == Phase::UfcsCaps || phase_ == Phase::UfcsRequest ||
        phase_ == Phase::UfcsPower || phase_ == Phase::VivoOpen || phase_ == Phase::VivoSeq || phase_ == Phase::Join) {
        return Fail::Busy;
    }
#if K2_LAB
    if (phase_ == Phase::Qc35) return Fail::Busy;
#endif
    const int new_ma = proto_ == Proto::Scp && scp_ma >= 0 ? scp_ma : scp_ma_;
    if (proto_ == Proto::Scp && new_ma <= 0) return Fail::Unsupported;   // a detect-only level has nothing to retarget (its registers are read)
    const Fail f = validate(proto_, target_mv, confirmed);
    if (f != Fail::None) return f;
    const std::uint32_t now = env_.now_ms();
    // An Active QC3 output, no pulse and no move for kQc3StableQuietMs and nothing outstanding: the loop's next pass sends the first pulse,
    // not the poll up to kQc3GapMs away that the last idle pass set.
    if (state_ == State::Active && qc3_still() && qc3_cmd_n_ == 0 && qc3_pending_mv_ == 0) due_ms_ = now;
    // A level above the 8-bit register's reach that moved VBUS 300 mV or more with the two-byte write acked and its set read back: this
    // adapter follows that write, the later levels send it alone.
    if (scp_short_ == Short::Off && state_ == State::Active && scp_wide_ && rb_match_ && target_mv_ > accp::kScpMaxMv8 &&
        std::abs(env_.vbus_mv() - entry_mv_) >= kScpNoChangeStepMv) scp_short_ = Short::On;
    held_ = false;   // the kept session runs again: its keep-alive is the engine's, as in any SCP session
    keep_fail_ = 0;
    if (proto_ == Proto::Scp) scp_ma_ = new_ma;
    prev_mv_ = guard_mv();
    entry_mv_ = std::max(0, env_.vbus_mv());
    // A new level under a 12 V top whose up pulses of the last ask moved nothing: they are no pulses on their way, the way down starts here.
    if (proto_ == Proto::Qc3 && qc3_cmd_n_ > 0 && target_mv_ > kQc3ClassAMaxMv && target_mv < entry_mv_ && entry_mv_ >= kQc3ClassABandMv &&
        std::abs(entry_mv_ - qc3_base_mv_) < 2 * kQc3MoveMv) {
        qc3_pending_mv_ = qc3_cmd_n_ = 0;
        qc3_base_mv_ = qc3_seen_mv_ = entry_mv_;
        due_ms_ = now;
    }
    qc3_nomove_ = qc3_dead_ = 0;
    scp_still_ms_ = 0;
    change_ms_ = now;
    target_mv_ = target_mv;
    state_ = State::Negotiating;
    band_ms_ = now;
    lost_ms_ = 0;
    if (proto_ == Proto::Qc2) apply_target_levels();
    else if (proto_ == Proto::Afc) { sends_ = ok_sends_ = 0; afc_retried_ = false; go(Phase::AfcSend, 0); }
    else if (proto_ == Proto::Fcp || proto_ == Proto::Scp) { applied_mv_ = target_mv; build_script(); begin_script(); }
    else if (proto_ == Proto::Ufcs) {
        ufcs::Pick pk;
        if (!ufcs::pick({caps_.ufcs.data(), caps_.ufcs_n}, target_mv, env_.ceiling_mv(), pk, ufcs_ma)) {
            target_mv_ = pk.mv ? pk.mv : applied_mv_;
            state_ = State::Active;
            return Fail::Unsupported;
        }
        upk_ = pk;                          // goes out as soon as nothing else is in flight (a keep-alive Ping)
        ufcs_ma_ = ufcs_ma;
        ubusy_retried_ = false;
        upend_ = UPend::Request;
        upend_ms_ = now;
        uwait_ = false;
        utries_ = 1;
        go(Phase::UfcsRequest, 0);
    }
    else if (proto_ == Proto::Vivo) {
        if (target_mv == vivo::kSafeMv) vivo_send_volt(vivo::kSafeMv);       // lowering: jump straight down
        else if (vreq_ < static_cast<int>(vivo::kStartMv)) vivo_send_volt(vivo::kStartMv);   // from 5 V
    }
    else applied_mv_ = target_mv;
    return Fail::None;
}

// FCP / SCP leaves by timeout when the session is Active (or kept) at 5 V, or above it with the 5 V level still writable (allow_write).
// A failed, negotiating or unknown session, VBUS not at 5 V (a sag is a fault, not a quiet source) or the knob at 0 keeps the reset.
bool Engine::accp_exit_ok(bool allow_write) const {
    if (g_accp_reset || (proto_ != Proto::Fcp && proto_ != Proto::Scp) || (state_ != State::Active && !held_)) return false;
    const int v = env_.vbus_mv();
    if (pd::is_vsafe5(v)) return true;
    return allow_write && v > pd::kVSafe5MaxMv && v <= env_.ceiling_mv() && (proto_ == Proto::Fcp || (scp_on_ && scp_ma_ > 0));
}

// keep_fail: a kept row's failure (Detected / NoChange / SetIgnored) stays the state, as after the hold's reset.
void Engine::accp_exit_begin(bool keep_fail) {
    exit_ms_ = env_.now_ms();
    keep_ = held_ = joined_ = false;
    if (!keep_fail) { state_ = State::Idle; fail_ = Fail::None; }
    if (pd::is_vsafe5(env_.vbus_mv())) { target_mv_ = 0; return go(Phase::AccpExit, kAccpExitMs); }
    target_mv_ = applied_mv_ = 5000;   // the last level written is 5 V; the same write the retarget path sends
    build_script();
    target_mv_ = 0;
    script_i_ = 0;
    go(Phase::AccpDown, 0);
}

// AccpDown: the 5 V write (a refused one is the 0 V reset). AccpExit: quiet until the adapter's own timeout has passed and VBUS is
// at 5 V (or kAccpExitMaxMs), then passive idle; the next session's re-detection hold counts from the start of the silence.
void Engine::accp_exit_poll(std::uint32_t now) {
    if (phase_ == Phase::AccpDown) {
        if (now < due_ms_) return;
        run_script();
        if (phase_ == Phase::Off) {   // abort(): the lines were reset
            state_ = State::Idle; fail_ = Fail::None;
            return env_.log_accp_exit(false, env_.vbus_mv(), now - exit_ms_);
        }
        if (phase_ != Phase::AccpDown) go(Phase::AccpExit, kAccpExitMs);   // the script ended (it left ScpKeep / Band)
        return;
    }
    if (now < due_ms_) return;
    const int v = env_.vbus_mv();
    const bool high = v > pd::kVSafe5MaxMv;
    if (high && now - phase_ms_ < kAccpExitMaxMs) return;
    if (high) release_bus();
    else { env_.idle_bus(); reset_ms_ = phase_ms_; reset_seen_ = true; accp_quiet_ = true; }
    phase_ = Phase::Off;
    env_.log_accp_exit(!high, v, now - exit_ms_);
}

bool Engine::ufcs_questions(int n) {
    if (phase_ != Phase::UfcsKeep || uq_muted_) return false;
    uasks_ = static_cast<std::uint8_t>(std::max<int>(uasks_, n));
    return true;
}

void Engine::stop(int ask) {
    if (ask && state_ == State::Active && pd::is_vsafe5(env_.vbus_mv()) && ufcs_questions(ask)) {
        if (!uleave_) phase_ms_ = env_.now_ms();   // kUfcsLastAsksMs; nothing else reads it in this phase
        uleave_ = true;
        return;
    }
    if (phase_ == Phase::UfcsExit) {   // already leaving: the wait goes on; a session given up (ufcs_give_up) is Idle from here
        state_ = State::Idle;
        fail_ = Fail::None;
        return;
    }
    if (phase_ == Phase::AccpDown || phase_ == Phase::AccpExit) return;   // the same; its kept failure stays
    if (accp_quiet_ && state_ == State::Idle) return;   // the timeout exit already left the lines passive; the old repeat would reset them
    const bool accp = (proto_ == Proto::Fcp || proto_ == Proto::Scp) && (state_ == State::Negotiating || state_ == State::Active || held_);
    if (accp && accp_exit_ok(true)) return accp_exit_begin(false);
    if (accp) env_.log_accp_exit(false, env_.vbus_mv(), 0);
    if (proto_ != Proto::Ufcs || !uart_up_ || state_ == State::Failed) return stop_now();
    // Nothing heard this long after the handshake: a source that took it has given up on our Ping (tWaitPing) and is back in DCP by itself.
    if (phase_ == Phase::UfcsPing && !uheard_ && env_.now_ms() - phase_ms_ >= kUfcsNoPingMs) return stop_now();
    ufcs_exit();
}

void Engine::ufcs_exit() {
    // Leave UFCS mode the polite way (Exit_UFCS_Mode, reference 5.3): the source goes back to DCP and 5 V with its ACK. The
    // UART keeps D- idle high until that ACK (or kUfcsExitMs); the bus reset right after the frame held D- low while the
    // source was still in UFCS mode, which is a hardware reset (pattern ufcs-exit-cuts-vbus, inferred). The Exit is numbered
    // past a message still in flight, so the ACK of a pending keep-alive is not taken for it.
    const std::uint32_t now = env_.now_ms();
    uid_ = static_cast<std::uint8_t>((uid_ + (utx_n_ > 0 ? 1 : 0)) & 0xF);
    upend_ = UPend::None;
    uref_ = uleave_ = false;
    uwait_ = false;
    ufcs_track(ufcs::encode_control(utx_, ufcs::kCtlExit, uid_, env_.ufcs_tuner()), UKind::Main, now);
    state_ = State::Idle;
    fail_ = Fail::None;
    target_mv_ = 0;
    go(Phase::UfcsExit, kUfcsExitMs);
}

// A source that keeps resetting still talks: it is left with the Exit, not with the bus reset of abort(), which cuts its output.
[[gnu::noinline]] void Engine::ufcs_give_up(Fail why) {
    const bool over = uleave_;   // behind stop(ask): the session's work is done, nothing fails
    ufcs_blame();
    uid_ = utx_n_ = 0;   // its Soft_Reset cleared both sides' numbering
    ufcs_exit();
    if (over) return;
    state_ = State::Failed;
    fail_ = why;
}

void Engine::stop_now() {
    keep_ = false;
    if (state_ != State::Failed) vivo_release();
    release_bus();
    state_ = State::Idle;
    phase_ = Phase::Off;
    fail_ = Fail::None;
    target_mv_ = 0;
}

// The UART (if it holds the lines) let go, both lines to 0 V, the release stamped for the next session's re-detection hold.
void Engine::release_bus() {
    held_ = accp_quiet_ = uleave_ = false;
    if (uq_ && caps_.msgs.state[uq_ - 1u] == ufcs::Answer::Pending) ufcs_answered(uq_ - 1, ufcs::Answer::Cut, 0, {});   // still in the air
    uq_ = uq_last_ = 0;
    pre_ = Pre::Off;
    if (uopen_) { uopen_ = false; env_.ufcs_open_cancel(); }
    if (uart_up_) { uart_up_ = false; env_.ufcs_close(); }
    env_.reset_bus();
    reset_ms_ = env_.now_ms(); reset_seen_ = true;
}

void Engine::finish_exit() {
    if (phase_ == Phase::AccpDown || phase_ == Phase::AccpExit) {   // a new session cannot wait: the lines take the 0 V reset
        release_bus();
        phase_ = Phase::Off;
        return env_.log_accp_exit(false, env_.vbus_mv(), env_.now_ms() - exit_ms_);
    }
    if (phase_ != Phase::UfcsExit) return;
    utx_n_ = 0;
    release_bus();
    phase_ = Phase::Off;
}

// The Exit_UFCS_Mode wait: its ACK (same number) ends it, an NCK sends the frame again (nMsgRetryCount at most), nothing
// else is answered or sent; kUfcsExitMs without the ACK ends it all the same.
void Engine::ufcs_exit_poll(std::uint32_t now) {
    ufcs::Frame f;
    while (ufcs_take(f)) {
        env_.log_ufcs_frame(f);
        if (f.addr != ufcs::kAddrSink || f.data || f.id != utx_id_) continue;
        if (f.cmd == ufcs::kCtlAck) {
            env_.log_ufcs_exit(true, now - phase_ms_, env_.vbus_mv());
            return finish_exit();
        }
        if (f.cmd == ufcs::kCtlNack && uretx_ < ufcs::kMsgRetryCount) ufcs_resend(now);
    }
    if (now >= due_ms_) {
        env_.log_ufcs_exit(false, now - phase_ms_, env_.vbus_mv());
        finish_exit();
    }
}

void Engine::abort(Fail why) {
    // AFC / FCP / SCP that never answered: no reply to the first exchange (or no HVDCP handshake to carry it) means the charger does
    // not speak the protocol. The rest (overvoltage above the ceiling, source lost, ...) keeps its own code.
    if (joined_ && (why == Fail::NoResponse || why == Fail::Unsupported)) return fresh_start();   // the join decides no verdict
    if (unacked_handshake() && (why == Fail::NoResponse || why == Fail::NoHandshake)) why = Fail::Unsupported;
    if (keep_ && ((proto_ == Proto::Scp && (why == Fail::Detected || why == Fail::NoChange || why == Fail::SetIgnored)) ||
                  (proto_ == Proto::Qc3Plus && why == Fail::NoResponse))) {
        // Kept: the session is fine, only the row ended. Lines untouched, keep-alive from hold_poll().
        held_ = true;
        hold_ms_ = env_.now_ms();
        due_ms_ = hold_ms_ + accp::kScpKeepAliveMs;
        state_ = State::Failed;
        phase_ = Phase::Off;
        fail_ = why;
        return;
    }
    if (why == Fail::SourceLost || why == Fail::NoResponse) ufcs_blame();   // a refused level or a guard's stop follows no question
    if (uleave_) return stop_now();   // lost behind its last row: the session was over, no row fails on it
    vivo_release();
    release_bus();
    state_ = State::Failed;
    phase_ = Phase::Off;
    fail_ = why;
}

void Engine::go(Phase p, std::uint32_t wait_ms) {
    phase_ = p;
    phase_ms_ = env_.now_ms();
    due_ms_ = phase_ms_ + wait_ms;
}

void Engine::apply_target_levels() {
    const auto l = *qc::qc2_levels(target_mv_);
    env_.set_dp(l.dp);
    env_.set_dm(l.dm);
    prev_mv_ = std::max(prev_mv_, applied_mv_);
    applied_mv_ = target_mv_;
    band_ms_ = env_.now_ms();
}

int Engine::guard_mv() const {
    int g = applied_mv_;
    const bool pulsing = phase_ == Phase::Qc3Loop && state_ == State::Negotiating &&
                         env_.now_ms() - band_ms_ < kQc3TransitionMs;
    if (pulsing || env_.now_ms() - change_ms_ < kPrevHoldMs) g = std::max(g, prev_mv_);
    return g;
}

void Engine::service_ufcs() {
    if (state_ != State::Negotiating && state_ != State::Active) return;
    if (phase_ < Phase::UfcsPing || phase_ > Phase::UfcsKeep) return;   // UfcsOpen runs the handshake: main loop only
    ufcs_poll(env_.now_ms());
}

// The HVDCP handshake steps (method A) that poll() and service_hs() share: one deadline-driven step of HsDischarge .. HsWaitDrop.
// Fail::NoHandshake = the charger did not answer; poll() aborts on it, the hook leaves it to poll().
Fail Engine::hs_step(std::uint32_t now) {
    switch (phase_) {
    case Phase::HsDischarge:
        if (now < due_ms_) break;
        env_.set_dp(Drive::HiZ);
        go(Phase::HsFloatDp, kFloatDpMs);
        break;
    case Phase::HsFloatDp:
        if (now < due_ms_) break;
        env_.set_dp(Drive::V0p6);
        env_.set_dm(Drive::HiZ);
        go(Phase::HsBias, kBiasMs);
        break;
    case Phase::HsBias:
        if (now < due_ms_) break;
        dm0_mv_ = env_.dm_mv();
        if (!qc::handshake_initial_ok(dm0_mv_)) return Fail::NoHandshake;
        go(Phase::HsWaitDrop, kDropPollMs);
        break;
    case Phase::HsWaitDrop: {
        if (now < due_ms_) break;
        const int dm = env_.dm_mv();
        if (qc::handshake_dropped(dm0_mv_, dm)) {
            env_.set_dm(Drive::V0);
            if (pre_ == Pre::Off) hs_opened();
            else pre_ = Pre::Open;   // D+ 0.6 V / D- 0 V is QC2's 5 V code: held until start()
            break;
        }
        if (now - phase_ms_ >= kDropTimeoutMs - kDropPollMs && now - change_ms_ >= kDropTimeoutMs + 400) return Fail::NoHandshake;
        due_ms_ = now + kDropPollMs;
        break;
    }
    default: break;
    }
    return Fail::None;
}

// The charger opened its D+/D- short: the protocol goes on from D+ 0.6 V / D- 0 V.
void Engine::hs_opened() {
    band_ms_ = env_.now_ms();
    if (proto_ == Proto::Fcp) {
        applied_mv_ = target_mv_;
        build_script();
        begin_script();
    } else if (proto_ == Proto::Qc2) {
        apply_target_levels();
        go(Phase::Qc2Settle, 0);
    } else {
        applied_mv_ = target_mv_;
        go(Phase::Qc3Enter, kQc3EnterWaitMs);   // D- low before the baseline
    }
}

// The bias runs in the charger test's own PD-silent attach only: a source's unanswered list there is no contract, as for its start().
bool Engine::early_blocked() {
    const link::Reason r = env_.inline_reason();
    return r != link::Reason::None && !(r == link::Reason::PdContract && env_.silent_caps_only());
}
bool Engine::early_bias(bool begin) {
    const std::uint32_t now = env_.now_ms();
    if (begin) {
        if (busy_ || state_ != State::Idle || held_ || exiting() || early_blocked() ||
            (reset_seen_ && now - reset_ms_ < kRedetectHoldMs)) return false;
        pre_ = Pre::Wait;
        env_.set_dp(Drive::V0);
        env_.set_dm(Drive::V0);
        go(Phase::HsDischarge, kDischargeMs);
    }
    pre_ms_ = now;
    return pre_ != Pre::Off;
}
void Engine::early_poll(std::uint32_t now) {
    const int vbus = env_.vbus_mv();
    change_ms_ = now;   // no limit on the wait here: start() counts it
    if (now - pre_ms_ > kPreHoldMs || vbus < kPreMinMv || vbus > kPreMaxMv || early_blocked() ||
        (pre_ == Pre::Wait && hs_step(now) != Fail::None)) release_bus();
}

void Engine::service_hs() {
    if (busy_ || (pre_ != Pre::Wait && (state_ != State::Negotiating || proto_ == Proto::Fcp))) return;
    if (phase_ < Phase::HsDischarge || phase_ > Phase::HsWaitDrop) return;
    busy_ = true;
    (void)hs_step(env_.now_ms());
    busy_ = false;
}

// A kept SCP session between two rows: the keep-alive goes on, the monitor guards stay, and a session nobody retargets is released.
void Engine::hold_poll(std::uint32_t now) {
    const int vbus = env_.vbus_mv();
    if (vbus >= 0 && vbus <= env_.ceiling_mv() && now - hold_ms_ >= kScpHoldMs && accp_exit_ok(false)) return accp_exit_begin(true);
    if (vbus < 0 || vbus > env_.ceiling_mv() || now - hold_ms_ >= kScpHoldMs) {
        vivo_release();
        release_bus();   // the failure stays the row's (Detected / NoChange / SetIgnored)
        return;
    }
    if (now < due_ms_ || proto_ != Proto::Scp) return;   // a held QC3+ session has nothing to keep alive: the lines hold the mode
    keep_alive();   // three misses release it (abort(): held only for Detected / NoChange / SetIgnored)
}

void Engine::poll() {
    if (busy_) return;
    busy_ = true;
    if (phase_ == Phase::UfcsExit) ufcs_exit_poll(env_.now_ms());   // Idle already: the abort guards of poll_step() do not apply
    else if (phase_ == Phase::AccpDown || phase_ == Phase::AccpExit) accp_exit_poll(env_.now_ms());
    else if (held_) hold_poll(env_.now_ms());
    else if (pre_ != Pre::Off) early_poll(env_.now_ms());
    else poll_step();
    busy_ = false;
}

[[gnu::noinline]] void Engine::hsb_poll(std::uint32_t now) {
    switch (phase_) {
    case Phase::HsbReset:
        if (now < due_ms_) return;
        env_.set_dm(Drive::HiZ);
        env_.set_dp(Drive::V0p6);
        return go(Phase::HsbBias, qc::kHsbBiasMs);
    case Phase::HsbBias:
        if (now < due_ms_) return;
        if (!qc::handshake_b_bias_ok(env_.dm_mv())) return abort(Fail::NoHandshake);
        wake_i_ = 0;
        env_.set_dp(qc::kWake[0].dp);
        return go(Phase::HsbWake, qc::kWake[0].ms);
    case Phase::HsbWake:
        if (now < due_ms_) return;
        if (++wake_i_ < 4) {
            env_.set_dp(qc::kWake[wake_i_].dp);
            return go(Phase::HsbWake, qc::kWake[wake_i_].ms);
        }
        return go(Phase::HsbWaitLow, 0);
    case Phase::HsbWaitLow:
        if (qc::handshake_b_low(env_.dm_mv())) return go(Phase::HsbFinish, qc::kHsbFinishMs);
        if (now - phase_ms_ >= qc::kHsbPollTimeoutMs) return abort(Fail::NoHandshake);
        return;
    case Phase::HsbFinish:
        if (now < due_ms_) return;
        env_.set_dm(Drive::V0);
        applied_mv_ = target_mv_;
        build_script();
        return begin_script();
    default: return;
    }
}

[[gnu::noinline]] void Engine::vooc_poll(std::uint32_t now) {
    if (phase_ == Phase::VoocRest) {
        if (now >= due_ms_) vooc_wake();
        return;
    }
    // Listen only. The first ident ends the session in this poll (abort releases both lines: 0 V for 500 ms, then
    // passive idle); every other frame is counted and left unanswered. Nothing here drives D-.
    const int f = env_.vooc_rx(kVoocRxTimeoutUs);
    if (f != -1) vooc_full_ = true;   // the line moved: an adapter may be starting late
    if (vooc::heard(f)) {
        ++vooc_frames_;
        const std::uint8_t cmd = vooc::frame_cmd(static_cast<std::uint16_t>(f));
        if (vooc::is_detect_opener(cmd)) { vooc_ident_ = cmd; return abort(Fail::Detected); }
    }
    if (now - band_ms_ >= (vooc_full_ ? kVoocWakeListenMs : kVoocQuietListenMs)) {
        if (vooc_tries_ >= kVoocTries) return abort(vooc_frames_ > 0 ? Fail::NoResponse : Fail::NoAnswer);
        env_.set_dp(Drive::HiZ);        // rest: both lines idle, then another wake
        env_.set_dm(Drive::HiZ);
        go(Phase::VoocRest, kVoocRestMs);
    }
}

// AFC behind an early bias: the drop its settle waits for (qc::afc_ping_due) came already, or that wait goes on with the time it has had.
void Engine::afc_from_bias(bool open) {
    if (open) {   // D- is low since the drop
        env_.log_afc_settle(dm0_mv_, env_.dm_mv(), 0);
        go(Phase::AfcSend, 0);
    } else if (phase_ == Phase::HsWaitDrop) {
        phase_ = Phase::AfcSettle;
        afc_short_seen_ = true;
    } else begin_protocol();
}

[[gnu::noinline]] void Engine::afc_poll(std::uint32_t now) {
    if (phase_ == Phase::AfcSettle) {
        // D+ at 0.6 V first; a BC1.2 short that is still closed (D- follows D+) has to open before the ping (qc::afc_ping_due)
        if (now < due_ms_) return;
        const int dm = env_.dm_mv();
        const std::uint32_t since = now - phase_ms_;
        if (since >= qc::kAfcSettleMs && !afc_short_seen_) {   // judge once, past the slew
            afc_short_seen_ = true;
            if (qc::handshake_initial_ok(dm)) dm0_mv_ = dm;
        }
        if (!qc::afc_ping_due(since, dm0_mv_, dm)) {
            due_ms_ = now + kDropPollMs;
            return;
        }
        env_.log_afc_settle(dm0_mv_, dm, int(since));
        env_.set_dm(Drive::V0);   // the UART idle level
        go(Phase::AfcSend, 0);
    }
    if (now < due_ms_) return;
    const std::uint8_t byte = *afc::afc_byte(target_mv_);
    std::uint8_t rx[1] = {0};
    if (sends_ == 0 && !afc_retried_) {
        prev_mv_ = std::max(prev_mv_, applied_mv_);
        applied_mv_ = target_mv_;
        change_ms_ = now;
    }
    const bool ok = env_.xfer_once({&byte, 1}, rx);
    env_.log_afc(++afc_n_, byte, ok ? int(rx[0]) : -1, env_.vbus_mv());
    if (ok) {
        ok_sends_++;
        acked_ = true;
    } else if (ok_sends_ == 0) {
        // No slave ping to the first exchange: one retry once D- has sat low for a while, then the source is not answering
        // (a QC front end follows the ping level on its own, see docs/features/CHARGER_QUIRKS.md qc-follows-ping-level).
        if (afc_retried_) return abort(Fail::NoResponse);
        afc_retried_ = true;
        due_ms_ = env_.now_ms() + kAfcRetryLowMs;
        return;
    }
    if (++sends_ < afc::kSends) {
        due_ms_ = env_.now_ms() + afc::kSendGapMs;
        return;
    }
    if (ok_sends_ == 0) return abort(Fail::NoResponse);
    band_ms_ = env_.now_ms();
    go(Phase::Band, 0);
}

// The last two bursts of four or more read the same step, and it is the nominal one: three pulses cannot reach where four would.
bool Engine::qc3_step_known() const {
    const int nom = qc::step_mv(qc::Mode::Qc3);
    return qc3_learned_ && std::abs(qc3_step_mv_ - qc3_step_prev_) <= kQc3StepSameMv && std::abs(qc3_step_mv_ - nom) <= 2 * kQc3StepSameMv;
}
[[gnu::noinline]] void Engine::qc3_send_pulses(qc::Mode m, int total, int cap, int vbus) {
    int sent = std::min(qc::batch_pulses(m, total, cap), cap);
    // Up from a settled output whose step is known: all but the last pulse go out as one burst. The last one is still sent alone, on a measured
    // level. Down keeps its two singles: an unloaded output falls slowly (kQc3MaxDownLeadMv).
    if (m == qc::Mode::Qc3 && qc3_cmd_n_ == 0 && total > 2 && qc3_step_known()) sent = std::min(total - 1, cap);
    const int signed_sent = total < 0 ? -sent : sent;
    env_.log_qc3(vbus, qc3_pending_mv_, qc3_step_mv_, signed_sent);
    if (qc3_cmd_n_ == 0 && qc3_pending_mv_ == 0) qc3_base_mv_ = vbus;
    const qc::Dir dir = total < 0 ? qc::Dir::Down : qc::Dir::Up;
    StepList<2 * kQc3PlusBatchPulses> list;
    qc::pulse_train(list, m, dir, sent);
    env_.play(list.span());
    qc3_sent_ms_ = env_.now_ms();
    qc3_rest_at(vbus);
    qc3_settle_.reset();
    qc3_pending_mv_ += signed_sent * (signed_sent < 0 && qc3_down_mv_ ? qc3_down_mv_ : qc3_step_mv_);
    qc3_cmd_n_ += signed_sent;
    due_ms_ = env_.now_ms() + kQc3GapMs;
    state_ = State::Negotiating;
}

void Engine::plus_coarse(int mv) {
    if (plus_coarse_mv_ && plus_coarse_mv_ <= mv) return;
    plus_coarse_mv_ = mv;
    env_.log_plus_coarse(mv);
}

// QC3+ down: planned on the down step once a QC3+-sized one (< 100 mV) is learnt; until then, and for a charger whose down pulses
// are QC3-sized (their count per batch is not reliable: its QC3 descent moved about half of a fast batch), one batch at a time,
// sized as if every pulse were a QC3 step (213 mV), so it ends at most one such step under the band (Huawei 100W USB-A: 147 pulses at the up-learnt 21 mV sank
// 9 V onto its 4.0 V floor, the setpoint far below it, and 5 V was missed).
int Engine::qc3plus_down(int vbus, int total) {
    if (qc3_down_mv_ && qc3_down_mv_ < qc::kPlusCoarseStepMv)
        return std::min(0, qc::plan_pulses(qc::Mode::Qc3Plus, vbus + qc3_pending_mv_, target_mv_, qc3_down_mv_));
    if (qc3_cmd_n_ != 0) return 0;
    const int worst = qc::step_mv(qc::Mode::Qc3) * 21 / 20;
    return -std::min(-total, std::max(1, (vbus - target_mv_ + qc::kBandBelowMv) / worst));
}

// QC3: the charger stopped above the target under down pulses. The step learnt on the way into the floor is compressed (Huawei
// 100W: 214 -> 50 mV): the way up gets the one before it, never below the nominal 200 mV.
void Engine::qc3_name_floor(int vbus) {
    qc3_floor_mv_ = vbus;
    qc3_step_mv_ = std::max(qc3_step_prev_, qc::step_mv(qc::Mode::Qc3));
    env_.log_qc3_floor(vbus, target_mv_);
}

bool Engine::qc3_still() const {
    return proto_ == Proto::Qc3 && phase_ == Phase::Qc3Loop && env_.now_ms() - qc3_sent_ms_ >= kQc3StableQuietMs;
}

[[gnu::noinline]] bool Engine::qc3_poll(std::uint32_t now, int vbus, bool& rests_at_5v) {
    if (phase_ == Phase::Qc3Enter) {
        if (now >= due_ms_) {
            env_.set_dp(Drive::V0p6);          // continuous mode baseline
            env_.set_dm(Drive::V3p3);
            qc3_pending_mv_ = 0;
            qc3_sent_ms_ = now;
            qc3_seen_mv_ = qc3_base_mv_ = env_.vbus_mv();
            qc3_rest_at(qc3_seen_mv_);
            qc3_cmd_n_ = 0;
            qc3_learned_ = qc3_down_seen_ = false;
            qc3_nomove_ = qc3_dead_ = qc3_floor_mv_ = qc3_step_prev_ = qc3_down_mv_ = plus_coarse_mv_ = 0;
            qc3_settle_.reset();
            qc3_step_mv_ = qc::step_mv(proto_ == Proto::Qc3 ? qc::Mode::Qc3 : qc::Mode::Qc3Plus);
            go(Phase::Qc3Loop, kQc3BaselineMs);
        }
        return true;
    }
    if (now < due_ms_) return true;
    const qc::Mode m = proto_ == Proto::Qc3 ? qc::Mode::Qc3 : qc::Mode::Qc3Plus;
    qc3_settle_.feed(now, vbus);
    const int prev = qc3_prev_mv_, still = qc3_still_mv_;
    const bool narrow = std::abs(still - prev) <= kQc3SwingMv;
    const int moved = vbus - qc3_seen_mv_;
    if (moved <= -kQc3MoveMv || moved >= kQc3MoveMv) {
        qc3_seen_mv_ = vbus;
        // The still clock restarts on a real move only: a charger at its floor wanders +-10 mV (Huawei 100W, 2026-12-17), and
        // restarting on every 15 mV swing held one up pulse off the floor for 9.8 s.
        // A ramp or a late slew leaves the span of the last two rest values on every step; a swing between two levels (8.00 <->
        // 8.10 V, CHARGER_QUIRKS pps-100mv-toggle-near-8v) stays inside it and goes quiet. A span over one step is no swing.
        const bool out = narrow ? vbus <= std::min(prev, still) - 2 * kQc3MoveMv || vbus >= std::max(prev, still) + 2 * kQc3MoveMv
                                : std::abs(vbus - still) >= 2 * kQc3MoveMv;
        if (out) {
            qc3_prev_mv_ = static_cast<std::uint16_t>(still);
            qc3_still_mv_ = vbus;
            qc3_swing_ = 0;
            qc3_sent_ms_ = now;
        }
        if (qc3_pending_mv_ > 0) qc3_pending_mv_ = std::max(0, qc3_pending_mv_ - moved);
        else if (qc3_pending_mv_ < 0) qc3_pending_mv_ = std::min(0, qc3_pending_mv_ - moved);
    }
    // Swinging: after the newest rest value, back to the one before it and on to the newest again.
    if (narrow && std::abs(still - prev) >= 2 * kQc3MoveMv && qc3_still_mv_ == still && qc3_swing_ < 2 &&
        (std::abs(vbus - prev) < std::abs(vbus - still)) == (qc3_swing_ == 0))
        ++qc3_swing_;
    const int at = qc3_level(vbus);
    if (qc3_cmd_n_ != 0) {
        const int dv = at - qc3_base_mv_;
        const int adv = dv < 0 ? -dv : dv;
        const int n = qc3_cmd_n_ < 0 ? -qc3_cmd_n_ : qc3_cmd_n_;
        // QC3 takes three quarters of the step as the pulse showing: half of one is a 100 mV toggle (8.0 <-> 8.1 V), and the level is
        // now aimed at closely enough that a pulse judged early sends one too many.
        const bool shown = (dv > 0) == (qc3_cmd_n_ > 0) && adv >= n * qc3_step_mv_ * (m == qc::Mode::Qc3 ? 3 : 2) / 4;
        const bool dead = m == qc::Mode::Qc3Plus && !qc3_learned_ && qc3_nomove_ && std::abs(vbus - entry_mv_) < kQc3MoveMv;
        const bool quiet = now - qc3_sent_ms_ >= (dead ? kQc3PlusDeadMs : kQc3StillMs);
        const bool stable = shown && qc3_settle_.stable() && now - qc3_sent_ms_ >= kQc3StableQuietMs;
        if (quiet || stable) {
            qc3_pending_mv_ = 0;
            if ((dv > 0) == (qc3_cmd_n_ > 0) && adv >= 4 * kQc3MoveMv) {
                const int nom = qc::step_mv(m);
                if (m == qc::Mode::Qc3Plus && qc3_cmd_n_ >= kQc3CoarseMinPulses && adv / n > qc::kPlusCoarseStepMv) {
                    env_.log_qc3_coarse(adv / n);
                    abort(Fail::NoResponse);
                    return true;
                }
                // A QC3+ up batch that moved 150 mV or more at 2.5 x the nominal per pulse: a 20 mV charger never does (4 pulses
                // +210 mV on the Huawei 100W, 2026-12-17). Up to kPlusCoarseStepMv a pulse it stays a QC3+ session.
                if (m == qc::Mode::Qc3Plus && qc3_cmd_n_ > 0 && qc3_settle_.stable() && adv >= kPlusCoarseMoveMv && 2 * adv >= 5 * nom * n)
                    plus_coarse(adv);
                const int min_learn = m == qc::Mode::Qc3 ? kQc3BatchPulses : kQc3CoarseMinPulses;
                if (m == qc::Mode::Qc3Plus && qc3_cmd_n_ < 0) {
                    // QC3+ down keeps a step of its own: the Huawei 100W moves ~213 mV per down pulse but ~213 mV per burst up.
                    if (qc3_settle_.stable()) qc3_down_mv_ = std::clamp(adv / n, nom, qc::step_mv(qc::Mode::Qc3) * 6 / 5);
                    if (qc3_down_mv_ >= qc::kPlusCoarseStepMv) plus_coarse(qc3_down_mv_);
                } else if (n >= min_learn && qc3_settle_.stable()) {
                    qc3_step_prev_ = qc3_step_mv_;
                    // QC3+ never learns below its nominal 20 mV: chargers that step ~200 mV per burst of pulses (Huawei 100W, Xiaomi 20K)
                    // read as 5-13 mV after a long batch, and a smaller step asks for more pulses than the target needs (overshoot).
                    qc3_step_mv_ = std::clamp(adv / n, m == qc::Mode::Qc3Plus ? nom : nom / 4, nom * 4);
                }
                qc3_learned_ = true;
                qc3_down_seen_ |= qc3_cmd_n_ < 0;
            }
            qc3_nomove_ = adv < 2 * kQc3MoveMv ? qc3_nomove_ + n : 0;
            if (!qc3_nomove_) joined_ = false;   // the pulses count in the QC2 session: it is QC3's from here on
            else if (joined_ && m == qc::Mode::Qc3) { fresh_start(); return true; }
            if (m == qc::Mode::Qc3 && qc3_cmd_n_ < 0 && !qc3_floor_mv_ && qc3_nomove_ >= kQc3FloorPulses &&
                target_mv_ < at - qc::kBandAboveMv && (qc3_down_seen_ || pd::is_vsafe5(vbus))) {
                qc3_name_floor(at);
            } else if (m == qc::Mode::Qc3 && qc3_nomove_ >= kQc3FloorPulses && qc3_nomove_ - n < kQc3FloorPulses &&
                       qc::in_pass_band(at, target_mv_) && qc::plan_pulses(m, at, target_mv_, qc3_step_mv_)) {
                env_.log_qc3_rest(at, target_mv_);
            }
            if (m == qc::Mode::Qc3Plus && qc3_nomove_ >= (qc3_learned_ ? kQc3NoResponsePulses : kQc3NoAnswerPulses) && vbus - entry_mv_ < 150) {
                abort(Fail::NoResponse);
                return true;
            }
            qc3_dead_ = qc3_cmd_n_ > 0 && adv < 2 * kQc3MoveMv && at >= kQc3ClassABandMv ? qc3_dead_ + 1 : 0;
            // The top: up pulses move nothing and the level is no level of the target's.
            if (qc3_dead_ >= kQc3DeadBatches &&
                (target_mv_ > kQc3ClassAMaxMv || (m == qc::Mode::Qc3 && !qc::in_pass_band(at, target_mv_)))) {
                abort(Fail::NoBand);
                return true;
            }
            qc3_base_mv_ = at;
            qc3_seen_mv_ = vbus;
            qc3_cmd_n_ = 0;
        }
    }
    rests_at_5v = target_mv_ == 5000 && qc3_cmd_n_ == 0 && qc3_nomove_ > 0 && pd::is_vsafe5(vbus);
    const int cap = m == qc::Mode::Qc3 ? kQc3BatchPulses : kQc3PlusBatchPulses;
    // QC3 pulses that move nothing at a level inside the band (a floor or a top short of the nearest level): the level is it.
    const bool stuck = m == qc::Mode::Qc3 && qc3_nomove_ >= kQc3FloorPulses && qc::in_pass_band(at, target_mv_);
    int total = rests_at_5v || stuck || below_floor() ? 0 : qc::plan_pulses(m, at + qc3_pending_mv_, target_mv_, qc3_step_mv_);
    const int mag_total = total < 0 ? -total : total;
    if (total != 0 && !qc3_learned_) {
        if (qc3_cmd_n_ != 0) total = 0;
        else total = total < 0 ? -std::min(mag_total, kQc3ProbePulses) : std::min(mag_total, kQc3ProbePulses);
    }
    if (total != 0 && qc3_cmd_n_ != 0 && (mag_total <= cap || (total < 0) != (qc3_cmd_n_ < 0))) total = 0;
    if (total < 0 && m == qc::Mode::Qc3Plus) total = qc3plus_down(at, total);
    // QC3 down waits for VBUS (pattern qc3-slow-fall-cut). Held, not ended: VBUS falling frees room, VBUS still clears the pending.
    if (total < 0 && m == qc::Mode::Qc3 && qc3_pending_mv_ < 0 &&
        std::min(-total, cap) * qc3_step_mv_ - qc3_pending_mv_ > kQc3MaxDownLeadMv)
        total = 0;
    if (total != 0) {
        qc3_send_pulses(m, total, cap, at);
        return true;
    }
    due_ms_ = now + kQc3GapMs;
    return false;
}

// The step this level asks for was acked and VBUS has not followed it (either direction); a step below the noise is not asked.
// The adapter settled on a set of its own (FH22: 4.5 V held at its 5 V floor, readback 5000 after a 12 V row): the readback
// is not the target, has not changed for kScpClampMs and VBUS sits on it. Called every keep-alive pass (it tracks the readback).
bool Engine::scp_clamped(int vbus, std::uint32_t now) {
    if (adapter_mv_ != rb_mv_) {
        rb_mv_ = adapter_mv_;
        rb_ms_ = now;
        return false;
    }
    return adapter_mv_ > 0 && std::abs(adapter_mv_ - target_mv_) > kScpSetTolMv && std::abs(vbus - adapter_mv_) <= kScpClampTolMv &&
           now - rb_ms_ >= kScpClampMs;
}

// SCP output floor (Huawei 100W, no load, 2026-12-17): the deep sweep's 3.4 V set was acked, VBUS came down from 4.59 V and held
// at 3.99 V for 12 s, and the row ended on the runner's timeout with nothing measured. A down set whose VBUS moved toward it, or sits
// at a floor this session already found, and has held within 50 mV above its band for kScpClampMs is not taken: the floor is named.
// From 12 V or less it ends sooner: VBUS came down, has been flat since it stopped, and the readback is not the target (kScpStoppedMs).
bool Engine::scp_floored(int vbus, std::uint32_t now) {
    if (target_mv_ >= entry_mv_ || vbus <= target_mv_ || in_band(target_mv_, vbus)) { scp_still_ms_ = 0; return false; }
    if (!scp_still_ms_ || std::abs(vbus - scp_flat_mv_) > kScpFlatMv) {
        scp_flat_mv_ = vbus;
        scp_flat_ms_ = now;
    }
    if (!scp_still_ms_ || std::abs(vbus - scp_still_mv_) > kScpSetTolMv) {   // 50 mV a second: a ramp that slow misses 12 s anyway
        scp_still_mv_ = vbus;
        scp_still_ms_ = now ? now : 1;
        return false;
    }
    const bool moved = entry_mv_ - vbus >= kScpNoChangeMv;
    const bool at_floor = scp_floor_mv_ && std::abs(vbus - scp_floor_mv_) <= kScpClampTolMv;
    const bool stopped = moved && entry_mv_ <= kScpStoppedFromMv && now - scp_flat_ms_ >= kScpStoppedMs && rb_seen_ && adapter_mv_ > 0 &&
                         std::abs(adapter_mv_ - target_mv_) > kScpSetTolMv;
    if (!stopped && (!(moved || at_floor) || now - scp_still_ms_ < kScpClampMs || now - band_ms_ < kScpNoChangeMs)) return false;
    scp_floor_mv_ = vbus;
    env_.log_scp_floor(vbus, target_mv_);
    return true;
}

// A down set under an output floor the 2 s rule already proved in this session: refused after kScpKnownFloorMs, when VBUS has sat on that
// floor since the writes. A move of 15 mV gives this set the full 2 s back. A level the band check would take is left to it, and a
// set the readback shows as taken is refused only at a floor scp_floored named, as there.
bool Engine::scp_known_floor(int vbus, std::uint32_t now) {
    const int floor = scp_floor_mv_ ? scp_floor_mv_ : scp_refused_mv_, off = std::abs(adapter_mv_ - target_mv_);
    if (std::abs(vbus - scp_rest_mv_) >= kScpDriftMv) scp_rest_mv_ = -kScpDriftMv;   // moved: never matches again for this set
    if (!floor || !rb_seen_ || target_mv_ + kScpSetTolMv >= floor || std::abs(vbus - floor) > kScpSetTolMv || scp_rest_mv_ < 0 ||
        now - band_ms_ < kScpKnownFloorMs) return false;
    const bool band = in_band(target_mv_, vbus);
    if (band && !(off >= kScpRbOffMv && std::abs(vbus - adapter_mv_) < std::abs(vbus - target_mv_))) return false;
    if (!scp_floor_mv_) return off > kScpSetTolMv;
    if (!band) env_.log_scp_floor(vbus, target_mv_);
    return true;
}

bool Engine::scp_unmoved(int vbus) const {
    const int step = target_mv_ - entry_mv_;
    if (std::abs(step) < kScpNoChangeStepMv) return false;
    return (step > 0 ? vbus - entry_mv_ : entry_mv_ - vbus) < kScpNoChangeMv;
}

void Engine::poll_step() {
    if (state_ != State::Negotiating && state_ != State::Active) return;
    const std::uint32_t now = env_.now_ms();
    const int vbus = env_.vbus_mv();
    if (vbus < 0) return abort(Fail::NoMonitor);
    reached_mv_ = vbus;
    // A down-target below where VBUS started, with VBUS not risen above that start level, is a target that was never
    // reached (the row ends as "voltage not reached"), not an overvoltage.
    const bool unmoved = entry_mv_ > 0 && target_mv_ < entry_mv_ && vbus <= entry_mv_ * 103 / 100;
    if (vbus > env_.ceiling_mv()) return abort(Fail::Overvoltage);   // the monitor's own limit: an overvoltage whoever answered
    if (env_.hv_locked() && (target_mv_ > kLockMv || vbus > kLockVbusMv)) return abort(Fail::OverLimit);   // HID-cable loop
    // Past the target's guard band. Before the charger has answered AFC / FCP / SCP itself this is a QC-only source following the
    // D+/D- levels: the bus is dropped all the same, but the finding is "not supported", not an overvoltage.
    // VIVO is the same case while no frame of the charger has been heard (vheard_); its NoResponse stays as it is, that is a result of its own.
    if (over_guard(guard_mv(), vbus) && !unmoved)
        return abort(unacked_handshake() || (proto_ == Proto::Vivo && !vheard_) ? Fail::Unsupported : Fail::Overvoltage);
    if (phase_ == Phase::Qc3Loop && state_ == State::Negotiating && now - band_ms_ >= kQc3TransitionMs)
        return abort(Fail::NoBand);
    // Open-loop bound (inferred): once the pulse size is known, the pulses sent explain a highest level; above it
    // the charger moved on its own, which the 110 % guard alone would let through.
    if (phase_ == Phase::Qc3Loop && qc3_learned_ && vbus > qc::open_loop_limit_mv(entry_mv_, target_mv_, qc3_step_mv_))
        return abort(Fail::Overvoltage);
    if (vooc_family(proto_) && vooc_inline_blocked()) return abort(Fail::Inline);

    bool rests_at_5v = false;
    switch (phase_) {
    case Phase::RedetectHold:
        if (now >= due_ms_) begin_protocol();
        return;
    case Phase::HsDischarge: case Phase::HsFloatDp: case Phase::HsBias: case Phase::HsWaitDrop: {
        const Fail f = hs_step(now);
        if (f != Fail::None) abort(f);
        return;
    }
    case Phase::Qc3Enter:
    case Phase::Qc3Loop:
        if (qc3_poll(now, vbus, rests_at_5v)) return;
        break;
#if K2_LAB
    case Phase::Qc35: return qc35_poll(now, vbus);
#endif
    case Phase::HsbReset: case Phase::HsbBias: case Phase::HsbWake: case Phase::HsbWaitLow: case Phase::HsbFinish:
        return hsb_poll(now);
    case Phase::Script:
        if (now >= due_ms_) run_script();
        return;
    case Phase::Join: {
        const bool scp = proto_ == Proto::Scp;
        if (join_w_ > 0) {   // one exchange a pass, as run_script(): FCP Vout 5 V, then the enable
            const bool vout = join_w_ == 2;
            const std::uint8_t reg = vout ? accp::kRegFcpVout : accp::kRegFcpVoutEn;
            const std::uint8_t val = vout ? *accp::fcp_vout_code(kConfirmAboveMv) : 1;
            const bool ok = reg_write(reg, val);
            env_.log_write(reg, val, ok);
            if (!ok) return fresh_start();
            --join_w_;
            return;
        }
        if (pd::is_vsafe5(vbus)) {
            if (!join_base_ms_) join_base_ms_ = now ? now : 1;
            if (now - join_base_ms_ < (scp ? kScpJoinBaselineMs : kQc3EnterWaitMs)) return;
            applied_mv_ = target_mv_;
            if (!scp) {   // as the handshake leaves it: at 5 V, D+ 0.6 V, D- 0 V
                entry_mv_ = vbus;
                prev_mv_ = kConfirmAboveMv;
                band_ms_ = now;
                return go(Phase::Qc3Enter, 0);
            }
            build_script();
            return begin_script();
        }
        join_base_ms_ = 0;
        if (now - phase_ms_ >= (scp ? kScpJoinSettleMs : kQc3JoinSettleMs)) return fresh_start();
        return;
    }
    case Phase::ScpKeep:
        if (now < due_ms_) return;
        keep_alive();
        if (state_ == State::Failed || phase_ != Phase::ScpKeep) return;   // over, or the level is being written again (scp_full_set)
        // Below the output's floor: "set not taken" with the session kept, as a clamped set (a sweep counts the point untaken).
        if (state_ == State::Negotiating && (scp_known_floor(vbus, now) || scp_floored(vbus, now))) return abort(Fail::SetIgnored);
        // Flat: the charger's fault only when its set readback shows the target (the FH22 stores a 16-bit set it never applies).
        if (state_ == State::Negotiating) {
            const bool clamped = scp_clamped(vbus, now);   // called every pass: it tracks the readback
            if (now - band_ms_ >= kScpNoChangeMs && (scp_unmoved(vbus) || clamped)) {
                if (std::abs(adapter_mv_ - target_mv_) <= kScpSetTolMv) return abort(Fail::NoChange);
                if (target_mv_ < vbus) scp_refused_mv_ = vbus;   // scp_known_floor: the lower and next sets need not wait 2 s again
                return abort(Fail::SetIgnored);
            }
        }
        break;
    case Phase::VoocListen:
    case Phase::VoocRest:
        return vooc_poll(now);
    case Phase::UfcsOpen: case Phase::UfcsPing: case Phase::UfcsCaps: case Phase::UfcsRequest:
    case Phase::UfcsPower: case Phase::UfcsKeep:
        return ufcs_poll(now);
    case Phase::VivoOpen: case Phase::VivoSeq: case Phase::VivoRun:
        return vivo_poll(now);
    case Phase::AfcSettle:
    case Phase::AfcSend:
        return afc_poll(now);
    case Phase::Qc2Settle:
    case Phase::Band:
        break;
    default:
        return;
    }

    const bool band = phase_ == Phase::Qc3Loop
                          ? (qc3_cmd_n_ == 0 && (qc::in_pass_band(qc3_level(vbus), target_mv_) || rests_at_5v || below_floor()))
                          : in_band(target_mv_, vbus);
    // Phases that get here: Qc2Settle / Qc3Loop / ScpKeep wait kQc2TransitionMs (12 s) for the band, Band waits kBandTimeoutMs.
    static_assert(kQc2TransitionMs == 12000);
    // SCP: VBUS nearer a set readback kScpRbOffMv or more off the target than the target is the adapter's own level (the FH22 holds 4.8 V
    // at its 5 V floor, inside 4.8 V's band): not reached; scp_clamped ends it "set not taken". Only while Negotiating: an Active level stays.
    // Until the level's readback is judged (scp_readback: at once with VBUS moving, else ~200 ms after the writes) a level waits for it.
    const bool rb_held = proto_ == Proto::Scp && (!rb_seen_ || (adapter_mv_ > 0 && std::abs(adapter_mv_ - target_mv_) >= kScpRbOffMv &&
                         std::abs(vbus - adapter_mv_) < std::abs(vbus - target_mv_)));
    if (band && !(rb_held && state_ == State::Negotiating)) {
        state_ = State::Active;
        lost_ms_ = 0;
        band_ms_ = now;
    } else if (state_ == State::Active) {
        if (lost_ms_ == 0) lost_ms_ = now;
        else if (now - lost_ms_ >= kLostMs) abort(Fail::SourceLost);
    } else if (now - band_ms_ >= (phase_ == Phase::Band ? kBandTimeoutMs : kQc2TransitionMs)) {
        // SCP: a set readback that never showed the target (the FH22 holds 4.5 V at its 5 V floor) is "set not taken".
        const bool untaken = proto_ == Proto::Scp && adapter_mv_ > 0 && std::abs(adapter_mv_ - target_mv_) > kScpSetTolMv;
        abort(untaken ? Fail::SetIgnored : Fail::NoBand);
    }
}

}  // namespace k2::fc
