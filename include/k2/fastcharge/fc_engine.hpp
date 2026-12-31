// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fast-charge trigger engine (pure state machine, host-tested): drives one protocol at a time through
// an Env (clock, VBUS/D+/D- readings, D+/D- levels). It never blocks for more than one timed pulse
// list; every wait is a deadline checked in poll(), so BACK stays responsive.
//
// Safety rules enforced here, not by the callers:
//  - nothing starts without a VBUS ceiling (no power monitor => refused);
//  - a request above 5 V needs `confirmed == true`;
//  - requests are clamped to the ceiling (or refused when a discrete level exceeds it);
//  - every poll compares measured VBUS against the ceiling and target + 10 %, and aborts;
//  - abort and stop() send both data lines to 0 V (charger falls back to 5 V), then the idle state.
#pragma once
#include "k2/core/bss_zero.hpp"
#include "k2/core/build_config.h"
#include <cstdint>
#include <span>

#include <algorithm>
#include <array>
#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/fc_safety.hpp"
#include "k2/fastcharge/fc_seq.hpp"
#include "k2/pd/link_guard.hpp"
#include "k2/fastcharge/qc.hpp"
#include "k2/fastcharge/qc35.hpp"
#include "k2/fastcharge/ufcs.hpp"
#include "k2/fastcharge/ufcs_hs.hpp"
#include "k2/fastcharge/vivo.hpp"
#include "k2/fastcharge/vooc.hpp"

namespace k2::fctrig { struct HwEnv; }

