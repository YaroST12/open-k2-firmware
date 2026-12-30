// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// USB-PD sink (trigger) engine, pure logic (no I/O, host-tested in tests/test_pd_sink.cpp).
// It builds the messages a sink sends (Request fixed / PPS / EPR AVS, EPR_Mode, chunk requests,
// keep-alives, Get_Source_Cap, hard reset) and runs the Request -> Accept -> PS_RDY state
// machine. The FUSB302 driver owns the wire: it feeds received frames and the VBUS reading in,
// stamps the MessageID and transmits whatever take_tx() returns.
//
// Safety rules enforced here, not left to the caller:
//  - a request above the voltage cap is refused (Err::OverCap), never clamped silently for a fixed PDO;
//    PPS / AVS voltages are clamped to min(PDO max, cap);
//  - a measured VBUS above the cap + 5 % (overcap_abort_mv), or above the target + 10 % once the contract settled, drops
//    the sink back to 5 V (Request for PDO 1); if that fails it sends a hard reset.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/pd/pd.hpp"
#include "k2/pd/pd_engine.hpp"
#include "k2/pd/pd_txok.hpp"
#include "k2/pd/apple_readout.hpp"
#include "k2/pd/vendor_auth.hpp"
#include "k2/pd/xiaomi_keys.hpp"
#include "k2/core/build_config.h"
#if K2_OPPO_PROBE
#include "k2/pd/oppo_probe.hpp"
#endif

