// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Active fast-charge trigger driver: binds the pure engine (fc_engine.hpp) to the hardware. It
// reads VBUS from the power monitor and D+/D- from the ADC, and drives the lines through k2::dpdm.
// Default state is passive idle; nothing is triggered until start() is called with a confirmation
// for any target above 5 V. stop() / any error returns the output to 5 V and the passive idle state.
#pragma once
#include <cstdint>

#include <span>

#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/fastcharge/fc_scan.hpp"
#include "k2/fastcharge/ufcs_probe.hpp"
#include "k2/fastcharge/ufcs_tune.hpp"

namespace k2::fctrig {

using fc::Fail;
using fc::Proto;
using fc::State;

// A PD contract or a load behind the K2 (k2::link) refuses with Fail::Inline; `allow_inline` is the
// explicit override and never stands in for `confirmed` (needed above 5 V). When the contract is the K2's own PD session and nothing
// else (fc::line_refusal) the request is accepted and leaves that session first (k2/fastcharge/pd_exit.hpp: Rd off until VBUS is dark, a
// PD-silent attach, the settle), then the handshake goes; status() reads Negotiating meanwhile, scan_running() true for a scan. A dark
// charger is woken the same way when the K2 is alone with it and presents nothing (fc::way); without VBUS the reason is Fail::NoVbus.
Fail start(Proto p, int target_mv, bool confirmed, bool allow_inline = false, int scp_ma = accp::kScpInitMa, int ufcs_ma = 0);
// scp_ma >= 0 retargets an SCP session with that current limit (the rows of one charger-test unit share the session).
Fail set_target(int target_mv, bool confirmed, int ufcs_ma = 0, int scp_ma = -1);
// SCP only, call after start() / set_target(): a detect or "no change" end then leaves the session held for the next row.
void keep(bool on);
// The charger test's FCP -> SCP hand-over: SCP on the live FCP session (fc::Engine::join_scp); Unsupported unless FCP is Active.
Fail join_scp(int target_mv, int scp_ma);
// The charger test's QC3 <-> QC3+ hand-over: the other pulse size on the live (or held) continuous-mode session (fc::Engine::join_qc3).
Fail join_qc3(Proto p, int target_mv);
#if K2_LAB
Fail probe_qc35();   // the lab's QC3.5 tier query (fc::Engine::probe_qc35)
#endif
// The charger test's early D+ bias (Engine::early_bias); biased(): the lines carry it, though the state reads Idle.
bool early_bias(bool begin);
bool biased();
void vooc_vendor(bool on);   // Engine::vooc_vendor
void stop(bool ufcs_ask = false);   // BACK / leaving the page / remote reset: discharge to 5 V, then passive idle. ufcs_ask: Engine::stop(true)
bool ufcs_more();                   // Engine::ufcs_more()
// The link guard as the engine sees it: k2::link::inline_now(), except that the source's unanswered caps on the PD exit's own PD-silent
// attach are no contract (link::silent_caps_only). A page that retargets a live session asks this, not link::inline_now().
link::Reason guard_reason();
// The PD exit runs (the Rd off, the PD-silent attach or the settle): the attach session changes under it, which is no source lost.
bool pd_exit_active();

// The guarded SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp, remote only) holds D+/D- or still watches VBUS come
// back to 5 V: start(), scan_start() and ufcs_probe_start() refuse with Busy, stop() ends it as well, poll() and
// service_ufcs() run it. The UI's and the remote's busy checks read it here.
bool svooc_running();
// A UFCS session is leaving (Exit_UFCS_Mode sent, its ACK awaited, 200 ms at most) or an FCP / SCP session is on its timeout exit
// (fc::kAccpExitMs of silence): the state is Idle already, but the UART or the ACCP lines are still held. Line users that wait for
// dpdm::reset_busy() wait for this too.
bool ufcs_exiting();
// A UFCS handshake is running (k2/fastcharge/ufcs_hs.hpp: the engine's open, stepped across main-loop passes): the flash writers and
// a slower clock wait for it, so the 4th signal's D- release stays on time.
bool ufcs_opening();

// Call every main-loop iteration: runs the engine and the dpdm reset hold; logs state changes
// as "[FC] ...".
void poll();

// The UFCS message exchange only (engine.service_ufcs()); called about once per ms from the LCD idle hook so a source's
// 10 ms ACK window holds through a redraw. Does nothing while no UFCS trigger runs.
void service_ufcs();

// The QC2 / QC3 / QC3+ handshake steps only (engine.service_hs()); same hook, same rate: a redraw delays a pulse by one hook round,
// not by the whole draw. No log, no abort (poll() judges a handshake that failed), nothing outside that handshake.
void service_hs();

// The engine is inside a window only the main loop serves (Engine::paint_critical): the page paints nothing then.
bool paint_critical();

// One-click auto-detect: FCP, SCP, AFC, QC2, QC3, VOOC and QC3+ in turn, never above 9 V, back to 5 V after
// each step. Needs `confirmed`; Busy while a trigger runs. stop() aborts it.
Fail scan_start(bool confirmed, bool allow_inline = false);
bool scan_running();
bool scan_done();
std::size_t scan_step();                         // index of the running step (0..kScanSteps-1)
Fail scan_fail();
std::span<const fc::ScanResult> scan_results();

// Raw ACCP bus access for the protocol lab (shell). Same physical exchange as the engine (3 tries by
// default); no state checks, the caller owns the safety rules. Leaves D+ 0.6 V, D- 0 V.
struct LabXfer {
    bool ok;               // the exchange completed (slave pings and a full RX frame); frame validity is the caller's
    std::uint8_t tries;
    std::uint32_t us;      // wall time of all tries
};
LabXfer lab_ping(int retries);
LabXfer lab_xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx, int retries);   // rx.size() <= 3
inline constexpr std::size_t kLabMaxFrame = 6;   // longest tx frame, CRC included (the SCP multi-byte set)