namespace k2::fc {

inline constexpr std::uint32_t kQc2TransitionMs = 12000;
// SCP early end: every setpoint write acked, yet VBUS has not moved toward a target at least kScpNoChangeStepMv away by
// kScpNoChangeMs after the last write. A passing 4.5 V row moved 0.5 V within 150 ms of the Vset ack (2026-11 capture), so 2 s is
// over ten times the slowest observed answer; the 100 mV is above the monitor's noise and below any slew that counts as following.
inline constexpr std::uint32_t kScpNoChangeMs = 2000;
// A kept SCP session (Engine::keep) nobody retargets within this long is released.
inline constexpr std::uint32_t kScpHoldMs = 4000;
// The ACCP timeout exit (FCP / SCP): the lines stay as the session held them, no traffic, for this long, then go passive. The adapter
// drops out of ACCP after 500 ms of silence (see Engine::keep_alive) and returns to its 5 V default by itself; 700 ms is that timeout
// plus 200 ms for its timer granularity and the last exchange still on the wire. kAccpExitMaxMs caps the extra wait of a session that was
// above 5 V at the stop (the adapter slews down by itself): past it the 0 V bus reset takes over.
inline constexpr std::uint32_t kAccpExitMs = 700, kAccpExitMaxMs = 3000;
inline constexpr int kScpNoChangeMv = 100, kScpNoChangeStepMv = 300;
inline constexpr int kScpSetTolMv = 50;   // the set readback (0xB8/0xB9) counts as the target within this (0xCA steps 10 mV)
// A clamped set: VBUS within kScpClampTolMv of a readback that is not the target and has held kScpClampMs (Engine::scp_clamped).
inline constexpr int kScpClampTolMv = 150;
// A readback this far off the target, with VBUS nearer it than the target, is no band for a Negotiating level (a 100 mV sweep step).
inline constexpr int kScpRbOffMv = 100;
inline constexpr std::uint32_t kScpClampMs = 1000;
// A down set from kScpStoppedFromMv or less (12 V + 5 %) whose VBUS fell and then stopped above the target: refused after this long within
// kScpFlatMv, the readback off the target (Engine::scp_floored). Recorded sets that were taken: at the level 250 ms after the last write
// (Huawei 100W from 11 V: 611 ms). From above 12 V it is kScpNoChangeMs.
inline constexpr std::uint32_t kScpStoppedMs = 800;
inline constexpr int kScpFlatMv = 20, kScpStoppedFromMv = 12600;
inline constexpr std::uint32_t kQc3StableQuietMs = 100;   // QC3: no pulse and no movement for this long before "stable" counts
// A set under a floor proved in this session: refused this long after its writes with VBUS still on it (Engine::scp_known_floor).
inline constexpr std::uint32_t kScpKnownFloorMs = 300;
inline constexpr int kScpDriftMv = 15;

enum class Proto : std::uint8_t { Qc2, Qc3, Qc3Plus, Afc, Fcp, Scp, Vooc, SuperVooc, SuperVooc65, Ufcs, Vivo, Count };
enum class State : std::uint8_t { Idle, Negotiating, Active, Failed };
enum class Fail : std::uint8_t {
    None, NeedConfirm, OverLimit, NoMonitor, Busy, Unsupported,
    NoHandshake, NoResponse, NoBand, Overvoltage, SourceLost, Aborted,
    Inline,     // a PD contract or a load is attached behind the K2 and nothing overrode the guard
    NoAnswer,   // VOOC: no frame heard after either wake (an all-ones frame counts as none). Wire value 13, once "needs load"
    NoVoltage,  // SVOOC "handshake ok": no longer produced (the K2 answers no VOOC command); kept for stored results
    Detected,   // SCP: every identifying read answered; VOOC family: the adapter clocked its ident and nothing was answered.
                // Not a failure: the row passes as "detected"
    NoChange,   // SCP: every setpoint write acked, VBUS did not move toward the target within kScpNoChangeMs
    SetIgnored, // SCP: as NoChange, but the adapter's set readback (0xB8/0xB9) never showed the target: the request is not proven
    NoVbus,     // the charger is dark and stayed dark, or the K2 may not present an Rd (pd_exit.hpp); no session ends with it
    NoReady,    // UFCS: the charger accepted the Request and sent no Power_Ready within ufcs::kPowerWaitMs
};

// VOOC wake lists (the fake chargers count wakes by these lengths): the phone's burst of the 2026-11-11 capture, D+ 40 x
// (3.3 V 300 us, 0 V 300 us); and the 13-period train of the 2026-11-02 work.
inline constexpr std::size_t kVoocBurstSteps = 80, kVoocTrainSteps = 13 * 4 + 3;

// The VOOC family's detection session (one session answers VOOC, SVOOC and SVOOC65): wake, listen, and when nothing was
// heard rest and wake again with the other wake list (burst, then train). The adapter clocked its first ident 495-555 ms
// after a wake in every capture, so lines that sat still for kVoocQuietListenMs end the listen. Any D+ edge, any frame (all ones
// too), or a source known by its VID as OPPO / OnePlus / vivo keeps the full 1.6 s for the rest of the session. Two tries cover
// both wake lists, always both (the OnePlus USB-C port answered only the second). A still line ends the session after
// 2 x 0.8 s + 2.0 s rest = 3.6 s; at most 2 x 1.6 s + 2.0 s = 5.2 s (plus the two wake plays, 24 ms and 48 ms), which still
// fits one clean window of a port that cuts VBUS at 5 V (charger test kCutStepBudgetMs, 5.5 s): a 2.0 s listen would not.
inline constexpr std::uint32_t kVoocQuietListenMs = 800;
inline constexpr std::uint32_t kVoocWakeListenMs = 1600;   // no ident this long after a wake: rest and try again
inline constexpr std::uint32_t kVoocRestMs = 2000;         // lines idle between wakes
inline constexpr int kVoocTries = 2;                       // wakes before the adapter is called silent ("no answer")
inline constexpr std::uint32_t kVoocDetectMaxMs = kVoocTries * kVoocWakeListenMs + (kVoocTries - 1) * kVoocRestMs;   // 5200

// The HID-cable loop 5 V lock (Env::hv_locked): the highest target, and the highest VBUS a running session may show.
inline constexpr int kLockMv = 5000, kLockVbusMv = 5500;

const char* name(Proto p);
const char* name(State s);
const char* name(Fail f);
// The [FC] state line: a session that ends as Fail::Detected is a pass (the row reads "detected"), so its line says
// `VOOC detected vbus=...` and carries no reason; a real failure stays `failed ... reason=<why>`.
constexpr bool log_is_failure(State s, Fail f) { return s == State::Failed && f != Fail::Detected; }
const char* log_name(State s, Fail f);

// Everything the engine touches. The firmware glue (k2::fctrig) and the host fakes implement it;
// the defaults do nothing so a test only overrides what it needs.
// The firmware has one Env, fctrig::HwEnv, and calls it directly (no vtable); host tests keep virtual dispatch.
#ifdef __arm__
#define K2_FC_ENV_VIRTUAL
#define K2_FC_ENV_PURE
#define K2_FC_ENV_OVERRIDE
using EnvT = fctrig::HwEnv;
#else
#define K2_FC_ENV_VIRTUAL virtual
#define K2_FC_ENV_PURE = 0
#define K2_FC_ENV_OVERRIDE override
struct Env;
using EnvT = Env;
#endif

struct Env {
    K2_FC_ENV_VIRTUAL std::uint32_t now_ms() { return 0; }
    K2_FC_ENV_VIRTUAL int vbus_mv() { return -1; }       // measured VBUS, < 0 when unknown
    K2_FC_ENV_VIRTUAL int dp_mv() { return -1; }
    K2_FC_ENV_VIRTUAL int dm_mv() { return -1; }
    K2_FC_ENV_VIRTUAL int ceiling_mv() { return 0; }     // power::max_request_mv(); 0 = nothing may be triggered
    K2_FC_ENV_VIRTUAL link::Reason inline_reason() { return link::Reason::None; }   // k2::link::inline_now()
    // Only the source's own unanswered caps behind the K2 (k2::link::silent_caps_only_now()): the one inline case a VOOC-family
    // start may override, and only when its caller allowed inline.
    K2_FC_ENV_VIRTUAL bool silent_caps_only() { return false; }
    // The HID-cable loop 5 V lock (k2::loopguard::locked()): no target above kLockMv starts or is retargeted to (OverLimit),
    // and a running session above it, or with VBUS above kLockVbusMv, is aborted with OverLimit (both lines to 0 V).
    K2_FC_ENV_VIRTUAL bool hv_locked() { return false; }
    K2_FC_ENV_VIRTUAL void set_dp(Drive) {}
    K2_FC_ENV_VIRTUAL void set_dm(Drive) {}
    K2_FC_ENV_VIRTUAL void play(std::span<const Step>) {}   // blocking timed list
    // One ACCP/AFC wire exchange: ping, tx bytes, ping, rx bytes (rx may be empty). False when the
    // charger did not answer the ping or the reply failed its checks.
    K2_FC_ENV_VIRTUAL bool xfer(std::span<const std::uint8_t>, std::span<std::uint8_t>) { return false; }
    // The same exchange tried exactly once (the hardware xfer() repeats it up to three times back to back). AFC uses this one: a
    // missed slave ping is retried by the engine after the lines have sat low, not in a tight loop.
    K2_FC_ENV_VIRTUAL bool xfer_once(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) { return xfer(tx, rx); }
    // One line per AFC exchange: n counts the session's exchanges from 1, tx is the command byte, rx the byte heard (-1 when the
    // exchange failed), vbus_mv the VBUS sample right after it.
    K2_FC_ENV_VIRTUAL void log_afc(int /*n*/, std::uint8_t /*tx*/, int /*rx*/, int /*vbus_mv*/) {}
    // The AFC settle ended: the highest D- level read while D+ sat at 0.6 V (0 = no BC1.2 short seen), D- now, ms waited.
    K2_FC_ENV_VIRTUAL void log_afc_settle(int /*short_mv*/, int /*dm_mv*/, int /*waited_ms*/) {}
    K2_FC_ENV_VIRTUAL void log_reg(std::uint8_t /*reg*/, std::uint8_t /*value*/) {}   // informational register reads
    K2_FC_ENV_VIRTUAL void log_qc3(int /*vbus_mv*/, int /*pending_mv*/, int /*step_mv*/, int /*n*/) {}   // one line per QC3 pulse batch
    K2_FC_ENV_VIRTUAL void log_qc3_floor(int /*floor_mv*/, int /*target_mv*/) {}   // QC3 down pulses stopped moving VBUS above the target
    K2_FC_ENV_VIRTUAL void log_qc3_rest(int /*level_mv*/, int /*target_mv*/) {}   // QC3 pulses move nothing; the level is inside the band
    K2_FC_ENV_VIRTUAL void log_qc3_coarse(int /*step_mv*/) {}   // a QC3+ session whose pulses move VBUS by QC3-sized steps (ends as no response)
    K2_FC_ENV_VIRTUAL void log_write(std::uint8_t /*reg*/, std::uint8_t /*value*/, bool /*acked*/) {}   // each register write and whether it was ACKed
    K2_FC_ENV_VIRTUAL void log_scp_join(bool /*fell_back*/, int /*vbus_mv*/) {}   // join_scp() began (false) / fell back to a fresh start (true)
    K2_FC_ENV_VIRTUAL void log_qc3_rejoin(int /*vbus_mv*/) {}   // a QC3 join of the QC2 session that did not take: the full handshake follows
    K2_FC_ENV_VIRTUAL void log_scp_floor(int /*floor_mv*/, int /*target_mv*/) {}
#if K2_LAB
    K2_FC_ENV_VIRTUAL void log_qc35(int /*tier_w*/, int /*step_mv*/, bool /*ok*/) {}   // the tier query's result
#endif
    K2_FC_ENV_VIRTUAL void log_plus_coarse(int /*step_mv*/) {}   // a QC3+ session's charger moved in a QC3-sized step (the smallest one so far)   // an SCP down set held above its band: the output's floor
    // VOOC: one adapter command frame (9 bits: 8 command bits + a trailing 0, D+ clocked) or -1 when none
    // arrived within the timeout. There is no transmit: the engine answers nothing (operator rule 2026-11-11).
    K2_FC_ENV_VIRTUAL int vooc_rx(std::uint32_t /*timeout_us*/) { return -1; }
    // UFCS over USART2: ufcs_open() runs the D+/D- handshake and claims the UART (false when the
    // handshake got no answer); ufcs_send() writes one frame; ufcs_recv() moves the bytes received so
    // far into the buffer without blocking; ufcs_close() releases the UART. reset_bus() also closes it.
    K2_FC_ENV_VIRTUAL bool ufcs_open() { return false; }
    // The same open as steps (k2/fastcharge/ufcs_hs.hpp), one per poll while the engine sits in UfcsOpen: `begin` on the first
    // call of a session, Pending until the handshake is up and the UART claimed (Up) or every attempt failed (Failed).
    // ufcs_open_cancel() drops a handshake still running (the session ended under it). The default runs ufcs_open() at once.
    K2_FC_ENV_VIRTUAL ufcs::HsStep ufcs_open_step(bool /*begin*/) { return ufcs_open() ? ufcs::HsStep::Up : ufcs::HsStep::Failed; }
    K2_FC_ENV_VIRTUAL void ufcs_open_cancel() {}
    K2_FC_ENV_VIRTUAL bool ufcs_send(std::span<const std::uint8_t>) { return false; }
    K2_FC_ENV_VIRTUAL std::size_t ufcs_recv(std::span<std::uint8_t>) { return 0; }
    K2_FC_ENV_VIRTUAL void ufcs_close() {}
    // The runtime frame/timing tuner (k2/fastcharge/ufcs_tune.hpp); the default is the published standard format.
    K2_FC_ENV_VIRTUAL const ufcs::Tuner& ufcs_tuner() { return ufcs::kDefaultTuner; }
    // UFCS wire diagnostics (log only, they never change what the engine decides): bytes the receiver
    // dropped (`held` is the whole accumulator, `used` how many of it went, `why` the parse verdict),
    // each decoded frame, and each retransmit (`what` names the phase, `pending` is the partial
    // frame still waiting in the accumulator).
    K2_FC_ENV_VIRTUAL void log_ufcs_drop(std::span<const std::uint8_t> /*held*/, std::size_t /*used*/, ufcs::Why /*why*/) {}
    K2_FC_ENV_VIRTUAL void log_ufcs_frame(const ufcs::Frame&) {}
    K2_FC_ENV_VIRTUAL void log_ufcs_echo() {}   // the session ends: only our own frames came back (D+/D- shorted)
    K2_FC_ENV_VIRTUAL void log_ufcs_retry(const char* /*what*/, int /*try_no*/, std::span<const std::uint8_t> /*pending*/) {}
    K2_FC_ENV_VIRTUAL void log_ufcs_exit(bool /*acked*/, std::uint32_t /*ms*/, int /*vbus_mv*/) {}   // the Exit_UFCS_Mode wait ended
    K2_FC_ENV_VIRTUAL void log_ufcs_busy_retry(std::uint32_t /*ms*/) {}   // a Request refused as busy goes out again after this wait
    // One line per information question as it ends (answered, refused, silent), and the link reset or lost behind one.
    K2_FC_ENV_VIRTUAL void log_ufcs_info(int /*ask*/, const ufcs::Answers&) {}
    K2_FC_ENV_VIRTUAL void log_ufcs_after(int /*ask*/, std::uint32_t /*ms*/) {}
    K2_FC_ENV_VIRTUAL std::uint32_t entropy() { return now_ms(); }   // a word that differs at every call (the cycle counter)
    // VIVO uses the same UART calls; vivo_open() only claims the UART with D+/D- high-Z (there
    // is no D+/D- handshake for it). False when the UART could not be claimed.
    K2_FC_ENV_VIRTUAL bool vivo_open() { return false; }
    K2_FC_ENV_VIRTUAL void reset_bus() {}                   // both lines to 0 V now, passive idle after 500 ms
    K2_FC_ENV_VIRTUAL bool reset_busy() { return false; }
    K2_FC_ENV_VIRTUAL void idle_bus() {}                    // both lines to the passive idle now (the ACCP timeout exit: no 0 V step)
    // One line per ACCP (FCP / SCP) session exit: the 700 ms timeout exit or the 0 V bus reset, VBUS now, ms since the stop.
    K2_FC_ENV_VIRTUAL void log_accp_exit(bool /*timeout*/, int /*vbus_mv*/, std::uint32_t /*ms*/) {}

protected:
    ~Env() = default;
};

// What the last sessions learned about the charger, for the planner that sizes later rows (the charger test). The SCP limits
// are re-read by every SCP session and the UFCS Output_Capabilities by every UFCS session; a list is empty / `valid` false until
// the session that reads it got its answer, and it stays after the session ends.
struct Caps {
    accp::ScpCaps scp K2_BSS_ZERO;
    std::array<ufcs::Cap, ufcs::kMaxCaps> ufcs K2_BSS_ZERO;
    std::uint8_t ufcs_n K2_BSS_INIT(0);
    ufcs::Answers msgs K2_BSS_ZERO;   // what the UFCS session's information questions brought
};

// RAM-only A/B knob of the ACCP exit (the charger test's legacy tune): 1 = the timeout exit (default), 0 = the 0 V bus reset.
void accp_exit_set(std::uint8_t mode);
std::uint8_t accp_exit_mode();

#ifdef __arm__
}  // namespace k2::fc
namespace k2::fctrig {
struct HwEnv final {
    const ufcs::Tuner& ufcs_tuner();
    std::uint32_t now_ms();
    int vbus_mv();
    int dp_mv();
    int dm_mv();
    int ceiling_mv();
    link::Reason inline_reason();
    bool silent_caps_only();
    bool hv_locked();
    void set_dp(fc::Drive d);
    void set_dm(fc::Drive d);
    void play(std::span<const fc::Step> s);
    bool xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx);
    bool xfer_once(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx);
    void log_afc(int n, std::uint8_t tx, int rx, int vbus_mv);
    void log_afc_settle(int short_mv, int dm_mv, int waited_ms);
    void log_reg(std::uint8_t reg, std::uint8_t value);
    void log_qc3(int vbus_mv, int pending_mv, int step_mv, int n);
    void log_qc3_floor(int floor_mv, int target_mv);
    void log_qc3_rest(int level_mv, int target_mv);
    void log_qc3_coarse(int step_mv);
    void log_plus_coarse(int step_mv);
#if K2_LAB
    void log_qc35(int tier_w, int step_mv, bool ok);
#endif
    void log_scp_floor(int floor_mv, int target_mv);
    void log_scp_join(bool fell_back, int vbus_mv);
    void log_qc3_rejoin(int vbus_mv);
    void log_write(std::uint8_t reg, std::uint8_t value, bool acked);
    int vooc_rx(std::uint32_t timeout_us);
    ufcs::HsStep ufcs_open_step(bool begin);
    void ufcs_open_cancel();
    bool vivo_open();
    bool ufcs_send(std::span<const std::uint8_t> tx);
    std::size_t ufcs_recv(std::span<std::uint8_t> out);
    void ufcs_close();
    void log_ufcs_drop(std::span<const std::uint8_t> held, std::size_t used, ufcs::Why why);
    void log_ufcs_frame(const ufcs::Frame& f);
    void log_ufcs_busy_retry(std::uint32_t ms);
    void log_ufcs_info(int ask, const ufcs::Answers& q);
    void log_ufcs_after(int ask, std::uint32_t ms);
    std::uint32_t entropy();
    void log_ufcs_exit(bool acked, std::uint32_t ms, int vbus_mv);
    void log_ufcs_echo();
    void log_ufcs_retry(const char* what, int try_no, std::span<const std::uint8_t> pending);
    void reset_bus();
    bool reset_busy();
    void idle_bus();
    void log_accp_exit(bool timeout, int vbus_mv, std::uint32_t ms);
};
}  // namespace k2::fctrig
namespace k2::fc {
#endif

class Engine {
public:
    explicit Engine(EnvT& env) : env_(env) {}