namespace k2::pd {

inline constexpr std::uint32_t kVsafe5vMv = 5000;

// Control / data / extended message types a sink uses (USB PD 3.1 table 6.5, 6.6, 6.53).
inline constexpr std::uint8_t kCtlGoodCrc = 1, kCtlAccept = 3, kCtlReject = 4, kCtlPsRdy = 6,
                              kCtlGetSourceCap = 7, kCtlGetSinkCap = 8, kCtlDrSwap = 9, kCtlPrSwap = 10, kCtlWait = 12,
                              kCtlSoftReset = 13, kCtlNotSupported = 16, kCtlGetSourceCapExt = 17, kCtlGetStatus = 18, kCtlFrSwap = 19,
                              kCtlGetPpsStatus = 20, kCtlGetSinkCapExt = 22, kCtlGetSourceInfo = 23,
                              kCtlGetRevision = 24;
inline constexpr std::uint8_t kExtPpsStatusMsg = 0x0C;   // PPS_Status (pd_ext.hpp kExtPpsStatus)
// Role-swap requests a partner can send (control messages, no data objects; type 9 with objects is EPR_Request).
enum class SwapKind : std::uint8_t { Dr, Pr, Fr };
#if K2_OPPO_PROBE
// The sink's own DR_Swap (Sink::request_dr_swap): the answer the last one got. Pending = sent, its answer is outstanding (one AMS:
// nothing else of ours goes out meanwhile); Timeout = no answer within kDrSwapMs; TxFail = no GoodCRC.
enum class DrSwap : std::uint8_t { None, Pending, Accepted, Rejected, Wait, NotSupported, Timeout, TxFail };
// DR_Swap -> its answer: the K2's give-up time (the partner owes it within tSenderResponse), as kAcceptMs gives a Request's.
inline constexpr std::uint32_t kDrSwapMs = 200;
#endif   // K2_OPPO_PROBE
inline constexpr std::uint8_t kDataSourceCap = 1, kDataRequest = 2, kDataSinkCap = 4,
                              kDataEprRequest = 9, kDataEprMode = 10;  // kDataRevision: pd_ext.hpp
inline constexpr std::uint8_t kExtStatusMsg = 2, kExtSinkCapsExt = 15, kExtControl = 0x10;  // kExtEprSourceCaps: pd_engine.hpp
inline constexpr std::uint8_t kEprEnter = 1, kEprAck = 2, kEprSucceeded = 3, kEprFailed = 4, kEprExit = 5;
inline constexpr std::uint8_t kEprGetSourceCap = 1, kEprGetSinkCap = 2, kEprKeepAlive = 3;   // Extended_Control types (ECDB byte 0)
// EPR_Mode Enter, Data field (bits 23..16) = "EPR Sink Operational PDP" in watts (USB PD 3.2 table 6.28). The sink does not know the
// source's rated EPR PDP before it has entered (Source_Capabilities_Extended is optional and is not read first), and the K2 is a
// tester that takes whatever the source offers, so it states 140 W (28 V at 5 A), the 5 A step of the EPR range.
inline constexpr std::uint8_t kEprSinkPdpW = 140;
// Name of the Enter_Failed Data field (table 6.28), own short wording; "invalid reason" for values the spec does not define.
// The one decoder: Diag and the charger test's EPR skips (ct::epr_detail_name) both print it. Every name fits kEprFailNameCells
// (static_assert in diag.cpp), the charger-test Detail Reason row's font-12 field (runlay::kDetailSmallCells checks it).
inline constexpr int kEprFailNameCells = 21;
const char* epr_fail_name(std::uint8_t code);

// The monitor ceiling (`cap_mv`, per device: INA226 36 V, INA228/237 48 V) bounds what the K2 measures. A level is allowed when its
// nominal voltage is at or under the ceiling (36 V on a 36 V monitor runs; 48 V is skipped there and runs on a 48 V monitor). The
// source's tolerance above the nominal is not budgeted for what is REQUESTED; it is for the overvoltage abort, which sits 5 %
// above the ceiling on an INA226 (overcap_abort_mv, 37.8 V, under the chip's 40 V absolute maximum): a 36 V source that delivers
// 36.3 V is in tolerance, 37.9 V is a fault. On the 48 V units (INA228/237) the abort is 55 V: a 48 V EPR source may legally reach
// 1.05 x 48 + 0.5 = 50.9 V (vSrcNew + vSrcValid, pd::spec::over_spec_mv), so the abort sits well above the spec's own ceiling; a reading
// between the two is a finding the charger test and PD Spec report, not a fault. On the INA226 the 36 V level's 38.3 V spec ceiling
// is above the 37.8 V abort: the abort wins there. One helper for both
// guards, the runner's per-sample check and the sink's VBUS guard (Sink::on_vbus).
inline constexpr bool fits_monitor(std::uint32_t mv, std::uint32_t cap_mv) { return mv <= cap_mv; }
inline constexpr std::uint32_t kEprAbortMv = 55000;   // the 48 V units' hard abort (user decision 2026-12-17)
inline constexpr std::uint32_t overcap_abort_mv(std::uint32_t cap_mv) { return cap_mv > 36000 ? kEprAbortMv : cap_mv + cap_mv / 20; }
static_assert(overcap_abort_mv(36000) == 37800 && overcap_abort_mv(36000) < 40000, "the INA226 abort line stays under 40 V");
static_assert(overcap_abort_mv(48000) == 55000 && overcap_abort_mv(48000) > 48000 + 48000 / 20 + 500, "INA228/237: 55 V, over the 50.9 V spec ceiling");

// One message to transmit. `data` = the bytes after the header (data objects little endian; for
// an extended message the 2-byte extended header first). The driver fills the MessageID.
struct TxMsg {
    Sop sop = Sop::Sop;
    std::uint16_t header = 0;  // MessageID bits 11:9 are zero
    std::array<std::uint8_t, 28> data{};
    std::uint8_t len = 0;      // bytes in `data`, a multiple of 4 for non-extended messages
    bool hard_reset = false;   // send a hard reset ordered set instead of a message
    bool restart_id = false;   // set the driver's MessageID counter to 0 before stamping (after a Soft_Reset)
    // An inline interrogation question (pd_interrogate.hpp): the header already carries its MessageID and roles (the driver
    // neither stamps nor counts it), and the chip sends it once, without its automatic retries, with Auto-CRC off.
    bool inline_tx : 1 = false;
    bool to_caps : 1 = false;  // a Request that answers the source's list: due in 24 ms, not a pass later
    bool yields : 1 = false;   // a Soft_Reset only to get a list: not sent when one that got our GoodCRC comes first
    bool repeat : 1 = false;   // the sink sends its last Request / EPR_Mode again, unchanged: the MessageID of the failed try stays
};
inline constexpr std::uint32_t kSrCapsWaitMs = 400;   // our own Get_Source_Cap this long after a reset or a Request that should bring the caps
inline constexpr std::uint32_t kResetYieldMs = 50;    // the longest a Soft_Reset that yields is held back
// One data object after the header (a VDM header, an RMDO, or a short extended request behind its chunked ext header);
// `type` with kObjExt set is an extended message type. m.sop and the flags are the caller's.
inline constexpr std::uint8_t kObjExt = 0x80;
void set_object(TxMsg& m, std::uint8_t type, std::uint8_t rev, std::uint32_t word);

// Header of a sink-to-source message: port power role sink, data role UFP, MessageID 0.
// `rev` is the 2-bit wire value (1 = PD 2.0, 2 = PD 3.x).
constexpr std::uint16_t make_header(std::uint8_t type, std::uint8_t num_do, std::uint8_t rev, bool ext = false) {
    return std::uint16_t(type | (rev << 6) | (num_do << 12) | (ext ? 1u << 15 : 0u));
}
constexpr std::uint16_t with_msg_id(std::uint16_t header, std::uint8_t id) {
    return std::uint16_t((header & ~(7u << 9)) | ((id & 7u) << 9));
}

// Request data objects. `pos` is 1-based. Fixed: currents in 10 mA units (10 bits); PPS: voltage
// in 20 mV units (bits 20:9), operating current in 50 mA units (bits 6:0); AVS: voltage in 25 mV
// units rounded down to 100 mV, current as PPS. Bit 22 = EPR mode capable, bit 24 = no USB suspend.
std::uint32_t rdo_fixed(std::uint8_t pos, std::uint16_t op_ma, std::uint16_t max_ma, bool epr);
std::uint32_t rdo_battery(std::uint8_t pos, std::uint32_t op_mw, std::uint32_t max_mw, bool epr = false);
std::uint32_t rdo_pps(std::uint8_t pos, std::uint16_t mv, std::uint16_t ma, bool epr);
std::uint32_t rdo_avs(std::uint8_t pos, std::uint16_t mv, std::uint16_t ma, bool epr = true);

// No value may be added: the charger test's card stores 128 + Err below kDetailEprFail (136). The HID-cable loop 5 V lock
// (set_hv_lock) refuses with OverCap: it is a 5 V cap; the layers above name the lock from k2::loopguard.
// Append only: the numbers ride replies, and k2_remote.py carries the names in this order. The four after BadChoice are
// refusals of `pd attach` with a cable (core/port_cable.hpp): the sink engine never returns them, so no step's detail holds
// one (128 + Err there, under the EPR codes at 136).
enum class Err : std::uint8_t { Ok, NoCaps, BadPos, OverCap, BadVoltage, Inline, Busy, BadChoice, SpoofArmed, ThroughCable, SelfPowered, PinnedRd };
const char* err_name(Err e);

// Why a Busy refusal (Err::Busy) was given: it rides PD_REQUEST's reply as an optional second payload byte, so the
// err enum stays as it is. Append only: k2_remote.py, k2proto.js and k2.html carry the names in this order.
enum class BusyWhy : std::uint8_t { None, Test, Legacy, Identify, Probe, Prepare, Negotiating, Guard };
const char* busy_why_name(BusyWhy w);

struct Choice {
    std::uint8_t pos = 0;      // 1-based PDO position; 0 = only enter EPR mode and read the list
    std::uint16_t mv = 0;      // PPS / AVS target (0 = the PDO maximum below the cap)
    std::uint16_t ma = 0;      // operating current (0 = the PDO maximum)
    bool hunt = false;         // ma is an OEM-mode probe: send it as asked, above the advertised
                               // PDO/APDO limit (the RDO field width still masks it); pass is the
                               // source's Accept + PS_RDY at the target voltage, not the granted amps
    bool mismatch = false;     // PD Stress probe: set the RDO's Capability Mismatch bit although the request is fully served
};

struct Plan {
    Err err = Err::NoCaps;
    std::uint32_t rdo = 0;
    std::uint8_t pos = 0;
    std::uint32_t pdo = 0;     // the PDO the RDO refers to (EPR_Request carries a copy)
    std::uint16_t mv = 0, ma = 0;  // effective values after clamping
    PdoType type = PdoType::Unknown;
    bool needs_epr = false;    // position >= 8 (EPR PDO)
};

// Validate `c` against `caps` and build the RDO. `cap_mv` = highest voltage allowed (0 or below
// 5 V is treated as 5 V). `epr_mode` selects the EPR flag in the RDO.
Plan plan_request(const SourceCaps& caps, Choice c, std::uint32_t cap_mv, bool epr_mode);

// The held level (mv, type, ma) looked up in a re-announced list by voltage (fixed) or range (programmable),
// NEVER by position (review 2026-11-09: a re-announce that moved the held PDO must not change what the sink holds -
// a source re-announcing 5/9/20 V while the K2 holds 15 V at PDO 3 must not be asked 20 V). Returns pos 0 when the
// list no longer offers the level: the caller then asks PDO 1 (5 V) and reports the hold lost.
Choice lookup_held(const SourceCaps& caps, std::uint16_t mv, std::uint16_t ma, PdoType type);

// The offer `raw` was asked and the source listed again: the position where it stands now, else the first offer of its kind (raw bits
// 31:28) with the voltage c.mv and enough current (c.ma, 0 = the asked offer's maximum); 0 = none.
[[gnu::cold]] std::uint8_t same_offer(const SourceCaps& caps, const Choice& c, std::uint32_t raw);

// Above what the 5 V lock allows: a fixed (battery, variable) level above vSafe5V's 5 V, a programmable (PPS / AVS) one above
// vSafe5V's 5.5 V maximum.
constexpr bool above_hv_lock(const Plan& p) {
    return (p.type == PdoType::Pps || p.type == PdoType::Avs) ? p.mv > 5500 : p.mv > kVsafe5vMv;
}

// Voltage cap from the power monitor: the lower of the two limits; 5 V when either is unknown (0).
std::uint32_t request_cap_mv(std::int32_t max_request_mv, std::int32_t max_vbus_mv);

// The Chunk Request for the next chunk of the chunked extended message `header` / `payload` (its own type); false when that was the
// last chunk, a chunk request itself, or not chunked. The sink and the Identify sequencer ask the rest of a long answer with it.
bool next_chunk_request(std::uint16_t header, std::span<const std::uint8_t> payload, std::uint8_t rev, TxMsg& m);

enum class SinkCapExtMode : std::uint8_t { Silent, Skedb, NotSupported };

// The K2's Sink_Capabilities_Extended data block (SKEDB, USB PD 3.2 table 6.61, 24 bytes): VID/PID of the HID logger,
// no XID, FW/HW 1, SKEDB version 1, Sink Modes 0x23 = AVS | VBUS powered | PPS charging, SPR PDP min/op/max 1/15/33 W
// (the 5 V 100 mA mode, a typical load, 11 V * 3 A of the PPS word), EPR PDPs 0 (not EPR capable).
std::array<std::uint8_t, 24> make_skedb();

enum class SinkState : std::uint8_t { Idle, EprEntering, EprWaitCaps, Requesting, Transition, Ready, Aborting, Failed };
enum class SinkResult : std::uint8_t {
    None, Ok, Rejected, WaitExhausted, Timeout, TxFailed, HardReset, SoftReset, Aborted, OverCap, EprFailed, BadChoice,
    NotOffered   // `pd attach`: the source does not offer the level asked (attach_pick.hpp)
};
const char* state_name(SinkState s);
const char* result_name(SinkResult r);

// Request -> Accept: the K2's own give-up time, not a spec figure. The source owes the Accept within tSenderResponse, 27-50 ms in
// R3.2 (pd_spec_timing.hpp); this is that plus the 20 ms poll and a wide margin for a slow source, so a late Accept is still
// taken and only the PD Stress scorer judges it against the spec limit. The value is unchanged.
inline constexpr std::uint32_t kAcceptMs = 300;
inline constexpr std::uint32_t kPsRdyMs = 1500;       // Accept -> PS_RDY (spec tPSTransition max 1020 ms in EPR, table 7.1.8)
inline constexpr std::uint32_t kPsRdyDownMs = 4000;   // Accept -> PS_RDY when the voltage steps down: a no-load source drains ~2 V/s
inline constexpr std::uint32_t kWaitRetryMs = 100;    // after Wait (spec tSinkRequest)
inline constexpr std::uint8_t kMaxWaitRetries = 3;
inline constexpr std::uint32_t kPpsKeepAliveMs = 5000;  // spec: re-request at least every 10 s
inline constexpr std::uint32_t kEprKeepAliveMs = 400;   // spec tSinkEPRKeepAlive 250..500 ms
// PD Spec Check: one keep-alive kind held back so the source's own timeout can be timed (Sink::silence_keepalive). It lapses by itself
// after this long (longer than the check waits for the PPS timeout, tPPSTimeout max 15 s + 5 s), so a lost owner cannot leave it on.
enum class KaSilence : std::uint8_t { Off, Pps, Epr };
inline constexpr std::uint32_t kKaSilenceMaxMs = 25000;
inline constexpr std::uint32_t kEprEnterMs = 800;       // EPR_Mode Enter -> Succeeded (spec tEnterEPR 500 ms)
inline constexpr std::uint32_t kEprCapsMs = 1500;       // Succeeded -> all EPR caps chunks
inline constexpr std::uint32_t kSettleMs = 1500;        // after PS_RDY before the VBUS check applies
// Descent window: after a large step-down the unloaded source's bulk caps discharge slowly, so VBUS can
// still be above target + 10 % when kSettleMs ends. While the samples keep falling (>= 50 mV progress
// every kStallMs) the guard waits, for at most kDescentMs more; a rise > 150 mV or a stall aborts.
// For a programmable (PPS/AVS) step-down the window grows with the step: kDescentPerVoltMs per volt dropped, capped at
// kDescentMaxMs (an unloaded 20 V -> 5 V PPS step drains at ~2 V/s and needs ~7 s). kSettleMs + kDescentMaxMs stays under the
// runner's 12 s row timeout. 2000 ms per volt = a fall of 0.5 V/s (the slowest measured, Baseus 35 W). See descent_window_ms().
inline constexpr std::uint32_t kDescentMs = 3000;
inline constexpr std::uint32_t kDescentPerVoltMs = 2000;
inline constexpr std::uint32_t kDescentMaxMs = 10000;
// The descent window for a step-down of `drop_mv` (0 or negative: the base window).
constexpr std::uint32_t descent_window_ms(std::int32_t drop_mv, bool programmable) {
    if (!programmable || drop_mv <= 0) return kDescentMs;
    const std::uint32_t scaled = std::uint32_t(drop_mv) * kDescentPerVoltMs / 1000;
    return scaled < kDescentMs ? kDescentMs : scaled > kDescentMaxMs ? kDescentMaxMs : scaled;
}
inline constexpr std::uint32_t kStallMs = 600;
inline constexpr std::int32_t kFallStepMv = 50, kRiseMv = 150;
// An unloaded programmable source cannot pull its output down by itself: the Baseus 35 W stops at 3.73 V after
// a PPS 3.3 V request (measured, 5.12 V start, 0.57 V/s fall, flat afterwards). For PPS and AVS the VBUS
// guard and the charger test therefore accept target + max(10 %, kUnloadedFloorMv).
inline constexpr std::int32_t kUnloadedFloorMv = 600;
constexpr std::int32_t programmable_ceiling_mv(std::int32_t target_mv) {
    return target_mv + (target_mv / 10 > kUnloadedFloorMv ? target_mv / 10 : kUnloadedFloorMv);
}
// Pattern no-psrdy-on-downstep: an unloaded programmable source that Accepts a lower voltage and never sends PS_RDY has made the step
// when VBUS sits STEADY in [target - margin, programmable_ceiling_mv(target)] for kDownSettleMs (the same margin below the target as
// above it). One sample is not a step: a glitch, an output that went dark and a fall through the band do not count; a sample that
// moves more than kRiseMv from the band's first one restarts the dwell.
inline constexpr std::uint32_t kDownSettleMs = 300;
constexpr std::int32_t programmable_floor_mv(std::int32_t target_mv) {
    return target_mv - (target_mv / 10 > kUnloadedFloorMv ? target_mv / 10 : kUnloadedFloorMv);
}
inline constexpr std::uint8_t kMaxTxRetries = 2;

// Release verification (pattern budget-reannounce-mid-run): the PS_RDY of a 5 V release is not proof that VBUS came down (an
// Anker splitter kept 15 V under a "5 V" contract, hardware 2026-11-09). With a live VBUS feed the sink waits kSettleMs after that
// PS_RDY (longer while the samples keep falling, kDescentMs at most, same rule as the hold guard) for VBUS <= vSafe5V max; then it
// asks for PDO 1 again, at most kVerifyRetries times, then a Hard Reset (never on the wire for a self-powered K2: the state is
// Failed and the charger test reports the port as unsafe). A sample older than kVerifyFreshMs is no feed: nothing is verified.
inline constexpr std::uint8_t kVerifyRetries = 2;
inline constexpr std::uint32_t kVerifyFreshMs = 1000;

// Xiaomi chain guard (hardware 2026-11-06, CUKTECH 120 W C1): a sink-initiated Request in the middle of the 0x2717 VDM
// exchange makes the charger drop the chain (no 0x27170208, no Get_Source_Cap, no 6 A caps for the session). While the
// chain runs the sink holds back its own Requests / EPR entry / Get_Source_Cap; answers to the source's messages go out.
// The chain is over when no 0x2717 exchange happened for this long. The CUKTECH C1 chain pauses up to ~336 ms between two of
// its own steps (hardware 2026-11-06, Black Box: RX 0x2717 335.9 ms after our TX), so 300 ms let a Request
// slip into the gap; 600 ms covers it with margin and kXiaomiChainBoundMs still caps a stalled chain.
inline constexpr std::uint32_t kXiaomiChainQuietMs = 600;
inline constexpr std::uint32_t kXiaomiChainBoundMs = 2500;   // absolute bound from the SVID 0x2717 listing: a stalled chain never holds longer
inline constexpr std::uint32_t kAlertGapMs = 1000;        // at most one Get_Status for Alerts per this
inline constexpr std::uint32_t kStatusAnswerMs = 100;     // the window a refusal of that Get_Status is counted in
inline constexpr std::uint32_t kChainSettleMs = 200;         // Sink::chain_settled(): quiet after the PS_RDY on the list behind the chain
inline constexpr std::uint32_t kXiaomiCapsWaitMs = 1000;     // after the auth finish (0x27170208 payload 1, else 0x2717020A): wait this long for the re-announced caps

// EPR_Get_Source_Cap asked in SPR mode (the list is informational; no EPR entry): None = not asked this attach,
// Pending = waiting for the answer, Got = the whole list is in the bound info caps, Refused = Not_Supported / Reject
// (a source that cannot be an EPR source), Timeout = no answer.
enum class EprInfo : std::uint8_t { None, Pending, Got, Refused, Timeout };
inline constexpr std::uint32_t kEprInfoMs = 1500;   // EPR_Get_Source_Cap -> the whole list (or a refusal)
// request_source_caps(): how long the sink counts a Source_Capabilities as the answer to its Get_Source_Cap. A source answers within
// tSenderResponse (27-50 ms in R3.2); the Connection page's Refresh gives up at 150 ms (k2/core/rescan_bridge.hpp), this is a little more.
inline constexpr std::uint32_t kGetCapAnswerMs = 200;
// request_pps_status(): the last Get_PPS_Status. Pending = waiting, Got = a PPS_Status came, NotSupported = the source refused it,
// Timeout = nothing within kPpsStatusAnswerMs (tReceiverResponse is 15 ms; this only bounds the wait, the PD Spec Check times the answer
// from the edge stamps).
enum class PpsAsk : std::uint8_t { None, Pending, Got, NotSupported, Timeout };
inline constexpr std::uint32_t kPpsStatusAnswerMs = 200;
// The last Get_PPS_Status (Sink::pps_answer, kept out of SinkStatus: callers copy that one onto the stack): its state, a count of the
// asks that ended (wraps), the raw PPSSDB fields of a Got answer (Output Voltage in 20 mV, 0xFFFF = not supported; Output Current in
// 50 mA, 0xFF = not supported; Real Time Flags), the ask's TX_START and the answer's RX edge (us, bit 0 set when real; 0 = unknown).
struct PpsAnswer {
    PpsAsk ask = PpsAsk::None;
    std::uint8_t seq = 0;
    std::uint16_t mv_raw = 0xFFFF;
    std::uint32_t ask_us = 0, rx_us = 0;
    std::uint8_t ma_raw = 0xFF, flags = 0;
};

struct SinkStatus {
    SinkState state = SinkState::Idle;
    EprInfo epr_info = EprInfo::None;
    SinkResult result = SinkResult::None;
    bool held = false;        // a trigger is active (keep-alive running)
    // The hold is the driver's own PDO 1 answer (Sink::answer_5v: the run-start Request, acked caps, the re-request after a Hard
    // Reset), not a level somebody asked for. `held` stays set for those too: the sink answers a re-announce in Requesting /
    // Transition only while held (else tSenderResponse expires into a Hard Reset), so the mark lives beside it. Any trigger()
    // clears it; meaningful only while held. Readers that ask "does a user own this contract" use pd::user_hold().
    bool auto_hold = false;
    // A release's PS_RDY is in: the sink is checking that VBUS really came down to vSafe5V (and re-asks, then Hard Resets, when it
    // does not). The charger test keeps its release window open while this is set. Never set without a live VBUS feed.
    bool verifying = false;
    bool epr_mode = false;
    bool epr_left = false;    // the K2 itself left EPR mode last (its EPR_Mode Exit was sent), and no reset or new entry since
    std::uint8_t pos = 0;     // contract position when Ready
    std::uint16_t mv = 0, ma = 0;
    // Timing of the last Request's answers, the sink's `now` stamps (0 = did not happen since the Accept): the source's Accept, and
    // its PS_RDY message. A contract taken as ready without any PS_RDY (pattern no-psrdy-on-downstep: VBUS settled at the target) sets
    // ps_rdy_inferred and leaves ps_rdy_at 0. A new Accept clears both. An Accept our RX lost has no time: accept_at 0 beside a ps_rdy_at. The charger test flags a PS_RDY outside the spec's window or
    // with VBUS outside the band from these (Evidence::timing); nothing here changes a verdict.
    std::uint32_t accept_at = 0, ps_rdy_at = 0;
    bool ps_rdy_inferred = false;
    // The PS_RDY of the last release's 5 V Request (a stamp like the two above, 0 = none since boot). Those two stay with the last level
    // somebody asked for: the charger journal ages a contract by them and the charger test times a row's own exchange.
    std::uint32_t back_at = 0;
    // The same events in microseconds (systick::micros(), wraps ~71 min; 0 = not known, a real stamp is stored with bit 0 set): the
    // last Request's TX_START (req_us), the Accept's and PS_RDY's RX interrupt edges (accept_us, ps_rdy_us; see pd_rxstamp.hpp). A
    // new Request clears the two answers. Diagnostics and scoring only, no decision reads them.
    std::uint32_t req_us = 0, accept_us = 0, ps_rdy_us = 0;
    std::uint32_t sr_tx_us = 0, sr_accept_us = 0;   // Soft_Reset TX_START and its Accept RX edge (us, 0 = none)
    // What the source did to us, saturating counts since boot (the PD Stress run takes differences): Wait / Reject / Soft_Reset received
    // (a Wait or Reject counts whatever the state), and Source_Capabilities inside a contract that our own Get_Source_Cap / Soft_Reset
    // did not ask for.
    std::uint16_t waits_rx = 0, rejects_rx = 0, soft_resets_rx = 0, caps_unsolicited = 0;
    std::uint16_t sce_refusals = 0;      // Not_Supported answers to our Get_Source_Cap_Extended (the PD Spec Check stops asking at the first)
    std::uint32_t hard_resets = 0;       // Hard Resets the K2 SENT (do_hard_reset on the wire): the K2-must-not-send checks and the UI read this
    std::uint32_t source_hard_resets = 0;  // Hard Resets the SOURCE sent (on_hard_reset_rx); the charger test counts both as "the link was reset"
    std::uint8_t epr_fail = 0;  // Data field of the last EPR_Mode Enter_Failed (epr_fail_name); 0 after a new Enter
    // When the sink last restarted its EPR keep-alive schedule (an EPR_KeepAlive queued, or a PS_RDY / EPR list read in EPR mode):
    // the origin the source's tSourceEPRKeepAlive is timed from (the PD Spec Check). 0 = none since boot.
    std::uint32_t epr_ka_at = 0;
    bool xiaomi_svid = false;    // the source listed SVID 0x2717 this session (the auth chain is expected, ~0.7 s after the contract)
    bool xiaomi_authed = false;  // the SVID 0x2717 auth chain completed this session
    bool oppo_svid = false;      // the source listed SVID 0x22D9 (OPPO) in its Discover SVIDs ACK this session: a note only, no VDM is sent
    bool qc_svid = false;        // the source listed SVID 0x05C6 (Qualcomm) in its Discover SVIDs ACK this session
};

// A hold somebody asked for (a trigger, `pd attach`, a run's step): held, and not the driver's own PDO 1 answer.
constexpr bool user_hold(const SinkStatus& s) { return s.held && !s.auto_hold; }
// A settled 5 V PDO 1 contract outside EPR mode: what the K2 may drop without taking power from anything it set up.
constexpr bool plain_5v(const SinkStatus& s) { return s.state == SinkState::Ready && s.pos == 1 && s.mv <= kVsafe5vMv && !s.epr_mode; }
// The driver's own PDO 1 answer, settled at vSafe5V: the K2's own contract, take-over-able by a run or a spoof like the
// self-hold and pd::reread_own_hold (hardware 2026-11-11: after a twin run `run start: request PDO 1` left held=True).
constexpr bool auto_own_hold(const SinkStatus& s) { return s.held && s.auto_hold && plain_5v(s); }
// A finished charger-test run's own 5 V contract, left on the link for the linger after its Rd went (`run_left`: the driver's
// mark, set at the run's end, cleared by the next run's Rd, a user Request or a detach). The next START takes it over like the self-hold (hardware 2026-11-27).
constexpr bool run_left_hold(const SinkStatus& s, bool run_left) {
    return run_left && !user_hold(s) && plain_5v(s);
}

// The list the chain replaced is the one the source sent another for within this long of the chain's last command (hardware
// 2026-12-23, a chain that ends at step 8 without authenticating: the source lists again by itself 0.5 s later). A later change is
// the source's own, a throttle.
inline constexpr std::uint32_t kXiaomiRelistMs = 2000;

// What the sink saw of the Xiaomi (SVID 0x2717) chain and what its last Request met, kept for the charger test's "hunt evidence"
// (docs/features/CHARGER_TEST_FLOW.md): a refused 6 A request is explained from it, not guessed. Times are the sink's `now` stamps; 0 =
// did not happen. The Request half records EVERY Request that went on the wire (not only a Xiaomi source's); the chain half stays
// empty on a source that never listed the SVID. Cleared on a Hard Reset and a detach, with the rest of the Xiaomi state.
enum class ReqAnswer : std::uint8_t { None, Accept, Reject, Wait };
struct XiaomiTrace {
    std::uint32_t authed_at = 0;      // 0x27170208 seen (the auth chain finished)
    std::uint32_t reannounce_at = 0;  // the first Source_Capabilities after authed_at
    std::uint32_t req_at = 0;         // when the last Request was queued (not when a held one was asked for)
    std::uint32_t answer_at = 0;      // when that Request was answered (Accept / Reject / Wait)
    std::uint32_t req_pdo = 0;        // the PDO word the last Request referred to (the list in force at the time)
    std::uint32_t req_rdo = 0;        // the last Request word as sent
    std::uint16_t req_mv = 0, req_ma = 0;   // its effective voltage and operating current (a hunt keeps the asked mA)
    std::uint8_t last_step = 0;       // the last 0x2717020x REQ the source sent (1..8, 0x0A); 0 = none
    std::uint8_t req_pos = 0;         // object position of the last Request
    std::uint8_t req_caps = 0;        // PDOs in the list in force when it was sent
    std::uint8_t req_n = 0;           // Requests sent since the clear (wraps): "a new one went out" is a change of this number
    PdoType req_type = PdoType::Unknown;
    ReqAnswer answer = ReqAnswer::None;   // the source's answer to the last Request
    bool opener_sent = false;         // our 0x27170101 opener went out
    bool authed = false;              // mirrors authed_at != 0 (a stamp of 0 is a valid time)
    bool reannounced = false;         // a Source_Capabilities arrived after the auth
    bool req_in_chain = false;        // the last Request left while the chain guard said the chain was running
    bool req_held = false;            // a Request is waiting behind the chain guard (never sent yet)
    // The SPR list in force when the chain finished (the source's offer before its re-announce), zero-padded: the charger test's
    // Xiaomi unit diffs the re-announced list against it (k2/chargertest/mi_unlock.hpp). n_pre = 0: no list was bound then.
    std::array<std::uint32_t, 7> pre{};
    std::uint8_t n_pre = 0;
    std::uint8_t finish = 0;          // the step that finished the chain: 8 (0x27170208 payload 1) or 0x0A (0x2717020A); 0 = not
    // What the K2's own chain did to the source's offer, whatever the chain's outcome (the held list and the device twin read it;
    // `pre` above is only set by a chain that authenticates). `opened`: the SPR list in force at the first chain command the K2
    // answered; `relisted`: the source then sent another one (kXiaomiRelistMs); `own_at`: that chain's last command.
    std::array<std::uint32_t, 7> opened{};
    std::uint32_t own_at = 0;
    std::uint8_t n_opened = 0;
    bool relisted = false;
    // The list the chain replaced; empty when it replaced none.
    std::span<const std::uint32_t> replaced() const {
        return relisted ? std::span(opened).first(n_opened < opened.size() ? n_opened : opened.size()) : std::span<const std::uint32_t>{};
    }
};

class Sink {
public:
    // The source capabilities the requests are validated against (the engine's `caps`).
    void bind(const SourceCaps* caps) { caps_ = caps; }
    // Where an informational EPR_Source_Capabilities list is decoded (the engine's `epr_info`): never the live `caps`.
    void bind_epr_info(const SourceCaps* info) { info_ = info; }
    // SPR mode, Ready, PDO 1 carries "EPR Mode Capable": ask EPR_Get_Source_Cap (once per attach). The answer is informational
    // (USB PD R3.2 6.5.17.1): the sink never answers it with an EPR_Request. Ok = queued; BadChoice = PDO 1 has no EPR bit;
    // Busy = not Ready, in EPR mode, already asked, or the line is occupied; NoCaps = nothing bound. `force` skips the EPR-bit
    // gate (the remote debug ask, to record how a charger without the bit answers).
    Err request_epr_info(std::uint32_t now, bool force = false);
    // The Connection page's Refresh on a live contract: ask the source for its capabilities (Get_Source_Cap) and refresh the list
    // without touching CC. The only sender of this message besides the post-Soft_Reset and Xiaomi paths, and like them it goes through
    // the sink's one gate: Ok = queued (the answer refreshes the engine's caps and is answered with a Request, the same RDO when the list is
    // unchanged: a source that sent Source_Capabilities Hard Resets when none comes);
    // Busy = not Ready, in EPR mode (an unsolicited Source_Capabilities there is a hard reset), or a Request / message / release /
    // Xiaomi chain is outstanding, or the last ask is still inside kGetCapAnswerMs; NoCaps = nothing bound.
    Err request_source_caps(std::uint32_t now);
    // A Get_PPS_Status (control message 20) in a PPS contract, under the same one-negotiation-at-a-time gates as request_source_caps.
    // The answer lands in pps_answer(); a refusal or a silence never resets anything.
    Err request_pps_status(std::uint32_t now);
    // A Get_Revision (the PD Spec Check's PDO order rule needs the source's revision) under the same gates; PD 3 only (BadChoice on a
    // PD 2.0 list). Nothing waits for the answer here: the passive decoder keeps the RMDO (fusb302::source_revision()), and a
    // Not_Supported from a PD 3.0 source changes nothing.
    Err request_revision(std::uint32_t now);
    // A Get_Source_Cap_Extended (the PD Spec Check's caps power rules need the SCEDB's PDP) under the same gates; PD 3 only (BadChoice
    // on a PD 2.0 list). The engine keeps the answer (fusb302::ext().caps_ext); the sink sends nothing back, and a refusal or a silence
    // changes nothing (the message is not a critical one: a failed TX is not retried and never a Soft Reset).
    Err request_source_cap_ext(std::uint32_t now);
    // Lab-only Apple charger readout (SVID 0x05AC), off by default: while unarmed the Discover SVIDs ACK stays exactly
    // [0x2717]. Arming adds 0x05AC to our SVIDs ACK and triggers a re-request of the current contract (request_source_caps),
    // never a different voltage; the source then runs its 0x05AC discovery. Refused like the other lab ops: inline,
    // without a contract, when the source is not our partner, or while busy (see apple_read_refusal). Ok = armed.
    Err arm_apple_read(std::uint32_t now);
    const AppleInfo& apple_info() const { return ap_.info(); }
    bool apple_armed() const { return ap_.armed(); }
#if K2_OPPO_PROBE   // the OPPO lab probe: the sink-initiated DR_Swap, the data role and the probe itself (off by default)
    // Sink-initiated DR_Swap (lab: the OPPO probe asks for the host role the way a OnePlus phone does). Ok = queued; the answer lands
    // in dr_swap(): Accept flips the data role (dfp()), Reject / Wait / Not_Supported / silence leave it. BadChoice = already in that
    // role; Busy = not Ready at a contract, in EPR mode, or another message or answer of ours is outstanding; NoCaps = no contract;
    // Inline = the sink does not answer SOP (another sink behind the K2).
    Err request_dr_swap(bool to_dfp, std::uint32_t now);
    DrSwap dr_swap() const { return swap_; }
    // The data role: true = DFP (host). Every SOP message the sink sends carries it (header bit 5); the driver puts it into the chip's
    // GoodCRC (SWITCHES1). UFP again after a Hard Reset either way and a detach; a Soft_Reset keeps it (USB PD: no role change).
    bool dfp() const { return dfp_; }
    // The OPPO (SVID 0x22D9) lab probe (k2/pd/oppo_probe.hpp), on a Ready contract at 5 V only. Ok = started; NoCaps = no Ready
    // contract; BadVoltage = the contract is above 5 V or in EPR mode; Busy = a probe or the Apple readout runs, or a DR_Swap is
    // outstanding; Inline = the sink does not answer SOP. A Hard Reset, a detach or a Soft_Reset ends it (End names which).
    Err oppo_start(const oppo::Config& c, std::uint32_t now);
    void oppo_stop(std::uint32_t now);
    bool oppo_running() const { return op_.running(); }
    const oppo::Result& oppo_result() const { return op_.result(); }
#endif   // K2_OPPO_PROBE
    void set_cap_mv(std::uint32_t mv) { cap_mv_ = mv < kVsafe5vMv ? kVsafe5vMv : mv; }
    std::uint32_t cap_mv() const { return cap_mv_; }
    // HID-cable loop 5 V lock (k2/core/loop_guard.hpp). While on, every plan above 5 V (above_hv_lock) and every EPR entry is
    // refused with Err::OverCap (trigger, answer_5v, the EPR list's follow-up, a re-announce's held level, which falls back to
    // PDO 1). The rising edge also releases a contract or a Request in flight above 5 V and drops an EPR entry under way. Not
    // the voltage cap: the cap's over-voltage abort (cap + 5 %) and the PPS clamp keep their own meaning.
    void set_hv_lock(bool on, std::uint32_t now);
    bool hv_lock() const { return hv_lock_; }