// UFCS tuner and probe (k2/fastcharge/ufcs_tune.hpp, k2/fastcharge/ufcs_probe.hpp). The tuner is RAM only and reset at boot;
// it shapes the engine's UFCS frames and the probe. The probe runs only the handshake and the opener
// exchange at 5 V, never raises the voltage and never sends a Request; it is polled by poll().
const ufcs::Tuner& ufcs_tuner();
enum class TuneSet : std::uint8_t { Ok, Range, Busy };   // Busy: a probe is running
TuneSet ufcs_set(ufcs::Field f, std::uint32_t v);
bool ufcs_tuner_reset();                                  // false while a probe runs
// Busy when a trigger, scan or the edge sniffer runs, Resetting while the previous probe's bus reset hold
// lasts, Inline / NotFiveVolts / NoMonitor from the probe's own guards.
ufcs::ProbeStart ufcs_probe_start();
bool ufcs_probe_running();
bool ufcs_probe_done();
void ufcs_probe_stop();
std::span<const std::uint8_t> ufcs_probe_blob();          // layout in ufcs_probe.hpp
const ufcs::ProbeResult& ufcs_probe_result();

struct Status {
    State state;
    Proto proto;
    Fail fail;          // the engine failure, or the reason the last start was refused while Idle
    int target_mv;
    int tries;          // VOOC family wake trains sent so far, else 0
    int vbus_mv;        // live INA VBUS in every state (the engine value only if the monitor is offline)
    int adapter_mv = 0; // SCP: the adapter's own voltage readback of this session (0 = not read yet, or not SCP)
    int ident = 0;      // VOOC family: the ident command the adapter clocked in a Detected session (0xA8 / 0xAC / 0xA6), else 0
    bool held = false;  // SCP: the row ended but the session is kept for the next one (state Failed, lines still driven)
    bool still = false; // Engine::qc3_still()
    int floor_mv = 0;   // QC3: the level the charger stopped at under down pulses (0 = none); the engine holds it, Active, for a lower target
    int plus_coarse_mv = 0;   // QC3+: the charger moved in QC3-sized steps this session (Engine::plus_coarse_mv), else 0
    int pending_mv = 0;   // Engine::qc3_pending_mv()
    bool heard = false;   // Engine::ufcs_heard()
};
Status status();
// What the engine's SCP / UFCS sessions read from the charger (fc::Caps): the planner of the charger test sizes later rows from it.
const fc::Caps& caps();

}  // namespace k2::fctrig