    // Begin a trigger; Fail::None when accepted. Refusals leave the pins untouched. `allow_inline`
    // overrides the guard against a PD contract or a load behind the K2; it never replaces `confirmed`.
    // `scp_ma` is the SCP current limit written before the target voltage; 0 = detect only (the adapter registers
    // are read, nothing is written, the session ends as Fail::Detected). Other protocols ignore it.
    // `ufcs_ma` is the UFCS Request current (0 = ufcs::kNoCableMa, the no-cable-info default), held to the mode's range.
    Fail start(Proto p, int target_mv, bool confirmed, bool allow_inline = false, int scp_ma = accp::kScpInitMa,
               int ufcs_ma = 0);
    // The refusals start() gives before it looks at the line (a running session, the target, the confirm): the PD exit
    // (k2/fastcharge/pd_exit.hpp) asks first, so a request refused anyway never detaches the charger.
    Fail precheck(Proto p, int target_mv, bool confirmed) const;
    // The charger test's first D+/D- unit after an attach: D+ goes to 0.6 V during the attach's settle, so the charger's ~1.25 s HVDCP
    // timer runs under it (pattern idle-0.6V-enters-hvdcp: only while the run asks). begin starts the handshake steps at 5 V with
    // nothing else on the line; every later poll asks again (begin false), within 300 ms, or the lines are released. True = biased. D- goes
    // to 0 V at the charger's drop, never 0.6 / 0.6 V. The state stays Idle; start() of FCP / AFC / QC2 / QC3 / QC3+ goes on from there, any
    // other start, a dip, a rise, an inline reason or a D- that does not follow D+ releases the lines.
    bool early_bias(bool begin);
    bool biased() const { return pre_ != Pre::Off; }
    // Change the target of a running trigger (QC2 level, QC3 voltage, a new UFCS Request at `ufcs_ma`).
    // `scp_ma` >= 0 sets the SCP current limit of the new level (an SCP session the first row left detect-only gets its init then).
    Fail set_target(int target_mv, bool confirmed, int ufcs_ma = 0, int scp_ma = -1);
    // SCP: with keep(true) a session that ends Detected, NoChange or SetIgnored is not released: the lines stay as they are, the keep-alive reads
    // go on and set_target() takes the next level on the live session (held()), so the next rows skip the BC1.2 re-detection and the
    // SCP detection. The state reads Failed with that fail until then; stop(), start() or kScpHoldMs release it. start() clears the flag.
    void keep(bool on) { keep_ = on; }
    bool held() const { return held_; }
    // The source is an OPPO / OnePlus / vivo one by its USB VID: the next VOOC sessions listen the full time after each wake.
    void vooc_vendor(bool on) { vooc_vendor_ = on; }
    // SCP inside a live FCP session (the charger test's FCP -> SCP hand-over): FCP brings the output back to 5 V, then the SCP script
    // runs on the same ACCP session, no D+/D- reset and no strict handshake. A charger that does not answer the SCP type read there
    // (silence, a NACK, type bit 4 clear) or never gets back to 5 V gets today's fresh start (release, strict handshake): the join
    // only saves time, it decides no verdict. Refused (Unsupported) unless an answered FCP session is Active.
    Fail join_scp(int target_mv, int scp_ma);
    // The charger test's QC3 <-> QC3+ hand-over: the live (or held) continuous-mode session takes the other pulse size, no handshake.
    // QC3 also joins an Active QC2 session: 5 V first, 200 ms of vSafe5V, then the continuous mode. A join whose output does not come
    // back to 5 V or whose first pulses move nothing runs the full handshake (after the 500 ms hold) before any verdict.
    Fail join_qc3(Proto p, int target_mv);
#if K2_LAB
    // The QC3+ / QC3.5 tier query (qc35.hpp) on a live QC3 or QC3+ session at 5.5 to 6.4 V; asked for by the lab only. Ends the
    // session whatever the answer: 5 V and the lines released, the result in one log line.
    Fail probe_qc35();
#endif
    // Leave the session and go Idle. A running UFCS session first sends Exit_UFCS_Mode and keeps the UART (D- idle high)
    // until the source's ACK or kUfcsExitMs, which poll() serves (exiting()); only then the bus reset takes both lines to 0 V:
    // D- low for 2 ms or more while the source is still in UFCS mode is a hardware reset, which cuts VBUS. Every other
    // protocol and a failed session reset at once; a repeated stop() keeps the wait (stop_now() and start() end it).
    // ask: an Active UFCS session at 5 V first asks its first `ask` questions (ufcs::kAsksInfo or kAsks). It stays Active, with exiting()
    // true, until the last one is answered, refused or silent, then sends the Exit; a source that resets or is lost meanwhile ends it Idle.
    // A second stop() without `ask` sends the Exit at once.
    void stop(int ask = 0);
    // The live UFCS session asks its first `n` questions, each once, in its keep-alive gaps; by itself it asks none. False: no session
    // holds a level, or its source reset the link behind a question.
    bool ufcs_questions(int n);
    // An FCP / SCP session that is Active (or kept) at 5 V leaves the other way: the keep-alive and every exchange stop, the lines
    // stay as the session held them for kAccpExitMs (the adapter's 500 ms ACCP timeout), then go passive: no 0 V step, which makes
    // some adapters restart the whole port. Above 5 V the 5 V level is written first. A failed or unknown session, VBUS not at 5 V,
    // or accp_exit_set(0) keeps the 0 V bus reset. exiting() is true meanwhile.
    // Return to 5 V now (reset helper), no Exit_UFCS_Mode wait: the guards' stop (inline, overvoltage, no monitor).
    void stop_now();
    // An Exit_UFCS_Mode wait is running: the state is Idle, but the UART still holds D+/D-.
    bool exiting() const { return phase_ == Phase::UfcsExit || phase_ == Phase::AccpDown || phase_ == Phase::AccpExit || uleave_; }
    // End an Exit_UFCS_Mode wait now (lines released, the reset stamped); a no-op otherwise. start() calls it.
    void finish_exit();
    void poll();
    // Only the UFCS message exchange (ACKs, retransmissions, timers) of poll(): safe to call from inside a long blocking
    // draw, so a source's tACKReceive window does not depend on how long the main loop spends elsewhere. No-op outside UFCS.
    void service_ufcs();
    // The QC2 / QC3 / QC3+ HVDCP handshake steps only (discharge, float, bias, the wait for the charger's drop), from the same LCD
    // idle hook: a draw delays a step by at most one hook round (the hook runs once 1 ms has passed, lcd::kServiceUs) instead of by the
    // whole draw. Never logs, blocks or aborts; a step that went wrong is left to poll(), which aborts. A no-op inside poll() / inside
    // itself (guarded), for FCP (its drop starts the register script, which only poll() runs) and outside the handshake.
    void service_hs();