    // Start a trigger. Err::Ok = queued; anything else = nothing was sent.
    Err trigger(Choice c, std::uint32_t now);
    // trigger() for a Request that answers a Source_Capabilities just received: it is part of the source's own sequence, so it waits
    // for nothing, not for SinkTxOK either.
    Err answer_caps(Choice c, std::uint32_t now);
    // answer_caps() for the driver's own 5 V (PDO 1): the same Request, with SinkStatus::auto_hold set when accepted.
    Err answer_5v(std::uint16_t ma, std::uint32_t now);   // PDO 1 at ma (0 = what it offers)
    // Back to 5 V: Request for PDO 1 (EPR_Request in EPR mode); hard reset when impossible.
    void release(std::uint32_t now);
    void hard_reset(std::uint32_t now);  // user asked: send a hard reset and drop everything (always, whatever the next call says)
    // A self-powered K2 (VBUS comes from the source it negotiates with): the sink's own timeouts, aborts and over-cap guards
    // end the attempt without a Hard Reset on the wire. The sink state and result are the same as with one (Failed, Timeout).
    void set_never_hard_reset(bool on) { never_hard_reset_ = on; }
    bool never_hard_reset() const { return never_hard_reset_; }
    // Somebody else owns VBUS for now (the SuperVOOC trigger: the charger raises VBUS on its own, outside PD, while the K2 keeps its
    // own 5 V contract silent). While set the sink originates nothing because VBUS left the contract: no held-contract rise/limit
    // abort, no over-cap abort (the owner has its own, tighter ceiling), no release verification, no keep-alive. Messages from the
    // source are still answered. Clearing resets the descent/verify tracking and restarts the settle window, so a VBUS still
    // coming back to the contract is not judged against stale samples. Not cleared by detach(): the owner clears it.
    void set_vbus_external(bool on, std::uint32_t now);
    bool vbus_external() const { return vbus_external_; }
    // PD Spec Check: hold back one keep-alive kind (the PPS / AVS re-request, or the EPR_KeepAlive); Off ends it. The other kind goes
    // on (an EPR contract at PPS keeps its EPR_KeepAlive). Bounded: it lapses at kKaSilenceMaxMs, and a Hard Reset either way, a
    // detach, a Soft_Reset or a new trigger() end it.
    void silence_keepalive(KaSilence k, std::uint32_t now) {
        ka_silence_ = k;
        ka_silence_until_ = now + kKaSilenceMaxMs;
    }
    KaSilence keepalive_silence() const { return ka_silence_; }