    State state() const { return state_; }
    // Whether a session of `p` ever opens a window paint_critical() reports; the UI asks it before the engine starts (to say why the
    // screen will sit still). The QC2 / QC3 / QC3+ handshake is served by service_hs() and AFC has only tolerant phases.
    static constexpr bool blocks_paint(Proto p) {
        return p != Proto::Qc2 && p != Proto::Qc3 && p != Proto::Qc3Plus && p != Proto::Afc && p != Proto::Count;
    }
    // The engine is inside a window it times itself from poll() (nothing else serves it): the FCP / SCP handshake pulses (Hs* of
    // FCP, Hsb*: ms-timed D+/D- steps and a wake pulse), the VOOC receive slices (15 ms: a frame between two of them is lost), the
    // UFCS handshake (UfcsOpen; the Ping..Keep exchange is served by the LCD idle hook) and the vivo UART frames. A redraw there
    // (even a 5 ms one) can cost the handshake, so the charger-test page paints nothing while this is true. The settle and loop
    // phases (QC2 / QC3 / AFC / SCP keep-alive), the QC2 / QC3 / QC3+ handshake (service_hs()), the SCP reset (a plain wait: a
    // late end of it is harmless) and the hook-served UFCS exchange are tolerant: they are not listed.
    bool paint_critical() const {
        if (state_ != State::Negotiating && state_ != State::Active) return false;
        switch (phase_) {
        case Phase::HsDischarge: case Phase::HsFloatDp: case Phase::HsBias: case Phase::HsSample: case Phase::HsWaitDrop:
            return proto_ == Proto::Fcp;
        case Phase::HsbBias: case Phase::HsbWake: case Phase::HsbWaitLow: case Phase::HsbFinish:
        case Phase::VoocListen:
        case Phase::UfcsOpen:
        case Phase::VivoOpen: case Phase::VivoSeq: case Phase::VivoRun: return true;
        default: return false;
        }
    }
    Proto proto() const { return proto_; }
    Fail fail() const { return fail_; }
    int vooc_tries() const { return vooc_tries_; }   // VOOC/SVOOC wakes sent (1..3); 0 for other protocols
    // The opener the VOOC-family adapter clocked (vooc::is_detect_opener) when the session ended Detected; 0 otherwise. One ident proves the family, never the variant.
    std::uint8_t vooc_ident() const { return vooc_ident_; }
    bool ufcs_heard() const { return uheard_; }   // UFCS: a frame for the sink arrived in this session
    int target_mv() const { return target_mv_; }
    int reached_mv() const { return reached_mv_; }   // VBUS at the last poll while running
    int adapter_mv() const { return adapter_mv_; }   // SCP: voltage the adapter reports (0 = unknown)
    // QC3+: this session's charger moved in ~200 mV steps (per burst up, per pulse down), not 20 mV per pulse: the step, else 0.
    int plus_coarse_mv() const { return plus_coarse_mv_; }
    int qc3_pending_mv() const { return proto_ == Proto::Qc3 && phase_ == Phase::Qc3Loop ? qc3_pending_mv_ : 0; }   // pulses sent, VBUS not moved yet
    bool qc3_still() const;   // QC3: kQc3StableQuietMs since the last pulse and the last move (the charger test's sweep counts it as its settle)
    int qc3_floor_mv() const { return qc3_floor_mv_; }   // QC3: the level the charger stopped at under down pulses (0 = none seen)
    int adapter_ma() const { return adapter_ma_; }
    const Caps& caps() const { return caps_; }

private:
    enum class Phase : std::uint8_t {
        Off,
        RedetectHold,                                             // lines at 0 V until the charger's 500 ms re-detection hold is over
        HsDischarge, HsFloatDp, HsBias, HsSample, HsWaitDrop,     // HVDCP handshake
        Qc2Settle,
        Qc3Enter, Qc3Loop,
#if K2_LAB
        Qc35,
#endif
        AfcSettle, AfcSend, Band,
        HsbReset, HsbBias, HsbWake, HsbWaitLow, HsbFinish,       // strict handshake
        Script, ScpKeep,
        Join,                                                     // back to 5 V before SCP (from FCP) or QC3 (from QC2) takes the session
        VoocListen, VoocRest,
        UfcsOpen, UfcsPing, UfcsCaps, UfcsRequest, UfcsPower, UfcsKeep,
        VivoOpen, VivoSeq, VivoRun,
        UfcsExit,                                                 // Exit_UFCS_Mode sent, the UART kept until its ACK
        AccpDown, AccpExit,                                       // ACCP timeout exit: the 5 V write, then the silence window
    };
    enum class Pre : std::uint8_t { Off, Wait, Open };   // early_bias(): the handshake steps up to the drop / the drop came
    // UFCS message exchange (reverse-engineered): every message that is not an ACK / NCK waits for its ACK.
    enum class UKind : std::uint8_t { Main, Keep, Refuse, Soft };   // Main: Ping opener, Get_Output_Capabilities, Request
    enum class UPend : std::uint8_t { None, Ping, Caps, Request };       // a main message queued until tMsgTransDelay has passed

    struct Action {
        enum class Op : std::uint8_t { Read, Write, Write16 } op;   // Write16: a multi-byte write of a register pair
        enum class Chk : std::uint8_t { None, NonZero, Bit4Set, Bit4Clear, Log, Soft } chk;   // Soft: a write the adapter may refuse (FCP current)
        std::uint8_t reg;
        std::uint16_t val;   // a byte, or the 16-bit value of Write16
        std::uint16_t wait_ms;
    };
    void poll_step();        // poll() inside its re-entrancy guard
    Fail hs_step(std::uint32_t now);   // one HVDCP handshake step (HsDischarge .. HsWaitDrop), shared by poll() and service_hs()
    void hs_opened();
    void early_poll(std::uint32_t now);
    bool early_blocked();         // any inline reason but the source's own unanswered list
    void begin_protocol();   // the AFC / VOOC / UFCS / vivo openings, after the re-detection hold
    void build_script();
    void run_script();
    void keep_alive();
    void scp_readback();
    void scp_full_set();
    bool scp_moved(int vbus) const;
    bool vooc_inline_blocked();   // VOOC family: any inline reason, but the caller-allowed silent-caps window
    bool scp_unmoved(int vbus) const;
    bool scp_floored(int vbus, std::uint32_t now);
    bool scp_clamped(int vbus, std::uint32_t now);
    bool scp_known_floor(int vbus, std::uint32_t now);
    void ufcs_poll(std::uint32_t now);
    void ufcs_track(std::size_t n, UKind kind, std::uint32_t now);
    void ufcs_send_ctl(std::uint8_t cmd, UKind kind);
    void ufcs_send_request(int pos, int mv, int ma);
    void ufcs_send_queued(std::uint32_t now);
    void ufcs_on_ack(const ufcs::Frame& f, std::uint32_t now);
    void ufcs_on_msg(const ufcs::Frame& f, std::uint32_t now);
    void ufcs_implicit_ack();
    void ufcs_source_reset(std::uint32_t now);
    void ufcs_resend(std::uint32_t now);
    void ufcs_escalate(std::uint32_t now);
    void ufcs_clear();
    void ufcs_ask(std::uint32_t now);
    void ufcs_exit();
    void ufcs_give_up(Fail why);
    bool ufcs_reply(const ufcs::Frame& f);
    void ufcs_answered(int ask, ufcs::Answer how, std::uint8_t reason, std::span<const std::uint8_t> payload);
    void ufcs_blame();
    const char* ufcs_what() const;
    bool ufcs_take(ufcs::Frame& f);
    void vivo_poll(std::uint32_t now);
    bool vivo_take(vivo::Reply& r);
    void vivo_send(const vivo::Canned& c);
    void vivo_send_volt(int mv);
    void vivo_advance(std::uint32_t now);
    void vivo_release();
    bool reg_read(std::uint8_t reg, std::uint8_t& out);
    bool reg_write(std::uint8_t reg, std::uint8_t val);
    bool reg_write16(std::uint8_t reg, std::uint16_t val);
    void begin_script();
    void abort(Fail why);
    void release_bus();                   // UART closed, both lines to 0 V, the release stamped
    void ufcs_exit_poll(std::uint32_t now);
    bool accp_exit_ok(bool allow_write) const;
    void accp_exit_begin(bool keep_fail);
    void accp_exit_poll(std::uint32_t now);
    void go(Phase p, std::uint32_t wait_ms);
    void apply_target_levels();
    Fail validate(Proto p, int& target_mv, bool confirmed) const;
    Fail admit(Proto p, int& target_mv, bool confirmed) const;   // start()'s first refusals: busy, then validate()
    int guard_mv() const;