    void on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, std::uint32_t now);
    void on_tx_result(bool ok, std::uint32_t now);  // GoodCRC seen (true) or retries exhausted (false)
    void on_hard_reset_rx(std::uint32_t now);       // the source sent a hard reset
    void detach();                                  // the source went away: forget everything, send nothing
    // Drop the contract with a Soft_Reset instead of a detach (a self-powered K2 must keep VBUS up). The message restarts
    // our MessageID, the sink goes Idle with no held request, and the source answers with Accept and fresh
    // Source_Capabilities, which the driver requests PDO 1 from. A source that stays silent is asked with one
    // Get_Source_Cap after 400 ms. Never a Hard Reset: a missing GoodCRC or answer just leaves the sink Idle.
    // `yields`: any list will do. reset_waits() is true while it is unsent, for kResetYieldMs at most: the driver may hold it back for a
    // list on its way; one that got our GoodCRC takes its place (list_acked()), for the source then waits for a Request.
    void soft_reset(std::uint32_t now, bool yields = false);
    bool reset_waits(std::uint32_t now) const { return tx_pending_ && tx_.yields && now + kSrCapsWaitMs - sr_at_ < kResetYieldMs; }
    bool list_acked() {   // before on_message(); true = it dropped our Soft_Reset
        if (!tx_pending_ || !tx_.yields) return false;
        tx_pending_ = sr_wait_ = false;
        return true;
    }
    void on_vbus(std::int32_t mv, std::uint32_t now);
    // The source's Rp level on CC (FUSB302 BC_LVL: 3 = 3 A SinkTxOK, 2 = 1.5 A SinkTxNG), sampled by the driver every poll. In a PD 3
    // contract a sink-initiated message (trigger, PPS / AVS keep-alive, Wait retry, Get_Source_Cap) waits while the source shows
    // SinkTxNG, at most kTxOkWaitMs, and only for a source that has shown SinkTxOK since attach (pd_txok.hpp). No feed = no wait.
    void on_rp(std::uint8_t level, std::uint32_t now) { txok_.feed(level, now); }
    const TxOkGate& txok() const { return txok_; }
    // The driver hands over a microsecond stamp right before on_message (the frame's RX edge) and before on_tx_result (the TX_START of
    // the message that result is for). One-shot: the next call to either takes it and clears it. 0 = no stamp.
    void set_stamp_us(std::uint32_t us) { stamp_us_ = us ? (us | 1) : 0; }
    void tick(std::uint32_t now);

    // Answer Get_Sink_Cap with Sink_Capabilities (spec PE_SNK_Give_Sink_Cap, two words). Off for the
    // PD-silent legacy session and while the K2 sits inline: there it must not transmit at all.
    void set_gives_sink_cap(bool on) { gives_sink_cap_ = on; if (!on) { sink_cap_pending_ = false; sink_cap_ext_pending_ = false; ans_pending_ = false; } }
    // Answer what the partner sends on SOP: Discover Identity / Discover SVIDs / Xiaomi VDMs and Soft_Reset (the Accept). Off
    // while another sink may sit behind the K2 (inline, or a Request from a sink seen on the wire): those messages are the
    // far sink's conversation with the source, and any SOP frame of ours in it ends in Hard Resets (hardware 2026-11-07, three
    // recordings). The Soft_Reset still resets our own state; only the transmission is dropped. Default on.
    void set_answers_sop(bool on) { answers_sop_ = on; }
    // An Alert of the source's asks one Get_Status (PD 3, on our contract, at most one per kAlertGapMs). The driver says whether it
    // may go: Ask = the line is the sink's, Wait = another sequence has it for now, Drop = a run or a passive K2: log only.
    enum class AlertAsk : std::uint8_t { Ask, Wait, Drop };
    void set_alert_ask(AlertAsk a) { alert_ask_ = a; }
    void bind_readout(SourceReadout* r) { readout_ = r; }
    bool alert_owed() const { return alert_owed_; }   // the driver sets the policy only then
    bool answers_sop() const { return answers_sop_; }
    // Impersonation seam of the device twin's live proof: answer Get_Sink_Cap with `n` (1..7) caller-owned words instead of
    // kSinkCapPdos. The array is NOT copied (the K2 has no spare RAM for a second list): it must outlive the override.
    // nullptr, n == 0 or n > 7 = the K2's own words. Not cleared by detach(): the run that set it clears it. The revision and
    // role bits of the header stay the K2's own, and Get_Sink_Cap_Extended keeps its own answer (set_sink_cap_ext_mode).
    void set_sink_cap_override(const std::uint32_t* pdos, std::uint8_t n) {
        override_pdos_ = (pdos != nullptr && n >= 1 && n <= 7) ? pdos : nullptr;
        override_n_ = override_pdos_ != nullptr ? n : 0;
    }
    bool sink_cap_overridden() const { return override_pdos_ != nullptr; }
    // The same seam for the twin's EPR objects (positions 8.., 1..4 caller-owned words, not copied): EPR_Get_Sink_Cap then answers
    // the seven SPR slots (the override words, zero padded) followed by these, in two chunks, and the Chunk Request for chunk 1 is
    // answered. nullptr / 0 / more than 4 = none: the one-chunk answer from the SPR words, as before.
    void set_sink_epr_override(const std::uint32_t* words, std::uint8_t n) {
        epr_pdos_ = (words != nullptr && n >= 1 && n <= 4) ? words : nullptr;
        epr_n_ = epr_pdos_ != nullptr ? n : 0;
    }
    // Answer to Get_Sink_Cap_Extended: the K2's Sink_Capabilities_Extended (make_skedb, the default: the UGREEN X865 lists its
    // SPR AVS APDO only after it, hardware 2026-11-04), Not_Supported (leaves the X865 at 6 PDOs) or nothing (as the sink
    // did before). Subject to set_gives_sink_cap like the Sink_Capabilities answer.
    void set_sink_cap_ext_mode(SinkCapExtMode m) { sink_cap_ext_mode_ = m; if (m == SinkCapExtMode::Silent) sink_cap_ext_pending_ = false; }
    SinkCapExtMode sink_cap_ext_mode() const { return sink_cap_ext_mode_; }
    // The last Source_Capabilities came after our SKEDB (AVS bit) went out on this attach (cleared by a Hard Reset or a new attach).
    bool caps_after_skedb() const { return caps_after_skedb_; }
    // Proactive Discover SVIDs once the contract settles. Default ON (proactive_discover_ is initialised true). It is
    // sent once, only while the sink answers Get_Sink_Cap, and not once the source has listed SVID 0x2717: hardware
    // 2026-11-04 (CUKTECH 10, C1) showed that an early sink-side SVIDs REQ desyncs the charger's own VDM sequence
    // (identity REQ, then Discover SVIDs REQ) and the auth chain never starts. Turning it off leaves the
    // charger-driven flow, which answers its REQs and sends none first.
    void set_proactive_discover(bool on) { proactive_discover_ = on; }
    bool proactive_discover() const { return proactive_discover_; }