    // Scalars grouped by access width (u8/bool < 32 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; arrays/structs last.
    bool busy_ K2_BSS_INIT(false);           // poll() or service_hs() is running: the other one (reached through a draw) does nothing
    State state_ K2_BSS_INIT(State::Idle);
    Proto proto_ K2_BSS_INIT(Proto::Qc2);
    Fail fail_ K2_BSS_INIT(Fail::None);
    Phase phase_ K2_BSS_INIT(Phase::Off);
    bool afc_retried_ K2_BSS_INIT(false);    // the one retry of an unanswered first AFC exchange was used
    bool afc_short_seen_ K2_BSS_INIT(false); // the settle has judged D- once (qc::afc_ping_due)
    bool acked_ K2_BSS_INIT(false);
    bool vooc_vendor_ K2_BSS_INIT(false), vooc_full_ K2_BSS_INIT(false);   // vooc_vendor(); this session listens the full time
    std::uint8_t vooc_ident_ K2_BSS_INIT(0);   // VOOC: wakes sent, frames heard (not all ones)
    std::uint8_t ux_n_ K2_BSS_INIT(0), ux_drop_ K2_BSS_INIT(0);        // bytes held / bytes to drop (both below ufcs::kFrameMax)
    bool inline_ok_ K2_BSS_INIT(false);   // start() was allowed to run inline (the charger test's own PD-silent start)
    bool rb_seen_ K2_BSS_INIT(false);   // SCP: the set readback since the level's writes is good to judge by (the band waits for it)
    enum class Short : std::uint8_t { Off, On, Never } scp_short_ K2_BSS_INIT(Short::Off);   // SCP levels sent as the two-byte 0xB8 write alone
    bool scp_lone_ K2_BSS_INIT(false), scp_wide_ K2_BSS_INIT(false);   // this level was sent that way; the last two-byte write was acked
    bool rb_match_ K2_BSS_INIT(false);  // ... the last one read showed the target
    bool keep_ K2_BSS_INIT(false), held_ K2_BSS_INIT(false);   // keep(): hold an SCP session at its Detected / NoChange / SetIgnored end; held_: it is held now
    bool scp_read_ K2_BSS_INIT(false), scp_on_ K2_BSS_INIT(false);   // this session read the adapter's registers / wrote the enable and init
    bool joined_ K2_BSS_INIT(false);   // a session joined from FCP / QC2 that has not answered yet (join_scp: the type read, join_qc3: a pulse)
    std::uint8_t join_w_ K2_BSS_INIT(0);   // FCP writes (Vout 5 V, enable) still to go before the joined SCP script
    bool accp_quiet_ K2_BSS_INIT(false);   // the last release was the timeout exit: the lines sit passive, a repeated stop() must not reset them
    std::uint8_t uid_ K2_BSS_INIT(0);                       // message number of our next message (0..15); the source's ACK moves it on
    std::uint8_t utx_n_ K2_BSS_INIT(0);                     // its length, 0 = nothing outstanding
    UKind utx_kind_ K2_BSS_INIT(UKind::Main);
    std::uint8_t utx_id_ K2_BSS_INIT(0);
    std::uint8_t uretx_ K2_BSS_INIT(0);                     // retransmits of it so far
    std::uint8_t uhs_ K2_BSS_INIT(0);                       // handshakes of this session that only looked answered (our own echo)
    bool uwait_ K2_BSS_INIT(false);                         // the main message was ACKed: its answer is due at due_ms_
    bool usoft_ K2_BSS_INIT(false);                         // a Soft_Reset was already spent on this negotiation
    bool usrst_ K2_BSS_INIT(false);                         // the source's Soft_Reset was already answered with a new opening since the last Power_Ready
    UPend upend_ K2_BSS_INIT(UPend::None);
    bool uref_ K2_BSS_INIT(false);                          // a Refuse is owed to the source (unsupported request)
    bool usrc_valid_ K2_BSS_INIT(false), usrc_data_ K2_BSS_INIT(false);   // the last source message handled, to tell a retransmission from a new message
    std::uint8_t usrc_id_ K2_BSS_INIT(0), usrc_cmd_ K2_BSS_INIT(0);
    bool vheard_ K2_BSS_INIT(false);
    bool ubusy_retried_ K2_BSS_INIT(false);                 // this Request was already refused as busy once and sent again
    std::uint8_t uq_ K2_BSS_INIT(0), uq_last_ K2_BSS_INIT(0);   // UFCS questions: the one in the air and the one sent last, + 1
    std::uint8_t uasks_ K2_BSS_INIT(0);                     // how many questions this session was told to ask
    bool uleave_ K2_BSS_INIT(false);                        // stop(ask): the Exit follows the last question
    bool uq_muted_ K2_BSS_INIT(false);                      // a link reset followed a question: no more are sent this session
    bool uart_up_ K2_BSS_INIT(false);
    bool uopen_ K2_BSS_INIT(false);   // a stepped UFCS handshake is running (ufcs_open_step): an end of the session cancels it
    bool uecho_ K2_BSS_INIT(false), uheard_ K2_BSS_INIT(false);        // UFCS: our own last frame came back verbatim / a frame addressed to the sink arrived
    bool qc3_learned_ K2_BSS_INIT(false);
    bool qc3_down_seen_ K2_BSS_INIT(false);                 // a down batch of this session moved VBUS (the charger answers down pulses)
    bool reset_seen_ K2_BSS_INIT(false);
    Pre pre_ K2_BSS_INIT(Pre::Off);
    std::uint32_t due_ms_ K2_BSS_INIT(0), phase_ms_ K2_BSS_INIT(0), change_ms_ K2_BSS_INIT(0), band_ms_ K2_BSS_INIT(0), lost_ms_ K2_BSS_INIT(0);
    int target_mv_ K2_BSS_INIT(0), applied_mv_ = 5000, prev_mv_ = 5000, entry_mv_ K2_BSS_INIT(0), reached_mv_ K2_BSS_INIT(0), dm0_mv_ K2_BSS_INIT(0), qc3_pending_mv_ K2_BSS_INIT(0), qc3_seen_mv_ K2_BSS_INIT(0), qc3_step_mv_ K2_BSS_INIT(0), qc3_base_mv_ K2_BSS_INIT(0), qc3_cmd_n_ K2_BSS_INIT(0);
    std::size_t script_n_ K2_BSS_INIT(0), script_i_ K2_BSS_INIT(0);
    int afc_n_ K2_BSS_INIT(0);               // AFC exchanges of this session (the log's n)
    int utries_ K2_BSS_INIT(0);
    int scp_ma_ = accp::kScpInitMa;
    int sends_ K2_BSS_INIT(0), ok_sends_ K2_BSS_INIT(0), wake_i_ K2_BSS_INIT(0), keep_fail_ K2_BSS_INIT(0), adapter_mv_ K2_BSS_INIT(0), adapter_ma_ K2_BSS_INIT(0);
    int ufcs_ma_ K2_BSS_INIT(0);   // UFCS Request current, 0 = ufcs::kNoCableMa
    int keep_i_ K2_BSS_INIT(0), vooc_tries_ K2_BSS_INIT(0), vooc_frames_ K2_BSS_INIT(0);
    int scp_iset_ma_ K2_BSS_INIT(0);                                  // the current limit written last
    std::uint32_t hold_ms_ K2_BSS_INIT(0);                            // when the hold began
    std::uint32_t exit_ms_ K2_BSS_INIT(0);                            // when the ACCP timeout exit began (the log's "after")
    std::uint32_t join_base_ms_ K2_BSS_INIT(0);   // when the join's output came back to vSafe5V (0 = not there): the baseline before SCP / QC3
    std::uint32_t utx_ms_ K2_BSS_INIT(0);                   // when it went out (last time)
    std::uint32_t uq_ms_ K2_BSS_INIT(0);                    // when the last question went out
    std::uint32_t upend_ms_ K2_BSS_INIT(0);
    std::uint32_t uref_ms_ K2_BSS_INIT(0);
    std::size_t vi_ K2_BSS_INIT(0);                       // VIVO: next sequence frame
    int vreq_ K2_BSS_INIT(0);                               // VIVO: voltage in the last command-3 frame
    EnvT& env_;
    int rb_mv_ = 0;               // scp_clamped: the readback last seen and since when
    std::uint32_t rb_ms_ = 0;
    std::uint8_t uref_id_ K2_BSS_INIT(0), uref_type_ K2_BSS_INIT(0), uref_cmd_ K2_BSS_INIT(0), uref_reason_ K2_BSS_INIT(0);
    std::uint32_t ulast_rx_ K2_BSS_INIT(0);
    int qc3_down_mv_ K2_BSS_INIT(0);                        // QC3+: the step learnt from down batches (0 = none yet)
    int plus_coarse_mv_ K2_BSS_INIT(0);                     // QC3+: the smallest QC3-sized move seen this session (0 = 20 mV steps)
    int qc3_floor_mv_ K2_BSS_INIT(0), qc3_step_prev_ K2_BSS_INIT(0);   // the floor found (0 = none); the step before the last learn
    int qc3_nomove_ K2_BSS_INIT(0);                         // pulses commanded in a row without VBUS moving (QC3+ "no response")
    int qc3_dead_ K2_BSS_INIT(0);                           // settled up batches in a row that left VBUS in the 12 V band unmoved (a Class A top)
    std::uint32_t qc3_sent_ms_ K2_BSS_INIT(0);              // the last batch, or the last move out of the two rest values below
    int qc3_still_mv_ K2_BSS_INIT(0);                       // where VBUS sat at qc3_sent_ms_ (wander inside +-30 mV is no move)
    std::uint16_t qc3_prev_mv_ K2_BSS_INIT(0);              // the rest value before it
    std::uint8_t qc3_swing_ K2_BSS_INIT(0);                 // 1: back at the previous one; 2: and at the newest again (a swing)
    void qc3_rest_at(int mv) { qc3_still_mv_ = mv; qc3_prev_mv_ = static_cast<std::uint16_t>(mv); qc3_swing_ = 0; }
    // What VBUS is judged at: the middle of a swinging output, whatever phase this sample fell on.
    int qc3_level(int vbus) const { return qc3_swing_ == 2 ? (qc3_still_mv_ + qc3_prev_mv_) / 2 : vbus; }
    int scp_floor_mv_ K2_BSS_INIT(0), scp_still_mv_ K2_BSS_INIT(0);   // SCP: the output floor found (0 = none); where VBUS has sat since
    int scp_refused_mv_ K2_BSS_INIT(0), scp_rest_mv_ K2_BSS_INIT(0);   // where a down set was refused (0 = none); VBUS at the writes (< 0: it moved)
    std::uint32_t scp_still_ms_ K2_BSS_INIT(0);             // ... this time (0 = not above a down target)
    int scp_flat_mv_ K2_BSS_INIT(0); std::uint32_t scp_flat_ms_ K2_BSS_INIT(0);   // the same within kScpFlatMv (valid while scp_still_ms_ is)
    std::uint32_t pre_ms_ K2_BSS_INIT(0);                   // early_bias(): when it was asked for last
    std::uint32_t reset_ms_ K2_BSS_INIT(0);                 // when the last session released the lines (both at 0 V)
    bool unacked_handshake() const { return !acked_ && (proto_ == Proto::Afc || proto_ == Proto::Fcp || proto_ == Proto::Scp); }
    bool below_floor() const { return qc3_floor_mv_ && target_mv_ < qc3_floor_mv_ - qc::kBandAboveMv; }   // held at the QC3 floor
    void patch_scp_current();
    void fresh_start();
    void hold_poll(std::uint32_t now);
    void rx_shift(std::size_t n);
    void hsb_poll(std::uint32_t now);
    void afc_from_bias(bool open);
    void afc_poll(std::uint32_t now);
    void vooc_poll(std::uint32_t now);
    bool qc3_step_known() const;
    void qc3_send_pulses(qc::Mode m, int total, int cap, int vbus);
    bool qc3_poll(std::uint32_t now, int vbus, bool& rests_at_5v);
    void qc3_name_floor(int vbus);
    int qc3plus_down(int vbus, int total);
#if K2_LAB
    void qc35_poll(std::uint32_t now, int vbus);
#endif
    void plus_coarse(int mv);
    void vooc_wake();
    std::array<std::uint8_t, 4> keep_raw_ K2_BSS_ZERO;
    std::array<std::uint8_t, 8> scp_lim_ K2_BSS_ZERO;      // SCP limit registers 0x90..0x97 as read in this session
    std::array<std::uint8_t, 14> utx_ K2_BSS_ZERO;         // the message sent last that is still waiting for its ACK (kept for the retransmit; a Request is the longest, 14 bytes)
    ufcs::Pick upk_ K2_BSS_ZERO;                           // the Request (re)sent by the engine
    qc::Settle qc3_settle_;                      // is VBUS stable since the last batch?
#if K2_LAB
    qc35::Auth qc35_;
#endif
    std::array<std::uint8_t, ufcs::kFrameMax> ux_ K2_BSS_ZERO;          // UFCS receive accumulator
    Caps caps_ K2_BSS_ZERO;                                // what the adapter / source said about itself (see caps())
    std::array<Action, 24> script_ K2_BSS_ZERO;
};

}  // namespace k2::fc