    // True while a Xiaomi auth chain is in progress: the source listed SVID 0x2717 this contract, it is not authed yet and
    // the last 0x2717 exchange is younger than kXiaomiChainQuietMs (and the chain is younger than kXiaomiChainBoundMs);
    // after 0x27170208 until the re-announced caps arrive (kXiaomiCapsWaitMs at most). The sink holds its own Request /
    // EPR entry back meanwhile, and the driver holds its own Get_Source_Cap: any of them kills the chain.
    bool xiaomi_chain_active(std::uint32_t now) const;
    // The Motorola / Richtek question of this attach (vendor_auth.hpp), asked of a charger that listed the SVID itself. `free` = the
    // link has nothing else to do now (core/survey.cpp decides): the chain starts on the first free pass, once per attach (a Hard
    // Reset does not ask again), and sends each message only while it is free. Between messages it holds nothing back; a Request
    // waits only for an answer that is still out (vauth::kAnswerMs at most). `never` = SelfPowered or Barred: noted as the question's
    // result on the first free pass, nothing is sent on this attach.
    void set_vendor_free(bool free, vauth::End never = vauth::End::None) { vendor_free_ = free; vendor_never_ = never; }
    const vauth::Chain& vendor() const { return vc_; }
    bool vendor_pending() const {
        return vendor_listed_ != vauth::Kind::None && vc_.result() == vauth::End::None &&
               !source_has_xiaomi_svid_ && !st_.epr_mode && contract_ && answers_requests();
    }
    std::uint8_t vendor_asks() const { return vendor_asks_; }   // chains started since the boot (wraps)
    // The question is out, or its login succeeded and the new list it asks for has not come.
    bool vendor_busy() const { return vc_.running() || (vc_.result() == vauth::End::Unlocked && refresh_pending_); }
    // hard_reset(), soft_reset() and the driver's own link cuts since the boot (wraps): a contract lost after one is the K2's doing.
    std::uint8_t tool_resets() const { return tool_resets_; }
    void note_own_cut() { ++tool_resets_; }
    // A vendor exchange must not be cut into: the Xiaomi chain, or our vendor question's answer is still out.
    bool chain_active(std::uint32_t now) const { return xiaomi_chain_active(now) || vc_.awaiting(); }
    // The source has nothing more to say after its Xiaomi chain in this contract: the chain is over, the list that follows it came and
    // our Request on it reached PS_RDY kChainSettleMs ago. False without a chain, and while that list is still owed: a message of ours
    // in its slot draws a Hard Reset (Anker A120M, ~0.2-0.5 s after the chain's last command).
    bool chain_settled(std::uint32_t now) const;
    // That list was the answer to a Get_Source_Cap of ours behind the authenticated chain, and the contract on it stands: the source has
    // nothing left to announce, asked or not. Any other list, a source that ends its chain without our ask, and a reset leave it false.
    bool chain_answered(std::uint32_t now) const;
    void set_mi_key(std::uint8_t k) { if (k < mi::kKeyCount) mi_key_ = k; }
    std::uint8_t mi_key() const { return mi_key_; }

    bool take_tx(TxMsg& out);  // next message to send, if any
    bool caps_request_in_slot() const { return tx_.to_caps && request_in_slot(); }   // the answer to a list has not gone out yet
    // Our Soft_Reset is out and the caps it asks for have not come: the wait for the re-announce (400 ms), then the one
    // Get_Source_Cap that follows a silent source, inside its kGetCapAnswerMs window. The sink is Idle and not held all that
    // time, so the driver counts this as a negotiation in flight: the line (Rd, Auto-CRC, TX) stays up for the answer.
    bool soft_reset_pending() const { return sr_wait_ || (get_cap_sent_ && refresh_pending_); }
    const SinkStatus& status() const { return st_; }
    const PpsAnswer& pps_answer() const { return pps_; }
    const Plan& plan() const { return plan_; }  // the request in flight / the contract (effective mV, mA, RDO)
    const XiaomiTrace& xiaomi_trace() const { return xm_; }
    std::uint8_t rev() const { return rev_; }  // wire revision to use in headers
    // Role-swap requests received and handled (saturating). The K2 is a UFP-only, VBUS-sink-only port: DR_Swap and PR_Swap
    // are answered with Reject, FR_Swap (PD 3 only) with Not_Supported, never Accept (Accept on PR_Swap makes the partner
    // expect us to drive VBUS and cut its own). Gated like Get_Sink_Cap: nothing is sent or counted inline / PD-silent.
    std::uint8_t swaps_rx(SwapKind k) const { return swaps_rx_[std::size_t(k)]; }
    // The answer a swap request gets at wire revision `rev` (1 = PD 2.0, 2 = PD 3): 0 = no answer.
    static constexpr std::uint8_t swap_reply(SwapKind k, std::uint8_t rev) {
        return k == SwapKind::Fr ? (rev >= 2 ? kCtlNotSupported : std::uint8_t(0)) : kCtlReject;
    }
    // True once after a source hard reset, when the next Source_Capabilities arrive: the caller re-requests
    // PDO 1 (5 V) so the contract returns without anyone asking.
    bool take_resume() { const bool r = resume_; resume_ = false; return r; }

private:
    friend struct SinkSelftest;   // the math selftest names send_request and queue (src/core/math_selftest.cpp)
    // `may_defer`: a sink-initiated Request waits while a Xiaomi chain runs (tick sends it when the chain ends). Answers to the
    // source (re-announced caps) and the safety abort pass false and always go out.
    void send_request(std::uint32_t now, bool may_defer = false);
    bool answering_ = false;              // answer_caps() is running trigger()
    void send_epr_enter(std::uint32_t now, bool may_defer = false);
    void note_xiaomi_svid(std::uint32_t now);
    void note_xiaomi_exchange(std::uint32_t now) { if (source_has_xiaomi_svid_) chain_at_ = now; }
    void queue(const TxMsg& m);
    void fail(SinkResult r, SinkState to);
    void do_hard_reset(SinkResult r, SinkState to, bool forced = false);
    void forget_contract();
    void forget_link();
    void proceed_after_epr_caps(std::uint32_t now, bool answer);   // answer: the source's EPR_Source_Capabilities is being answered
    Plan plan_for(Choice c, bool epr_mode) const;   // plan_request with the 5 V lock applied
    void queue_epr_control(std::uint8_t kind);
    void begin_abort(SinkResult why, std::uint32_t now);
    void restart_abort(std::uint32_t now);                  // (re)send the Request for PDO 1 of the abort in progress
    void settle_release(std::uint32_t now);                 // the Request a release waited behind is over: send the release now
    void fail_keep_release(SinkResult r, SinkState to, std::uint32_t now);
    void arm_verify(std::uint32_t now);
    void verify_vbus(std::uint32_t now);
    void request_accepted(std::uint32_t edge_us, std::uint32_t now, std::uint32_t accept_at);
    void after_ps_rdy(std::uint32_t now);
    bool request_chunk(std::uint16_t header, std::span<const std::uint8_t> payload);   // true: a Chunk Request was queued
    void answer_reannounce(std::uint32_t now);
    void update_rev();
    void on_vdm(std::uint16_t header, std::span<const std::uint8_t> payload, std::uint32_t now);
    bool vendor_tick(std::uint32_t now);    // true = a message of the vendor chain was queued
    // true = this Accept / Reject / Wait / Not_Supported is not the Request's: it answered a question of ours, which is over
    bool answers_question(std::uint8_t type, std::uint32_t edge_us);
    bool request_in_slot() const;
    void mark_to_caps() { if (request_in_slot()) tx_.to_caps = true; }   // a list came: whatever Request waits here answers it
    bool reset_in_slot() const { return tx_pending_ && (tx_.hard_reset || tx_.restart_id); }   // our Hard Reset or Soft_Reset, not sent yet
    bool slot_free() const { return !tx_pending_ && !retx_pending_ && !ans_pending_; }          // for a question of ours
    void pps_refused(std::uint32_t edge_us);
    // Requests are answered only by a live Pd-mode sink that is the line's only sink (gives_sink_cap_ implies answers_sop_).
    bool answers_requests() const { return gives_sink_cap_ && answers_sop_; }
    // Its own slot, sent before tx_: the source waits 15 ms for it, and a Request of ours follows a pass later. A second request of the
    // source's before the first is answered gave the first up: only the last answer goes.
    // Only the Accept to a Soft_Reset stays: nothing is answered before it.
    void answer(const TxMsg& m);
    // The source answered: it had heard the try whose GoodCRC was lost.
    void cancel_repeat() { retx_pending_ = false; if (tx_.repeat) tx_pending_ = false; }
    void answer_ctl(std::uint8_t type);     // 0 = nothing
    void send_ctl(std::uint8_t type);       // queue a control message of our own
    void queue_get_caps(std::uint32_t now);   // the Get_Source_Cap of request_source_caps, past its gate
    void xiaomi_finish(std::uint8_t step, std::uint8_t cmd, std::uint32_t now);   // the chain is done: fetch the new caps
    void note_relist(std::uint32_t now);    // XiaomiTrace::relisted, on a Source_Capabilities after the chain
    void answer_vdm(std::uint32_t word);    // a one-object VDM (a NAK)
    void answer_epr_sink_caps(unsigned chunk = 0);
    void answer_revision();
    Err line_gate(std::uint32_t now);       // may a message of our own go now: nothing open or queued, SinkTxOK
    Err ask_gate(std::uint32_t now);        // request_pps_status / request_revision: may a question go now
    Err ask_pd3(std::uint8_t type, std::uint32_t now);
    void alert_status(std::uint32_t now);   // the Get_Status an Alert owes, when the line is free and no keep-alive is near
    bool end_status(Asked how);             // true = the refusal was that Get_Status's
    SourceReadout* readout_ = nullptr;
    std::uint32_t alert_at_ = 0, status_deadline_ = 0;
    // A sink-initiated Request / EPR entry / release must wait: a message of ours is still queued (one TX slot), or our informational
    // EPR_Get_Source_Cap is being answered (a Request between its chunks, or its chunk request over the queued Request), or the
    // vendor chain's last message is.
    bool own_ams_open() const { return tx_pending_ || st_.epr_info == EprInfo::Pending || vc_.awaiting(); }
#if K2_OPPO_PROBE
    // DR_Swap and the OPPO probe (request_dr_swap, oppo_start)
    void queue_dr_swap(bool to_dfp, std::uint32_t now);
    void end_swap(DrSwap r, std::uint32_t now);
    bool ams_open() const { return swap_ == DrSwap::Pending || op_.awaiting(); }   // an answer of a lab AMS is outstanding
    bool oppo_line_idle(std::uint32_t now) const;           // no AMS open, nothing queued, the line quiet for oppo::kGapMs
    bool oppo_tick(std::uint32_t now);                      // true = the probe queued a message
    void link_reset(oppo::End why, bool to_ufp);            // a Hard Reset / detach / Soft_Reset: the swap and the probe end
    void oppo_caps_rx(std::span<const std::uint8_t> payload, unsigned num_do);                 // the caps step's list
    void oppo_vdm_rx(std::span<const std::uint8_t> payload, unsigned num_do, std::uint32_t now);   // a 0x22D9 answer
#else
    static constexpr bool ams_open() { return false; }   // no lab AMS exists: the conditions that wait for one compile away
#endif
    void on_unhandled_ext(std::uint16_t header, std::span<const std::uint8_t> payload);

    // By use, for Thumb-1 offsets: the flags most code reads below 32 B, then st_, the other flags, u32 / pointers; big structs last.
    bool never_hard_reset_ = false;
    bool hv_lock_ = false;
    std::uint8_t rev_ = 2;
    bool retry_pending_ = false;
    bool resume_ = false;       // a source hard reset dropped a contract; re-request on the next caps
    bool sce_ask_ = false;      // our Get_Source_Cap_Extended is the last ask: a Not_Supported answers it (SinkStatus::sce_refusals)
    bool alert_owed_ = false;   // an Alert of the source's: its Get_Status has not gone out
    bool status_out_ = false;   // that Get_Status is waiting for its answer (status_deadline_)
    AlertAsk alert_ask_ = AlertAsk::Ask;
    bool get_cap_sent_ = false; // our Get_Source_Cap is out: the next Source_Capabilities answers it (not unsolicited in EPR mode)
    bool contract_ = false;     // a PS_RDY was seen for plan_
    bool sr_wait_ = false;      // a Soft_Reset is out (or a Request that came before the chain's question): ask for the caps at sr_at_ if none came
    SinkResult abort_result_ = SinkResult::Ok;
    bool accepted_ = false;      // Accept seen for the abort request
    bool release_pending_ = false;
    bool verify_ = false;                  // a release's PS_RDY is in and VBUS is still to be confirmed (status().verifying)
    bool vbus_seen_ = false;
    bool tracking_ = false;
    bool fresh_ = false;         // a new target: the settle timer restarts at PS_RDY
    KaSilence ka_silence_ = KaSilence::Off;   // silence_keepalive()
    bool retx_pending_ = false;
    bool tx_pending_ = false;
    bool gives_sink_cap_ = true;
    bool answers_sop_ = true;
    bool source_has_xiaomi_svid_ = false;  // the SOURCE is Xiaomi-family: its SVIDs ACK listed 0x2717 or it sent a 0x2717 VDM
    enum class Deferred : std::uint8_t { None, Request, EprEnter } deferred_ = Deferred::None;
    bool early_list_ = false;             // the SVID list was heard without a contract of ours: the next contract drops it
    vauth::Kind vendor_listed_ = vauth::Kind::None;   // the vendor protocol of ours the charger's SVID list names
    bool ans_pending_ = false;
    bool discover_svids_pending_ = false;  // proactive SVIDs REQ waiting for its pacing delay
    SinkStatus st_;
    bool discover_svids_sent_ = false;    // we have sent Discover SVIDs REQ in this session
    bool xiaomi_authed_ = false;      // auth completed, 20V+ PPS should be available
    bool sink_cap_pending_ = false;   // a Get_Sink_Cap answer waits; it has its own slot so it never displaces a Request
    std::uint8_t override_n_ = 0;               // words in override_pdos_ (set_sink_cap_override)
    std::uint8_t epr_n_ = 0;
    SinkCapExtMode sink_cap_ext_mode_ = SinkCapExtMode::Skedb;
    bool skedb_sent_ = false, caps_after_skedb_ = false;
    bool sink_cap_ext_pending_ = false;   // a Get_Sink_Cap_Extended answer waits (own slot, as above)
    std::uint8_t xiaomi_cmd_ = 0;     // current Xiaomi command being processed
    std::uint8_t mi_key_ = mi::kActiveKeyIndex;   // active usbpd_secret index (preserved across detach/resets)
    bool source_asked_identity_ = false;   // the source sent a Discover Identity REQ
    bool proactive_discover_ = true;
    bool xiaomi_opener_pending_ = false;  // waiting for the pacing delay
    bool xiaomi_opener_sent_ = false;     // the opener went out this contract
    enum class ChainList : std::uint8_t { NoChain, Awaited, Heard, Answered } chain_list_ = ChainList::NoChain;   // the list after this contract's chain
    bool vendor_free_ = false;            // set_vendor_free()
    vauth::End vendor_never_ = vauth::End::None;
    std::uint8_t vendor_asks_ = 0, tool_resets_ = 0;
    std::array<std::uint8_t, 3> swaps_rx_{};
    bool epr_caps_seen_ = false;
    bool down_set_ = false;
    bool vbus_external_ = false;   // set_vbus_external()
    bool vref_set_ = false;
    std::uint8_t verify_tries_ = 0;        // 5 V Requests repeated so far because VBUS stayed up
    bool refresh_pending_ = false;   // request_source_caps(): its answer window is open until refresh_deadline_ (get_cap_sent_ is set with it)
    bool epr_get_sent_ = false;
    std::uint8_t wait_retries_ = 0, tx_retries_ = 0;
    std::uint8_t src_id_ = 0;   // MessageID of the source's last message, + 1; 0 = none since the contract or the counters went
    const SourceCaps* caps_ = nullptr;
    const SourceCaps* info_ = nullptr;      // informational EPR list target (never the live caps)
    const std::uint32_t* override_pdos_ = nullptr;
    const std::uint32_t* epr_pdos_ = nullptr;   // the twin's EPR objects (set_sink_epr_override)
    std::uint32_t info_deadline_ = 0;
    std::uint32_t xiaomi_opener_at_ = 0;
    std::uint32_t chain_list_at_ = 0;       // ChainList::Heard: when
    std::uint32_t chain_at_ = 0;      // the last 0x2717-session VDM exchange (either direction)
    std::uint32_t pps_deadline_ = 0;        // request_pps_status(): the answer window's end
    std::uint32_t cap_mv_ = kVsafe5vMv;
    std::uint32_t deadline_ = 0, next_keepalive_ = 0, ready_at_ = 0, retry_at_ = 0, abort_at_ = 0;
    std::uint32_t descent_ms_ = kDescentMs;   // the hold guard's descent window for the contract set at ready_at_
    std::uint32_t refresh_deadline_ = 0;
    std::uint32_t sr_at_ = 0;
    std::uint32_t verify_at_ = 0;          // the PS_RDY the window counts from
    std::int32_t vref_mv_ = 0;             // lowest sample of the verify descent
    std::uint32_t vref_at_ = 0;            // when vref_mv_ last improved by kFallStepMv
    std::int32_t vbus_mv_ = 0;             // latest sample from on_vbus
    std::uint32_t vbus_at_ = 0;
    std::int32_t ref_mv_ = 0;    // lowest VBUS sample of the current descent
    std::uint32_t ref_at_ = 0;   // when ref_mv_ last improved by kFallStepMv
    std::int32_t down_ref_mv_ = 0;   // the down-step band dwell: the first in-band sample, and when the dwell began
    std::uint32_t down_at_ = 0;
    std::uint32_t next_epr_ka_ = 0, get_cap_at_ = 0, retx_at_ = 0;
    std::uint32_t ka_silence_until_ = 0;
    std::uint32_t xiaomi_adapter_id_ = 0;  // adapter_id picked from the charger's 0x27170205 answer
    std::uint32_t chain_start_ = 0;   // when the source listed 0x2717 (the bound counts from here)
    std::uint32_t stamp_us_ = 0;           // set_stamp_us(), consumed by the next on_message / on_tx_result
    std::uint32_t discover_svids_at_ = 0;
    Choice want_;               // the held choice
    Plan plan_;                 // the request in flight / the contract
    Plan contract_plan_;        // the last accepted contract (PS_RDY): plan_ again when a new level is refused (fail_keep_release)
    PpsAnswer pps_;
    TxOkGate txok_;                       // SinkTxOK / SinkTxNG: fed by on_rp, asked before every sink-initiated message
    TxMsg last_tx_;
    TxMsg tx_;
    TxMsg ans_;
    XiaomiTrace xm_;                  // what happened, for others to read: no decision of the sink rests on it
    AppleReadout ap_;
    vauth::Chain vc_;                     // the vendor question of this attach
#if K2_OPPO_PROBE
    // Sink-initiated DR_Swap and the data role (request_dr_swap), and the OPPO lab probe that drives it (oppo_start).
    bool dfp_ = false;
    bool swap_to_ = false;                 // the role the outstanding DR_Swap asks for
    DrSwap swap_ = DrSwap::None;
    std::uint32_t swap_deadline_ = 0;
    std::uint32_t last_io_ = 0;            // the last SOP frame either way (received, or our TX result): the probe's quiet gap
    // Who queued the message in tx_ / who sent last_tx_: the probe's VDMs and Get_Source_Cap report their GoodCRC to it.
    enum class TxOwner : std::uint8_t { Sink, Probe, Swap };
    TxOwner tx_owner_ = TxOwner::Sink, last_owner_ = TxOwner::Sink;
    oppo::Probe op_;
#endif   // K2_OPPO_PROBE
};

// What this sink advertises: fixed 5 V 100 mA and PPS 3.3-11 V 3 A. No AVS, no EPR.
inline constexpr std::uint32_t kSinkCapPdos[2] = {0x0001900A, 0xC0DC213C};

// Xiaomi Mi Turbo Charge (SVID 0x2717).
// Reply to the charger's first chain message RX 0x27170201. Hardware-verified on the
// CUKTECH 10 C1 (2026-11-04): 0x27170102 runs the full 9-step chain incl. the keyA/keyB
// exchange and the charger re-announces PPS APDOs at 6 A (120 W); 0x27170106
// skips to step 06 and does NOT unlock.
inline constexpr std::uint32_t kXiaomiStep1ReplyVdo = 0x27170102;
// Discover Identity ACK data objects:
// [VDM header 0xFF00A041 (bit 13 set), ID header VDO 0x05C02717, Cert Stat 0, product VDO].
// The Revision message the sink answers Get_Revision with: USB PD Revision 3.3, Version 1.0 (RMDO bits 31..16).
inline constexpr std::uint32_t kSinkRmdo = 0x33100000;
inline constexpr std::uint32_t kXiaomiIdentityAckHeader = 0xFF00A041;
inline constexpr std::uint32_t kXiaomiIdHeaderVdo = 0x05C02717;
inline constexpr std::uint32_t kXiaomiProductVdo = 0x0000A486;

}  // namespace k2::pd
